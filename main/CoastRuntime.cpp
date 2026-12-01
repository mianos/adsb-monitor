#include "CoastRuntime.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "Assets.h"
#include "CoastData.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_partition.h"

namespace coast {
namespace {

constexpr const char* TAG = "coast";

// Where the map service lives. A customer's panel is on their network, not ours,
// so this has to be a public name.
constexpr const char* kMapUrl = "https://adsb.mianos.com/v1/coast";

constexpr uint32_t kMagic = 0x54534341;  // "ACST", little-endian
constexpr uint16_t kFormat = 1;
constexpr size_t kHeaderBytes = 40;
constexpr size_t kBlobMax = 60 * 1024;

constexpr uint32_t kSlotMagic = 0x31545343;  // "CST1"
constexpr size_t kSlotSize = assets::kCoastSlot;
constexpr const char* kPartition = "assets";

struct SlotHead {
  uint32_t magic;
  uint32_t seq;
  uint32_t len;
};

uint8_t* s_blob = nullptr;  // PSRAM copy of the blob in use
size_t s_blobLen = 0;
bool s_fromFlash = false;
bool s_fetched = false;

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

// The body comes back through the event handler, the same way Feed.cpp takes the
// aircraft JSON, so a slow network is the client's problem rather than ours.
struct Sink {
  uint8_t* buf;
  size_t len;
  bool whole;  // set when the client has delivered the whole body
};

esp_err_t onData(esp_http_client_event_t* e) {
  auto* sink = static_cast<Sink*>(e->user_data);
  switch (e->event_id) {
    case HTTP_EVENT_ON_DATA:
      if (e->data_len <= 0) break;
      if (sink->len + static_cast<size_t>(e->data_len) <= kBlobMax) {
        memcpy(sink->buf + sink->len, e->data, static_cast<size_t>(e->data_len));
        sink->len += static_cast<size_t>(e->data_len);
      }
      break;
    case HTTP_EVENT_ON_FINISH:
      sink->whole = true;
      break;
    default:
      break;
  }
  return ESP_OK;
}

uint8_t* psram(size_t n) {
  return static_cast<uint8_t*>(heap_caps_malloc(n, MALLOC_CAP_SPIRAM));
}

// Checks a blob and points the tables at it. `copy` is a PSRAM buffer holding the
// whole blob; the arrays are addressed inside it, so nothing is duplicated.
//
// Everything is validated before a single pointer is written: a rejected blob must
// not leave the draw code looking into a buffer that is about to be freed.
bool point(const uint8_t* copy, size_t len) {
  if (len < kHeaderBytes || len > kBlobMax) return false;
  if (rd32(copy) != kMagic || rd16(copy + 4) != kFormat || rd16(copy + 6) != kHeaderBytes) {
    ESP_LOGW(TAG, "not a map: magic %08lx format %u header %u", static_cast<unsigned long>(rd32(copy)),
             rd16(copy + 4), rd16(copy + 6));
    return false;
  }
  const uint32_t payload = rd32(copy + 8);
  if (payload + kHeaderBytes != len) {
    ESP_LOGW(TAG, "length %u does not match the header", static_cast<unsigned>(len));
    return false;
  }
  if (assets::crc32(copy + kHeaderBytes, payload) != rd32(copy + 12)) {
    ESP_LOGW(TAG, "crc mismatch");
    return false;
  }
  const uint16_t scope = rd16(copy + 24);
  const uint16_t radius = rd16(copy + 26);
  const int scales = copy[28];
  const int spacing = copy[29];
  const int shades = copy[30];
  const int nLines = rd16(copy + 32);
  const int nDelta = rd16(copy + 34);
  if (scope != kScope || radius != kRadiusPx) {
    ESP_LOGW(TAG, "cut for another panel: scope %u radius %u", scope, radius);
    return false;
  }
  if (scales != kScales) {
    ESP_LOGW(TAG, "expects %d ranges, blob has %d", kScales, scales);
    return false;
  }
  if (spacing < 1 || spacing > 8 || shades < 1 || shades > 3) {
    ESP_LOGW(TAG, "shading out of range: spacing %d count %d", spacing, shades);
    return false;
  }

  // The tables, in the order the format declares them, with the same 2-byte
  // alignment the generator wrote. Adding them up first says whether the blob is
  // long enough for the counts it claims.
  const size_t need = 4 * scales + 2 * (scales + 1) + 2 * nLines + 2 * nLines + nLines +
                      (nLines & 1) + 2 * (nLines + 1) + nDelta;
  if (need > payload) {
    ESP_LOGW(TAG, "counts need %u bytes, payload is %u", static_cast<unsigned>(need), payload);
    return false;
  }
  const uint8_t* p = copy + kHeaderBytes;
  const float* ranges = reinterpret_cast<const float*>(p);
  for (int i = 0; i < kScales; ++i) {
    if (std::fabs(ranges[i] - kRangeNm[i]) > 0.01f) {
      ESP_LOGW(TAG, "range %d is %g nm, the scope draws %g", i, ranges[i], kRangeNm[i]);
      return false;
    }
  }

  // Validated. Point the draw code at it.
  p += 4 * scales;
  scaleStart = reinterpret_cast<const uint16_t*>(p);
  p += 2 * (scales + 1);
  lineX = reinterpret_cast<const int16_t*>(p);
  p += 2 * nLines;
  lineY = reinterpret_cast<const int16_t*>(p);
  p += 2 * nLines;
  lineLand = reinterpret_cast<const int8_t*>(p);
  p += nLines;
  if (nLines & 1) p += 1;  // keep the u16 table aligned
  lineDelta = reinterpret_cast<const uint16_t*>(p);
  p += 2 * (nLines + 1);
  delta = reinterpret_cast<const int8_t*>(p);

  lines = nLines;
  lineSpacing = spacing;
  lineCount = shades;
  homeLat = static_cast<double>(static_cast<int32_t>(rd32(copy + 16))) / 1e7;
  homeLon = static_cast<double>(static_cast<int32_t>(rd32(copy + 20))) / 1e7;
  return true;
}

}  // namespace

const int16_t* lineX = kLineX;
const int16_t* lineY = kLineY;
const int8_t* lineLand = kLineLand;
const uint16_t* lineDelta = kLineDelta;
const int8_t* delta = kDelta;
const uint16_t* scaleStart = kScaleStart;
int lines = sizeof(kLineX) / sizeof(kLineX[0]);
int lineSpacing = kLineSpacing;
int lineCount = kLineCount;
double homeLat = kHomeLat;
double homeLon = kHomeLon;

const char* source() {
  if (s_blob == nullptr) return "compiled";
  return s_fromFlash ? "flash" : "fetched";
}

bool fromFlash() { return s_blob != nullptr && s_fromFlash; }

void useCompiled() {
  lineX = kLineX;
  lineY = kLineY;
  lineLand = kLineLand;
  lineDelta = kLineDelta;
  delta = kDelta;
  scaleStart = kScaleStart;
  lines = sizeof(kLineX) / sizeof(kLineX[0]);
  lineSpacing = kLineSpacing;
  lineCount = kLineCount;
  homeLat = kHomeLat;
  homeLon = kHomeLon;
  s_fromFlash = false;
}

bool adopt(const uint8_t* blob, size_t len) {
  uint8_t* copy = psram(len);
  if (copy == nullptr) {
    ESP_LOGW(TAG, "no PSRAM for %u bytes", static_cast<unsigned>(len));
    return false;
  }
  memcpy(copy, blob, len);
  if (!point(copy, len)) {
    heap_caps_free(copy);
    return false;
  }
  if (s_blob != nullptr) heap_caps_free(s_blob);
  s_blob = copy;
  s_blobLen = len;
  s_fromFlash = false;
  s_fetched = true;
  return true;
}

bool matches(double lat, double lon) {
  constexpr double kDegPerNm = 1.0 / 60.0;
  const double dlat = lat - homeLat;
  double dlon = lon - homeLon;
  while (dlon > 180.0) dlon -= 360.0;
  while (dlon < -180.0) dlon += 360.0;
  const double nm = std::sqrt(dlat * dlat + dlon * dlon * std::cos(lat * 3.14159265 / 180.0) *
                                                   std::cos(lat * 3.14159265 / 180.0)) /
                    kDegPerNm;
  return nm < 0.1;
}

bool restore() {
  const esp_partition_t* part = assets::partition();
  if (part == nullptr) {
    ESP_LOGI(TAG, "no %s partition; the compiled map is all there is", kPartition);
    return false;
  }
  bool loaded = false;
  uint32_t bestSeq = 0;
  uint8_t* best = nullptr;
  size_t bestLen = 0;
  for (size_t slot = 0; slot < 2; ++slot) {
    SlotHead head = {};
    if (esp_partition_read(part, slot * kSlotSize, &head, sizeof head) != ESP_OK) continue;
    if (head.magic != kSlotMagic || head.len < kHeaderBytes || head.len > kSlotSize - sizeof head) {
      continue;
    }
    uint8_t* buf = psram(head.len);
    if (buf == nullptr) continue;
    if (esp_partition_read(part, slot * kSlotSize + sizeof head, buf, head.len) != ESP_OK) {
      heap_caps_free(buf);
      continue;
    }
    // A slot that fails its check is skipped, which is the whole point of keeping
    // two: a torn write costs the newer map, not the old one.
    if (point(buf, head.len) && (!loaded || head.seq > bestSeq)) {
      if (best != nullptr) heap_caps_free(best);
      best = buf;
      bestLen = head.len;
      bestSeq = head.seq;
      loaded = true;
    } else {
      heap_caps_free(buf);
    }
  }
  if (!loaded) {
    useCompiled();
    return false;
  }
  if (s_blob != nullptr) heap_caps_free(s_blob);
  s_blob = best;
  s_blobLen = bestLen;
  s_fromFlash = true;
  s_fetched = false;
  ESP_LOGI(TAG, "map restored from flash: %.5f,%.5f, %d lines", homeLat, homeLon, lines);
  return true;
}

bool persist(const uint8_t* blob, size_t len) {
  if (len < kHeaderBytes || len > kSlotSize - sizeof(SlotHead)) return false;
  const esp_partition_t* part = assets::partition();
  if (part == nullptr) return false;

  SlotHead heads[2] = {};
  for (size_t slot = 0; slot < 2; ++slot) {
    esp_partition_read(part, slot * kSlotSize, &heads[slot], sizeof(SlotHead));
  }
  const bool slot0Valid = heads[0].magic == kSlotMagic && heads[0].len != 0;
  const bool slot1Valid = heads[1].magic == kSlotMagic && heads[1].len != 0;
  size_t target = 1;
  if (slot0Valid && (!slot1Valid || heads[0].seq <= heads[1].seq)) target = 1;
  else target = 0;
  const uint32_t newest = slot0Valid && (!slot1Valid || heads[0].seq > heads[1].seq)
                              ? heads[0].seq
                              : (slot1Valid ? heads[1].seq : 0);
  const uint32_t seq = newest + 1;

  const size_t offset = target * kSlotSize;
  const size_t sectors = (sizeof(SlotHead) + len + 4095) / 4096;
  if (esp_partition_erase_range(part, offset, sectors * 4096) != ESP_OK) return false;
  const SlotHead head = {kSlotMagic, seq, static_cast<uint32_t>(len)};
  if (esp_partition_write(part, offset, &head, sizeof head) != ESP_OK) return false;
  if (esp_partition_write(part, offset + sizeof head, blob, len) != ESP_OK) return false;

  // Read it back rather than trusting the write.
  SlotHead back = {};
  if (esp_partition_read(part, offset, &back, sizeof back) != ESP_OK) return false;
  if (back.magic != kSlotMagic || back.len != len || back.seq != seq) return false;
  ESP_LOGI(TAG, "map stored in slot %u (%u bytes, seq %lu)", static_cast<unsigned>(target),
           static_cast<unsigned>(len), static_cast<unsigned long>(seq));
  s_fromFlash = true;
  return true;
}

bool fetch(double lat, double lon, size_t* bytes) {
  static char url[320];
  static_assert(kScales == 4, "the query lists the four ranges by name");
  snprintf(url, sizeof url,
           "%s?lat=%.7f&lon=%.7f&scope=%d&radius=%d&ranges=%g,%g,%g,%g&spacing=%d"
           "&shade=5,10,25&v=1",
           kMapUrl, lat, lon, kScope, kRadiusPx, kRangeNm[0], kRangeNm[1], kRangeNm[2],
           kRangeNm[3], lineSpacing);

  static uint8_t* buf = nullptr;
  if (buf == nullptr) buf = psram(kBlobMax);
  if (buf == nullptr) return false;
  static Sink sink;
  sink.buf = buf;
  sink.len = 0;
  sink.whole = false;

  esp_http_client_config_t cfg = {};
  cfg.url = url;
  cfg.timeout_ms = 90000;  // a cold map can take a minute at the far end
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.buffer_size = 2048;
  cfg.buffer_size_tx = 512;
  cfg.event_handler = onData;
  cfg.user_data = &sink;
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (client == nullptr) return false;
  esp_http_client_set_header(client, "User-Agent", "adsb-monitor/1 (esp32)");

  // One perform() rather than a read loop: it is what the feed uses for 20 KB
  // every five seconds, and a hand-rolled loop here kept stopping at whatever
  // had arrived when a read happened to return zero.
  bool ok = false;
  const esp_err_t err = esp_http_client_perform(client);
  const int status = esp_http_client_get_status_code(client);
  if (err == ESP_OK && status == 200) {
    if (!sink.whole) {
      ESP_LOGW(TAG, "short read: %u of %d bytes", static_cast<unsigned>(sink.len),
               esp_http_client_get_content_length(client));
    } else if (sink.len >= kHeaderBytes && adopt(sink.buf, sink.len)) {
      ok = true;
      if (!persist(sink.buf, sink.len)) {
        // Still drawable, just not kept: the next boot fetches it again.
        ESP_LOGW(TAG, "map adopted but not stored in flash");
      }
    }
  } else if (err != ESP_OK) {
    ESP_LOGW(TAG, "map service unreachable (%s)", esp_err_to_name(err));
  } else {
    ESP_LOGW(TAG, "map service said %d", status);
  }
  esp_http_client_cleanup(client);
  const size_t got = sink.len;
  if (ok && bytes != nullptr) *bytes = got;
  return ok;
}

namespace {

uint8_t* s_export = nullptr;
size_t s_exportLen = 0;

void put16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

void put32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16);
  p[3] = static_cast<uint8_t>(v >> 24);
}

