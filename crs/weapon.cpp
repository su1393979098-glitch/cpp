// ============================================================================
// weapon.cpp — 无后坐力 / 无扩散（持续补写）
//
// 锚点与列寻址同 esp.cpp：
//   EM = base + 0x4BD65D8
//   archDesc=[EM+0x178] archOff=[EM+0x180] compIdx=[EM+0x200] stride=[EM+0x208]
//   size=[EM+0x210] hashes=[EM+0x2F8] numComps=[EM+0x320]
//   列基址 = block + stride * capacity（capacity = 1<<capBits）
// ============================================================================

#include "weapon.h"

#include "../mem/phys_mem.h"

#include <windows.h>

#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace weapon {
namespace {

constexpr uint64_t RVA_EM    = 0x4BD65D8;

constexpr uint32_t H_RECOIL  = 0x6695537D;   // gun__recoilAmount  (float)
constexpr uint32_t H_SPREAD  = 0xB298A258;   // gun__spreadMult    (float)

constexpr int      kMaxArch   = 1400;
// ado 是跨全部 archetype 累加的列索引。docs/34 实测：真实对局里有 48 个 archetype
// 各自 1500~1610 列 → 全表 ado 是十万级，小窗口会整片漏掉（训练场 ado 小，所以看不出问题）。
constexpr uint32_t kAdoCap   = 400000;   // 400k × 2B = 800KB，单次读仍在 1MB 上限内
constexpr int      kMaxComps  = 32768;
constexpr uint64_t kTickMs    = 400;    // 补写周期（CE 脚本同款）
constexpr uint64_t kRescanMs  = 2000;   // archetype 缓存重建周期

const char* kExe = "cuisine_royale.exe";

struct ArchGun {
    uint64_t block = 0;
    uint32_t count = 0;
    uint32_t cap = 0;
    int      recoilStride = -1;   // -1 = 该 archetype 没这列
    int      spreadStride = -1;
};

std::mutex        g_mx;
Options           g_opt;
Stats             g_stats;
std::vector<ArchGun> g_cache;
uint64_t          g_cacheBase = 0;
uint64_t          g_lastScan  = 0;
uint64_t          g_lastTick  = 0;
std::unordered_map<uint64_t, float> g_recall;   // 地址 → 原值

bool ReadBlock(uint64_t a, void* dst, size_t n) {
    if (!a || !dst || !n || n > (1u << 20)) return false;
    return phys::Read(a, dst, n);
}

// ---------------------------------------------------------------- 扫描缓存
bool ScanCache(uint64_t base) {
    g_cache.clear();
    g_cacheBase = base;
    int colsFound = 0;

    const uint64_t em = base + RVA_EM;

    uint64_t archDesc = 0, archOff = 0, compIdxT = 0, strideT = 0, sizeT = 0, hashesT = 0;
    uint32_t numComps = 0;
    if (!ReadBlock(em + 0x178, &archDesc, 8) || !ReadBlock(em + 0x180, &archOff, 8) ||
        !ReadBlock(em + 0x200, &compIdxT, 8) || !ReadBlock(em + 0x208, &strideT, 8) ||
        !ReadBlock(em + 0x210, &sizeT, 8)    || !ReadBlock(em + 0x2F8, &hashesT, 8) ||
        !ReadBlock(em + 0x320, &numComps, 4)) {
        return false;
    }
    if (!archDesc || !archOff || !compIdxT || !strideT || !hashesT) return false;
    if (numComps == 0 || numComps > 60000) return false;

    std::vector<unsigned char> desc((size_t)kMaxArch * 32);
    std::vector<unsigned char> offs((size_t)(kMaxArch + 1) * 4);
    if (!ReadBlock(archDesc, desc.data(), desc.size())) return false;
    if (!ReadBlock(archOff, offs.data(), offs.size())) return false;

    uint32_t maxAdo = 0;
    for (int a = 0; a <= kMaxArch; ++a) {
        uint32_t v = 0;
        std::memcpy(&v, offs.data() + (size_t)a * 4, 4);
        if (v > maxAdo && v < 0xFFFFFF00u) maxAdo = v;
    }
    if (maxAdo == 0) return false;
    const uint32_t adoSpan = (maxAdo < kAdoCap) ? maxAdo : kAdoCap;
    if (maxAdo > kAdoCap) g_stats.truncated = 1;

    std::vector<unsigned char> ci((size_t)adoSpan * 2), st((size_t)adoSpan * 2), sz((size_t)adoSpan * 2);
    if (!ReadBlock(compIdxT, ci.data(), ci.size())) return false;
    if (!ReadBlock(strideT,  st.data(), st.size())) return false;
    if (!ReadBlock(sizeT,    sz.data(), sz.size())) return false;

    const uint32_t compSpan = (numComps < (uint32_t)kMaxComps) ? numComps : (uint32_t)kMaxComps;
    std::vector<uint32_t> hashes(compSpan);
    if (!ReadBlock(hashesT, hashes.data(), (size_t)compSpan * 4)) return false;

    for (int arch = 0; arch < kMaxArch; ++arch) {
        uint64_t block = 0;
        uint32_t count = 0, capBits = 0;
        std::memcpy(&block, desc.data() + (size_t)arch * 32, 8);
        std::memcpy(&count, desc.data() + (size_t)arch * 32 + 8, 4);
        std::memcpy(&capBits, desc.data() + (size_t)arch * 32 + 12, 4);

        if (block < 0x1000000000ULL || block > 0x7FFF00000000ULL) continue;
        // 上限放宽到 2048：全场武器可能全在同一个 archetype 里（64 人局 × 多把枪）
        if (count == 0 || count > 2048 || capBits > 20) continue;

        uint32_t ado = 0, adoNext = 0;
        std::memcpy(&ado, offs.data() + (size_t)arch * 4, 4);
        std::memcpy(&adoNext, offs.data() + (size_t)arch * 4 + 4, 4);
        if (adoNext <= ado) continue;
        const int ncol = (int)(adoNext - ado);
        if (ncol <= 0 || ncol > 4000) continue;

        ArchGun g;
        g.block = block;
        g.count = count;
        g.cap = 1u << capBits;

        for (int c = 0; c < ncol; ++c) {
            const uint32_t idx = ado + (uint32_t)c;
            if (idx >= adoSpan) break;
            uint16_t compIdx = 0, stride = 0, size = 0;
            std::memcpy(&compIdx, ci.data() + (size_t)idx * 2, 2);
            std::memcpy(&stride,  st.data() + (size_t)idx * 2, 2);
            std::memcpy(&size,    sz.data() + (size_t)idx * 2, 2);
            if (compIdx >= compSpan) continue;
            if (size != 4) continue;                     // CE 脚本也只认 4 字节列
            const uint32_t h = hashes[compIdx];
            if (h == H_RECOIL)      g.recoilStride = (int)stride;
            else if (h == H_SPREAD) g.spreadStride = (int)stride;
        }

        if (g.recoilStride >= 0 || g.spreadStride >= 0) {
            if (g.recoilStride >= 0) ++colsFound;
            if (g.spreadStride >= 0) ++colsFound;
            g_cache.push_back(g);
        }
    }

    g_stats.archs = (int)g_cache.size();
    g_stats.cols = colsFound;
    g_stats.maxAdo = maxAdo;
    return true;
}

// ---------------------------------------------------------------- 写 0 / 回滚
bool ZeroAt(uint64_t addr) {
    float cur = 1.0f;
    if (!ReadBlock(addr, &cur, 4)) return false;
    if (cur == 0.0f) return false;                     // 已经是 0，不用管

    const auto it = g_recall.find(addr);
    if (it == g_recall.end()) g_recall[addr] = cur;    // 第一次碰它，记住原值

    const float zero = 0.0f;
    if (!phys::Write(addr, &zero, 4)) return false;

    // 写完立刻读回：如果还是非 0，说明游戏当场又写回去了
    float check = 1.0f;
    if (ReadBlock(addr, &check, 4) && check != 0.0f) {
        ++g_stats.reverted;
        return false;
    }
    return true;
}

void RestoreLocked() {
    for (const auto& kv : g_recall) {
        float cur = 1.0f;
        if (!ReadBlock(kv.first, &cur, 4)) continue;
        // 只有"当前仍是我们写的 0"才回滚，别盖掉游戏自己后来改的值
        if (cur == 0.0f) {
            const float orig = kv.second;
            phys::Write(kv.first, &orig, 4);
        }
    }
    g_recall.clear();
    g_stats.recalled = 0;
    g_stats.written = 0;
    g_stats.active = false;
}

} // namespace

