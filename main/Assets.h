#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_partition.h"

// The 128 KB `assets` data partition at 0xC20000, shared by the two things too
// big for NVS and written at run time: the fetched coastline and the landmarks
// drawn on the scope.
//
//   0x00000  coastline slot 0   56 KB
//   0x0E000  coastline slot 1   56 KB
//   0x1C000  landmark slot 0     8 KB
//   0x1E000  landmark slot 1     8 KB
//
// Two slots each, because a write tears the slot it is writing: the previous
// copy has to still be somewhere else. Both users pick the newest slot that
// passes its CRC, so a torn write costs the new copy and not the old one.
namespace assets {

constexpr size_t kCoastSlot = 0xE000;  // 56 KB: a Sydney map is 7 KB, a fjord 40
constexpr int kCoastSlots = 2;
constexpr size_t kGlyphBase = kCoastSlot * kCoastSlots;
constexpr size_t kGlyphSlot = 0x2000;  // 8 KB: about a dozen 40 px landmarks
constexpr int kGlyphSlots = 2;

static_assert(kGlyphBase + kGlyphSlot * kGlyphSlots == 0x20000,
              "the slots must fill the assets partition");

const esp_partition_t* partition();
uint32_t crc32(const uint8_t* p, size_t n);

}  // namespace assets