// The page draws the coastline under the landmarks, and the compiled map is not
// a blob. It is the same seven tables in the same order, so write the blob the
// generator would have written, once, and hand that over instead.
bool exportCompiled(const uint8_t** out, size_t* len) {
  if (s_export == nullptr) {
    const int nLines = lines;
    const int nDelta = lineDelta[nLines];
    const size_t payload = 4 * kScales + 2 * (kScales + 1) + 2 * nLines + 2 * nLines + nLines +
                           (nLines & 1) + 2 * (nLines + 1) + nDelta;
    const size_t total = kHeaderBytes + payload;
    uint8_t* b = psram(total);
    if (b == nullptr) return false;
    memset(b, 0, total);
    put32(b, kMagic);
    put16(b + 4, kFormat);
    put16(b + 6, kHeaderBytes);
    put32(b + 8, static_cast<uint32_t>(payload));
    put32(b + 16, static_cast<uint32_t>(static_cast<int32_t>(std::lround(homeLat * 1e7))));
    put32(b + 20, static_cast<uint32_t>(static_cast<int32_t>(std::lround(homeLon * 1e7))));
    put16(b + 24, static_cast<uint16_t>(kScope));
    put16(b + 26, static_cast<uint16_t>(kRadiusPx));
    b[28] = static_cast<uint8_t>(kScales);
    b[29] = static_cast<uint8_t>(lineSpacing);
    b[30] = static_cast<uint8_t>(lineCount);
    put16(b + 32, static_cast<uint16_t>(nLines));
    put16(b + 34, static_cast<uint16_t>(nDelta));

    uint8_t* p = b + kHeaderBytes;
    for (int i = 0; i < kScales; ++i) {
      const float v = kRangeNm[i];
      memcpy(p, &v, sizeof v);
      p += sizeof v;
    }
    for (int i = 0; i <= kScales; ++i) {
      put16(p, scaleStart[i]);
      p += 2;
    }
    for (int i = 0; i < nLines; ++i) {
      put16(p, static_cast<uint16_t>(lineX[i]));
      p += 2;
    }
    for (int i = 0; i < nLines; ++i) {
      put16(p, static_cast<uint16_t>(lineY[i]));
      p += 2;
    }
    for (int i = 0; i < nLines; ++i) *p++ = static_cast<uint8_t>(lineLand[i]);
    if ((nLines & 1) != 0) *p++ = 0;  // the tables are 2-byte aligned
    for (int i = 0; i <= nLines; ++i) {
      put16(p, lineDelta[i]);
      p += 2;
    }
    memcpy(p, delta, static_cast<size_t>(nDelta));
    p += nDelta;
    if (static_cast<size_t>(p - b) != total) {
      ESP_LOGE(TAG, "exported map is %u bytes, the header says %u", static_cast<unsigned>(p - b),
               static_cast<unsigned>(total));
      heap_caps_free(b);
      return false;
    }
    put32(b + 12, assets::crc32(b + kHeaderBytes, payload));
    s_export = b;
    s_exportLen = total;
  }
  *out = s_export;
  *len = s_exportLen;
  return true;
}

}  // namespace

bool blob(const uint8_t** out, size_t* len) {
  if (out == nullptr || len == nullptr) return false;
  if (s_blob != nullptr) {
    *out = s_blob;
    *len = s_blobLen;
    return true;
  }
  return exportCompiled(out, len);
}

}  // namespace coast