// ---------------------------------------------------------------- 公开接口
void SetOptions(const Options& o) {
    std::lock_guard<std::mutex> lk(g_mx);
    g_opt = o;
}

Options GetOptions() {
    std::lock_guard<std::mutex> lk(g_mx);
    return g_opt;
}

void ToggleNoRecoil() {
    std::lock_guard<std::mutex> lk(g_mx);
    const bool on = !(g_opt.noRecoil || g_opt.noSpread);
    g_opt.noRecoil = on;
    g_opt.noSpread = on;
}

void Tick() {
    std::lock_guard<std::mutex> lk(g_mx);

    const bool wantRecoil = g_opt.noRecoil;
    const bool wantSpread = g_opt.noSpread;

    if (!wantRecoil && !wantSpread) {
        if (!g_recall.empty() || g_stats.active) RestoreLocked();
        return;
    }

    if (!phys::Attached()) {
        if (!phys::EnsureAttached(kExe)) return;
    }
    const uint64_t base = phys::Base();
    if (!base) return;

    const uint64_t now = GetTickCount64();
    if (g_cache.empty() || g_cacheBase != base || (now - g_lastScan) > kRescanMs) {
        ScanCache(base);
        g_lastScan = now;
    }
    if (g_cache.empty()) return;

    if ((now - g_lastTick) < kTickMs) return;
    g_lastTick = now;
    g_stats.reverted = 0;

    int written = 0;
    const float zero = 0.0f;
    (void)zero;

    for (size_t i = 0; i < g_cache.size(); ++i) {
        const ArchGun& g = g_cache[i];
        if (wantRecoil && g.recoilStride >= 0) {
            const uint64_t col = g.block + (uint64_t)g.recoilStride * g.cap;
            for (uint32_t row = 0; row < g.count; ++row) {
                if (ZeroAt(col + (uint64_t)row * 4)) ++written;
            }
        }
        if (wantSpread && g.spreadStride >= 0) {
            const uint64_t col = g.block + (uint64_t)g.spreadStride * g.cap;
            for (uint32_t row = 0; row < g.count; ++row) {
                if (ZeroAt(col + (uint64_t)row * 4)) ++written;
            }
        }
    }

    g_stats.written = written;
    g_stats.recalled = (int)g_recall.size();
    g_stats.ticks += 1;
    g_stats.active = true;
}

void Restore() {
    std::lock_guard<std::mutex> lk(g_mx);
    RestoreLocked();
}

Stats GetStats() {
    std::lock_guard<std::mutex> lk(g_mx);
    Stats s = g_stats;
    s.archs = (int)g_cache.size();
    s.recalled = (int)g_recall.size();
    return s;
}

} // namespace weapon
