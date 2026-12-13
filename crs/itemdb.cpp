// ============================================================================
// itemdb.cpp — 物品名（中文）+ 分类 查询
// 数据表在 crs_itemdb_data.inc（自动生成，590 条）
// ============================================================================

#include "itemdb.h"

#include <cstring>
#include <unordered_map>

namespace itemdb {
namespace {

struct Row {
    const char* key;   // items/xxx
    const char* cn;    // 中文名
};

const Row kRows[] = {
#include "crs_itemdb_data.inc"
};

constexpr int kRowCount = (int)(sizeof(kRows) / sizeof(kRows[0]));

std::string Lower(const std::string& s) {
    std::string o = s;
    for (size_t i = 0; i < o.size(); ++i) {
        char c = o[i];
        if (c >= 'A' && c <= 'Z') o[i] = (char)(c - 'A' + 'a');
    }
    return o;
}

bool Has(const std::string& hay, const char* needle) {
    return hay.find(needle) != std::string::npos;
}

bool HasU8(const char* hay, const char* needle) {
    return hay && needle && std::strstr(hay, needle) != nullptr;
}

// 懒初始化的大小写无关表
const std::unordered_map<std::string, const char*>& NameMap() {
    static const std::unordered_map<std::string, const char*>* map = [] {
        auto* m = new std::unordered_map<std::string, const char*>();
        m->reserve((size_t)kRowCount * 2);
        for (int i = 0; i < kRowCount; ++i) {
            (*m)[Lower(kRows[i].key)] = kRows[i].cn;
        }
        return m;
    }();
    return *map;
}

const char* Lookup(const std::string& lowerKey) {
    const auto& m = NameMap();
    const auto it = m.find(lowerKey);
    return (it == m.end()) ? nullptr : it->second;
}

// 内部名 → 可读的英文回退名："items/ak_103_item" → "ak 103"
std::string Pretty(const std::string& low) {
    std::string s = low;
    const char* prefix = "items/";
    if (s.rfind(prefix, 0) == 0) s = s.substr(std::strlen(prefix));

    static const char* kSuffix[] = { "_gun_item", "_item", "_gun" };
    for (int i = 0; i < 3; ++i) {
        const size_t n = std::strlen(kSuffix[i]);
        if (s.size() > n && s.compare(s.size() - n, n, kSuffix[i]) == 0) {
            s.resize(s.size() - n);
            break;
        }
    }
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '_') s[i] = ' ';
    }
    return s;
}

uint32_t Classify(const std::string& n, const char* cn) {
    // ---- 箱子 / 空投 ----
    if (Has(n, "fridge") || Has(n, "loot_box") || Has(n, "crate") || Has(n, "container") ||
        Has(n, "tombstone") || Has(n, "slot_machine") || Has(n, "vending") || Has(n, "guarded_loot") ||
        HasU8(cn, "空投") || HasU8(cn, "宝箱") || HasU8(cn, "箱子") || HasU8(cn, "保险箱")) {
        return kContainer;
    }
    // ---- buff / 巫术袋 ----
    if (Has(n, "witch_bag") || Has(n, "rune") || Has(n, "totem") || Has(n, "curse") || Has(n, "charm") ||
        HasU8(cn, "巫术") || HasU8(cn, "符文") || HasU8(cn, "诅咒")) {
        return kBuff;
    }
    // ---- 弹药（必须先于枪械：xxx_magazine 也含枪名）----
    if (Has(n, "_magazine") || Has(n, "ammo") || Has(n, "bullets") ||
        HasU8(cn, "弹药") || HasU8(cn, "弹匣") || HasU8(cn, "子弹") || HasU8(cn, "弹链")) {
        return kAmmo;
    }
    // ---- 药品 / 食物 ----
    if (Has(n, "medkit") || Has(n, "bandage") || Has(n, "food") || Has(n, "medication_") ||
        Has(n, "defibrillator") || Has(n, "teammate_heart") || Has(n, "canned") || Has(n, "_can") ||
        HasU8(cn, "药") || HasU8(cn, "医疗") || HasU8(cn, "急救") || HasU8(cn, "回复") || HasU8(cn, "食物")) {
        return kMedical;
    }
    // ---- 枪械 ----
    if (Has(n, "_gun_item") || Has(n, "weapon") || Has(n, "katana") || Has(n, "pan_item") || Has(n, "_gun") ||
        HasU8(cn, "枪") || HasU8(cn, "霰弹") || HasU8(cn, "手榴弹")) {
        return kWeapon;
    }
    // ---- 辅助工具 ----
    if (Has(n, "armor") || Has(n, "helmet") || Has(n, "_vest_") || Has(n, "bag") || Has(n, "backpack") ||
        Has(n, "grenade") || Has(n, "scope") || Has(n, "amulet") || Has(n, "jetpack") || Has(n, "boot") ||
        Has(n, "oxygen") || Has(n, "shoe") || Has(n, "repair_kit") || Has(n, "mine") ||
        HasU8(cn, "护甲") || HasU8(cn, "头盔") || HasU8(cn, "背包") || HasU8(cn, "鞋") ||
        HasU8(cn, "氧气") || HasU8(cn, "护具") || HasU8(cn, "工具") || HasU8(cn, "地雷")) {
        return kUtility;
    }
    return kOther;
}

} // namespace

Entry Resolve(const std::string& raw) {
    Entry e;

    std::string base = raw;
    const size_t plus = base.find('+');
    if (plus != std::string::npos) base.resize(plus);

    const std::string low = Lower(base);
    std::string key = (low.rfind("items/", 0) == 0) ? low : ("items/" + low);

    const char* cn = Lookup(key);
    if (!cn) {
        static const char* kSuffix[] = { "_gun_item", "_item", "_gun" };
        for (int i = 0; i < 3 && !cn; ++i) {
            const size_t n = std::strlen(kSuffix[i]);
            if (key.size() > n && key.compare(key.size() - n, n, kSuffix[i]) == 0) {
                cn = Lookup(key.substr(0, key.size() - n));
            }
        }
    }
    if (!cn) cn = Lookup(key + "_item");
    if (!cn) cn = Lookup(key + "_gun");

    e.translated = (cn != nullptr);
    e.name = cn ? std::string(cn) : Pretty(key);
    e.cat = Classify(low, cn);
    e.hide = (key == "items/empty" || key == "items/empty_item" || base == "empty");
    return e;
}

const char* CategoryName(uint32_t cat) {
    switch (cat) {
    case kWeapon:    return "枪械";
    case kAmmo:      return "弹药";
    case kContainer: return "箱子";
    case kMedical:   return "药品";
    case kUtility:   return "辅助";
    case kBuff:      return "buff";
    case kOther:     return "其他";
    default:         return "?";
    }
}

int TableSize() { return kRowCount; }

} // namespace itemdb
