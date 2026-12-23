#pragma once

#include <cstdint>

namespace pkui {

static constexpr uint32_t kVersion = 3;

enum PageId : uint32_t {
    kPagePretitle = 0,
    kPageFirstTimeSetup = 1,
    kPageTitleMain = 2,
    kPageSettings = 3,
    kPageBoardingPass = 4,
    kPageStaminaHud = 5,
    kPageCount = 6,
};

enum NodeKind : uint32_t {
    kKindImage = 0,
    kKindText = 1,
};

enum NodeFlag : uint32_t {
    kFlagHidden         = 1u << 0,
    kFlagPreserveAspect = 1u << 1,
    kFlagWordWrap       = 1u << 2,
    kFlagSdfCutout      = 1u << 3, // Scouts/UI SDF-cutout sprite (UI_Blur*, UI_Banner)
    kFlagMaskWrite      = 1u << 4, // Unity Mask component: writes 1 to stencil buffer
    kFlagMaskTest       = 1u << 5, // Descendant of Unity Mask: clips to stencil == 1
};

enum NodeTag : uint32_t {
    kTagNone = 0,
    // Pretitle animation elements
    kTagPreUnity = 1,
    kTagPreLandfall = 2,
    kTagPreAggro = 3,
    kTagPreCombined = 4,
    kTagPreStar = 5,
    kTagPreDap = 6,
    // Title dynamic text
    kTagTitleVersion = 10,
    kTagTitleTimer = 11,
    kTagTitleDevMessage = 12,
    // Boarding pass dynamic elements
    kTagBpAscentTitle = 20,
    kTagBpAscentDesc = 21,
    kTagBpRewardGroup = 22,
    kTagBpCustomBtn = 23,
    kTagBpScout2 = 24,
    kTagBpScout3 = 25,
    kTagBpScout4 = 26,
    kTagBpStartBtn = 27,
    // Stamina HUD fill + real PEAK HUD status & item icon tags (stored in kPageStaminaHud)
    kTagStaminaFill = 30,
    kTagIconOutline = 40,
    kTagIconInjury = 41,
    kTagIconHunger = 42,
    kTagIconCold = 43,
    kTagIconWeight = 44,
    kTagIconTrailMix = 45,
    kTagIconGranola = 46,
    kTagIconMarshmallow = 47,
    kTagIconCoconut = 48,
    kTagIconBandage = 49,
    kTagIconMedkit = 50,
    kTagIconEnergyDrink = 51,
    kTagIconPiton = 52,
    kTagIconFlare = 53,
    kTagIconLantern = 54,
    kTagIconBerry = 55,
    kTagIconPoison = 56,
    kTagIconHeat = 57,
    kTagIconBackpack = 58,
    kTagIconAntidote = 59,
    kTagIconCureAll = 60,
    kTagIconSportsDrink = 61,
};

// Interactive group IDs on Title / FirstTimeSetup / BoardingPass
enum GroupId : uint32_t {
    kGroupNone = 0,
    kGroupTitleHost = 1,
    kGroupTitleJoin = 2,
    kGroupTitleSolo = 3,
    kGroupTitleSettings = 4,
    kGroupTitleCredits = 5,
    kGroupTitleDiscord = 6,
    kGroupTitleQuit = 7,
    kGroupTitleContinue = 8,
    kGroupSetupContinue = 9,
    kGroupSettingsBack = 10,
    kGroupBpStart = 11,
    kGroupBpInc = 12,
    kGroupBpDec = 13,
    kGroupBpClose = 14,
};

struct Header {
    char magic[4];
    uint32_t version;
    uint32_t sprite_count;
    uint32_t page_count;
    uint32_t node_count;
    uint32_t str_blob_size;
    uint32_t font_tex_off;
    uint32_t font_tex_w;
    uint32_t font_tex_h;
    uint32_t font_tex_size;
    float font_ascent;
    float font_line_height;
};

struct Glyph {
    float u0, v0, u1, v1;
    float w, h;
    float bx, by;
    float adv;
};

struct Sprite {
    uint32_t tex_w, tex_h;
    uint32_t data_off, data_size;
    float border[4]; // L, B, R, T in packed texture pixels
    float ppu;
    uint32_t pad[3];
};

struct Page {
    uint32_t page_id;
    uint32_t first_node;
    uint32_t node_count;
    uint32_t pad;
};

struct Node {
    uint32_t kind;
    uint32_t tag;
    uint32_t group_id;
    int32_t sprite_id;
    uint32_t img_type;
    uint32_t align;
    uint32_t str_off;
    float font_size;
    float color[4];
    float origin[2];
    float axis_x[2];
    float axis_y[2];
    float ppu_mul;
    uint32_t flags;
};

static_assert(sizeof(Header) == 48);
static_assert(sizeof(Glyph) == 36);
static_assert(sizeof(Sprite) == 48);
static_assert(sizeof(Page) == 16);
static_assert(sizeof(Node) == 80);

} // namespace pkui
