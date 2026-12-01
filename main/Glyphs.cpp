#include "Glyphs.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Assets.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

namespace glyphs {
namespace {

constexpr const char* TAG = "glyphs";

constexpr uint32_t kMagic = 0x31594C47;  // "GLY1", little-endian
constexpr uint16_t kFormat = 1;
constexpr size_t kHeader = 24;
constexpr size_t kRecord = 32;
constexpr size_t kBlobMax = 16 * 1024;  // what the page may post
constexpr uint32_t kSlotMagic = 0x314C5347;  // "GSL1"

struct SlotHead {
  uint32_t magic;
  uint32_t seq;
  uint32_t len;
};
static_assert(sizeof(SlotHead) == 12, "the slot header is written byte for byte");

// The slot holds the header and the blob; the page is told the limit.
constexpr size_t kStoreMax = assets::kGlyphSlot - sizeof(SlotHead);

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint8_t* psram(size_t n) {
  return static_cast<uint8_t*>(heap_caps_malloc(n, MALLOC_CAP_SPIRAM));
}

// The set in use. A glyph's alpha buffer belongs to it and is freed when the
// set is replaced.
Glyph s_glyphs[kMax];
uint8_t* s_alpha[kMax];
int s_count = 0;
uint8_t* s_blob = nullptr;
size_t s_blobLen = 0;
bool s_stored = false;
uint32_t s_generation = 0;

// The set a frame may still be reading. A POST frees the old masks and blob at
// once; the UI task could be halfway through drawing them. Keeping one
// generation alive costs a few kilobytes and removes the race.
uint8_t* s_retiredAlpha[kMax];
int s_retiredCount = 0;
uint8_t* s_retiredBlob = nullptr;

void retire() {
  for (int i = 0; i < s_retiredCount; ++i) heap_caps_free(s_retiredAlpha[i]);
  if (s_retiredBlob != nullptr) heap_caps_free(s_retiredBlob);
  s_retiredCount = 0;
  s_retiredBlob = nullptr;
  for (int i = 0; i < s_count; ++i) {
    s_retiredAlpha[i] = s_alpha[i];
    s_alpha[i] = nullptr;
  }
  s_retiredCount = s_count;
  s_retiredBlob = s_blob;
  s_blob = nullptr;
}

// Scratch for a set being validated. Static, not on the caller's stack: it is
// over a kilobyte, and the httpd task's stack is not generous.
struct Built {
  Glyph glyphs[kMax];
  uint8_t* alpha[kMax];
  int count;
};
Built s_built;

void release(Built& b) {
  for (int i = 0; i < b.count && i < kMax; ++i) {
    if (b.alpha[i] != nullptr) heap_caps_free(b.alpha[i]);
    b.alpha[i] = nullptr;
  }
  b.count = 0;
}

// One 4-bit mask, scaled for this scope. The source box for each output pixel is
// computed in integers so the rows partition exactly: no pixel is read twice,
// none is skipped, and the last one cannot run off the end.
//
// The mask is authored in "600 px scope" pixels; this board draws kPx/32 of that.
// A mask authored at the board's own kPx therefore comes out 1:1 — no resampling,
// which is what made every glyph soft when the page always authored at 48.
bool scaleMask(const uint8_t* src, int w, int h, uint8_t** out, int* ow, int* oh) {
  const int stride = (w + 1) / 2;
  const int base = std::max(w, h);
  const int target = std::clamp(static_cast<int>(std::lround(base * static_cast<float>(kPx) / 32.0f)),
                                8, std::max(8, kMaxPx));
  const float k = static_cast<float>(target) / base;
  const int tw = std::clamp(static_cast<int>(std::lround(w * k)), 1, kMaxPx);
  const int th = std::clamp(static_cast<int>(std::lround(h * k)), 1, kMaxPx);
  uint8_t* dst = psram(static_cast<size_t>(tw) * th);
  if (dst == nullptr) return false;
  for (int y = 0; y < th; ++y) {
    const int sy0 = y * h / th;
    const int sy1 = std::max(sy0 + 1, (y + 1) * h / th);
    for (int x = 0; x < tw; ++x) {
      const int sx0 = x * w / tw;
      const int sx1 = std::max(sx0 + 1, (x + 1) * w / tw);
      int sum = 0, n = 0;
      for (int sy = sy0; sy < sy1; ++sy) {
        for (int sx = sx0; sx < sx1; ++sx) {
          const uint8_t byte = src[sy * stride + (sx >> 1)];
          sum += (sx & 1) != 0 ? (byte & 0x0F) : (byte >> 4);
          ++n;
        }
      }
      dst[y * tw + x] = n > 0 ? static_cast<uint8_t>(std::lround(sum * 255.0 / (n * 15.0))) : 0;
    }
  }
  *out = dst;
  *ow = tw;
  *oh = th;
  return true;
}

// Everything is checked into locals first; the caller publishes only if this
// returns true, so a rejected blob never reaches the draw code.
bool build(const uint8_t* blob, size_t len, Built& out) {
  out.count = 0;
  if (len < kHeader || len > kBlobMax) return false;
  if (rd32(blob) != kMagic || rd16(blob + 4) != kFormat || rd16(blob + 6) != kHeader) {
    ESP_LOGW(TAG, "not a landmark set: magic %08lx format %u header %u",
             static_cast<unsigned long>(rd32(blob)), rd16(blob + 4), rd16(blob + 6));
    return false;
  }
  const uint32_t payload = rd32(blob + 8);
  if (payload + kHeader != len) {
    ESP_LOGW(TAG, "length %u does not match the header's %u", static_cast<unsigned>(len), payload);
    return false;
  }
  if (assets::crc32(blob + kHeader, payload) != rd32(blob + 12)) {
    ESP_LOGW(TAG, "crc mismatch");
    return false;
  }
  const int count = rd16(blob + 16);
  if (count > kMax || kHeader + static_cast<size_t>(count) * kRecord > len) {
    ESP_LOGW(TAG, "%d landmarks do not fit in %u bytes", count, static_cast<unsigned>(len));
    return false;
  }

  for (int i = 0; i < count; ++i) {
    const uint8_t* r = blob + kHeader + static_cast<size_t>(i) * kRecord;
    const int32_t lat = static_cast<int32_t>(rd32(r));
    const int32_t lon = static_cast<int32_t>(rd32(r + 4));
    const int w = r[10], h = r[11];
    const uint32_t off = rd32(r + 12);
    if (lat < -900000000 || lat > 900000000 || lon < -1800000000 || lon > 1800000000) {
      ESP_LOGW(TAG, "landmark %d is at %ld,%ld", i, static_cast<long>(lat), static_cast<long>(lon));
      release(out);
      return false;
    }
    if (w < 1 || w > 64 || h < 1 || h > 64) {
      ESP_LOGW(TAG, "landmark %d is %dx%d", i, w, h);
      release(out);
      return false;
    }
    const size_t stride = (static_cast<size_t>(w) + 1) / 2;
    const size_t bytes = stride * static_cast<size_t>(h);
    if (off < static_cast<uint32_t>(count) * kRecord || off > payload || bytes > payload - off) {
      ESP_LOGW(TAG, "landmark %d points outside the payload", i);
      release(out);
      return false;
    }

    Glyph& g = out.glyphs[out.count];
    g.lat = lat / 1e7;
    g.lon = lon / 1e7;
    g.rgb565 = rd16(r + 8);
    int tw = 0, th = 0;
    uint8_t* mask = nullptr;
    if (!scaleMask(blob + kHeader + off, w, h, &mask, &tw, &th)) {
      ESP_LOGW(TAG, "no PSRAM for landmark %d", i);
      release(out);
      return false;
    }
    g.w = tw;
    g.h = th;
    g.alpha = mask;
    memset(g.name, 0, sizeof g.name);
    for (size_t c = 0; c < 16; ++c) {
      const uint8_t ch = r[16 + c];
      if (ch == 0) break;
      if (ch < 0x20 || ch > 0x7E) {
        ESP_LOGW(TAG, "landmark %d has a control character in its name", i);
        heap_caps_free(mask);
        release(out);
        return false;
      }
      g.name[c] = static_cast<char>(ch);
    }
    out.alpha[out.count] = mask;
    ++out.count;
  }
  return true;
}

}  // namespace

int count() { return s_count; }

const Glyph* at(int i) { return i >= 0 && i < s_count ? &s_glyphs[i] : nullptr; }

const uint8_t* blob() { return s_blob; }
size_t blobLen() { return s_blobLen; }
bool stored() { return s_stored; }
uint32_t generation() { return s_generation; }

bool adopt(const uint8_t* blob, size_t len) {
  Built& b = s_built;
  b.count = 0;
  if (!build(blob, len, b)) return false;
  uint8_t* copy = static_cast<uint8_t*>(psram(len));
  if (copy == nullptr) {
    release(b);
    ESP_LOGW(TAG, "no PSRAM for a %u byte set", static_cast<unsigned>(len));
    return false;
  }
  memcpy(copy, blob, len);

  retire();
  s_blob = copy;
  s_blobLen = len;
  s_count = b.count;
  for (int i = 0; i < b.count; ++i) {
    s_glyphs[i] = b.glyphs[i];
    s_alpha[i] = b.alpha[i];
  }
  s_stored = false;
  ++s_generation;
  ESP_LOGI(TAG, "landmarks in use: %d, %u bytes", s_count, static_cast<unsigned>(len));
  return true;
}

void clear() {
  retire();
  s_count = 0;
  s_blob = nullptr;
  s_blobLen = 0;
  s_stored = false;
  ++s_generation;
}

bool persist(const uint8_t* blob, size_t len) {
  if (blob == nullptr || len < kHeader || len > kStoreMax) return false;
  const esp_partition_t* part = assets::partition();
  if (part == nullptr) return false;

  SlotHead heads[2] = {};
  for (int s = 0; s < 2; ++s) {
    esp_partition_read(part, assets::kGlyphBase + s * assets::kGlyphSlot, &heads[s], sizeof(SlotHead));
  }
  const bool valid0 = heads[0].magic == kSlotMagic && heads[0].len >= kHeader && heads[0].len <= kStoreMax;
  const bool valid1 = heads[1].magic == kSlotMagic && heads[1].len >= kHeader && heads[1].len <= kStoreMax;

  size_t target = 0;
  uint32_t newest = 0;
  if (valid0 && valid1) {
    target = heads[0].seq >= heads[1].seq ? 1 : 0;  // overwrite the older one
    newest = std::max(heads[0].seq, heads[1].seq);
  } else if (valid0) {
    target = 1;
    newest = heads[0].seq;
  } else if (valid1) {
    target = 0;
    newest = heads[1].seq;
  }
  const uint32_t seq = newest + 1;
  const size_t offset = assets::kGlyphBase + target * assets::kGlyphSlot;
  const size_t sectors = (sizeof(SlotHead) + len + 4095) / 4096;
  if (esp_partition_erase_range(part, offset, sectors * 4096) != ESP_OK) {
    ESP_LOGW(TAG, "erase slot %u failed", static_cast<unsigned>(target));
    return false;
  }
  const SlotHead head = {kSlotMagic, seq, static_cast<uint32_t>(len)};
  if (esp_partition_write(part, offset, &head, sizeof head) != ESP_OK ||
      esp_partition_write(part, offset + sizeof head, blob, len) != ESP_OK) {
    ESP_LOGW(TAG, "write slot %u failed", static_cast<unsigned>(target));
    return false;
  }

  // Read it back rather than trusting the write.
  SlotHead back = {};
  uint8_t first = 0;
  if (esp_partition_read(part, offset, &back, sizeof back) != ESP_OK ||
      esp_partition_read(part, offset + sizeof head, &first, 1) != ESP_OK) {
    return false;
  }
  if (back.magic != kSlotMagic || back.len != len || back.seq != seq || first != blob[0]) {
    ESP_LOGW(TAG, "slot %u did not read back", static_cast<unsigned>(target));
    return false;
  }
  s_stored = true;
  ++s_generation;
  ESP_LOGI(TAG, "landmarks stored in slot %u (%u bytes, seq %lu)", static_cast<unsigned>(target),
           static_cast<unsigned>(len), static_cast<unsigned long>(seq));
  return true;
}

bool restore() {
  const esp_partition_t* part = assets::partition();
  if (part == nullptr) return false;

  SlotHead heads[2] = {};
  for (int s = 0; s < 2; ++s) {
    esp_partition_read(part, assets::kGlyphBase + s * assets::kGlyphSlot, &heads[s], sizeof(SlotHead));
  }
  // Newest first, then the other slot: a slot that fails its CRC should not
  // cost the one behind it.
  for (int pass = 0; pass < 2; ++pass) {
    int pick = -1;
    for (int s = 0; s < 2; ++s) {
      if (heads[s].magic != kSlotMagic || heads[s].len < kHeader || heads[s].len > kStoreMax) continue;
      if (pick < 0 || heads[s].seq > heads[pick].seq) pick = s;
    }
    if (pick < 0) break;
    uint8_t* buf = psram(heads[pick].len);
    if (buf != nullptr) {
      const esp_err_t err =
          esp_partition_read(part, assets::kGlyphBase + pick * assets::kGlyphSlot + sizeof(SlotHead),
                             buf, heads[pick].len);
      const bool ok = err == ESP_OK && adopt(buf, heads[pick].len);
      heap_caps_free(buf);
      if (ok) {
        s_stored = true;
        ESP_LOGI(TAG, "landmarks restored: %d, %u bytes", s_count,
                 static_cast<unsigned>(heads[pick].len));
        return true;
      }
    }
    heads[pick].magic = 0;  // try the other slot
  }
  return false;
}

}  // namespace glyphs
