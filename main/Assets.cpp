#include "Assets.h"

namespace assets {

const esp_partition_t* partition() {
  return esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                  static_cast<esp_partition_subtype_t>(0x40), "assets");
}

// The usual reflected CRC-32, bit at a time: the blobs are a few kilobytes and
// written once, so a table would only add flash.
uint32_t crc32(const uint8_t* p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) {
    c ^= p[i];
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
  }
  return c ^ 0xFFFFFFFFu;
}

}  // namespace assets
