// ============================================================================
// itemdb.h — 物品名（中文）+ 分类
//
// 名字来自项目里已抽好的表（`crs_itemdb_data.inc`，源自游戏 <Chinese> 列，
// 590 条，见 tools/ItemOverlay.Model.cs 的 ItemChineseNames）。
// 分类按"内部名模式 + 中文名关键字"判定，不需要额外读组件。
//
//   枪械 kWeapon      ak_103 / katana / *_gun_item …
//   弹药 kAmmo        *_magazine / ammo / CN: 弹药/弹匣/子弹
//   箱子 kContainer   fridge / crate / container / loot_box / tombstone …
//   药品 kMedical     medkit / bandage / food / canned / CN: 药/医疗/急救
//   辅助 kUtility     armor / helmet / vest / bag / jetpack / boot / oxygen …
//   buff kBuff        witch_bag（巫术袋）/ rune / totem / CN: 巫术
//   其他 kOther       其余
// ============================================================================
#pragma once

#include <cstdint>
#include <string>

namespace itemdb {

enum Category : uint32_t {
    kWeapon    = 1u << 0,
    kAmmo      = 1u << 1,
    kContainer = 1u << 2,
    kMedical   = 1u << 3,
    kUtility   = 1u << 4,
    kBuff      = 1u << 5,
    kOther     = 1u << 6,
    kAll       = 0x7Fu,
};

struct Entry {
    std::string name;         // 显示名：有中文用中文，没有就用精简后的原名
    uint32_t    cat = 0;      // 分类位
    bool        hide = false; // 占位/无意义物品（items/empty 之类）不画
    bool        translated = false;
};

// raw = item__name 原文，如 "items/ak_103" 或 "ak_103+2"
Entry Resolve(const std::string& raw);

// 用游戏自己的 item__lootType 分类（最准），拿不到时回退到名字模式
//   lootType: "gun" / "melee" / "magazine" / "food" / "armor" / "regular_fridge" …
//   hasGunColumn: 该 archetype 有 gun__locName 列（一般是枪）
Entry Resolve(const std::string& raw, const std::string& lootType, bool hasGunColumn);

// 给面板显示用
const char* CategoryName(uint32_t cat);

int TableSize();

} // namespace itemdb
