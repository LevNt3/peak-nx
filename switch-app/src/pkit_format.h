#pragma once

#include <cstdint>

namespace pkit {

static constexpr uint32_t kVersion = 1;

// Slot indices in items.pkit: 0 = Scout Chubby Hand, 1..16 = game::ItemId(1..16), 17 = Backpack
static constexpr uint32_t kSlotHand = 0;
static constexpr uint32_t kSlotBackpack = 17;
static constexpr uint32_t kMaxSlots = 20;

struct Header {
    char magic[4];
    uint32_t version;
    uint32_t mesh_count;
    uint32_t vtx_off;
    uint32_t vtx_size;
    uint32_t idx_off;
    uint32_t idx_size;
    uint32_t pad;
};

struct ItemMeshDesc {
    uint32_t slot_id;
    uint32_t vtx_offset; // in vertices
    uint32_t vtx_count;
    uint32_t idx_offset; // in uint32 indices
    uint32_t idx_count;
    float base_color[3]; // linear RGB from prefab Material
};

static_assert(sizeof(Header) == 32);
static_assert(sizeof(ItemMeshDesc) == 32);

} // namespace pkit
