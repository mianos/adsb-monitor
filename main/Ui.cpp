#include "Ui.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <numeric>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Board.h"
#include "CoastData.h"
#include "CoastRuntime.h"
#include "Ctl.h"
#include "Display.h"
#include "Feed.h"
#include "Geo.h"
#include "Glyphs.h"
#include "Layout.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace ui {
namespace {

constexpr int kScope = board::kHeight;  // square scope, full height
constexpr int kScopeR = kScope / 2 - 10;
// The coast tables are pixels from the centre, cut for one scope and one radius;
// a table baked for the other panel would draw the wrong place at the wrong size.
static_assert(coast::kScope == kScope, "coastline baked for another scope");
static_assert(coast::kRadiusPx == kScopeR, "coastline baked for another radius");
// The case shows the scope through a round window; the square's corners are
// hidden, so everything on the scope is kept inside this radius.
constexpr int kVisibleR = kScope / 2 - 2;
constexpr int kPanelX = kScope;
constexpr int kPanelW = board::kWidth - kScope;
// Margin inside the panel's rectangular window, so its frame doesn't cover text.
constexpr int kInset = 4;
constexpr int kInnerW = kPanelW - 2 * kInset;
constexpr int kControlsH = 104;
constexpr int kListH = board::kHeight - 2 * kInset - kControlsH;
// On a panel with a header the list starts below it and gives up its height; on
// one without, kHeaderH is 0 and both are the list it always was.
constexpr int kListY = kInset + layout::kHeaderH;
constexpr int kListBodyH = kListH - layout::kHeaderH;
constexpr int kRowH = layout::kRowH;
constexpr int kMaxRows = 30;
constexpr size_t kTrailLen = 40;
constexpr int kPickRadiusPx = 22;
constexpr float kClusterPx = 18;
// Between polls an aircraft is carried on along its track at its ground speed,
// but not for ever if the feed goes quiet.
constexpr float kReckonMaxS = 30;
// A poll's correction to a shown position is spread over this long.
constexpr int64_t kEaseUs = 2000000;
constexpr float kEaseMaxNm = 2;  // bigger corrections just jump
// The sweep is decoration only: positions come from the feed, not the beam.
constexpr int64_t kSweepPeriodUs = 4000000;
constexpr uint32_t kSweepFrameMs = 66;
// A real fading wedge means blending a large area every frame, so the
// afterglow is a few fainter lines trailing the beam instead.
constexpr lv_opa_t kSweepOpa[] = {LV_OPA_50, LV_OPA_30, LV_OPA_20, LV_OPA_10};
constexpr float kSweepGap = 3 * 3.14159265f / 180;
constexpr float kSweepTrail = kSweepGap * (sizeof kSweepOpa - 1);
constexpr float kTwoPi = 2 * 3.14159265f;
// A blip is brightest just after the beam paints it and fades until the next
// pass, in steps so that each frame repaints the few crossing a step, not all.
constexpr int kGlowSteps = 4;
constexpr lv_opa_t kGlowFloor = LV_OPA_40;
// The list sits beside the dimmed blips, so at full brightness it shouts.
constexpr lv_opa_t kListOpa = LV_OPA_70;

const lv_color_t kBg = lv_color_hex(0x000000);
const lv_color_t kRing = lv_color_hex(0x1f4d2b);
// The shoreline is the one piece of geography that has to carry the eye, so it
// is the brightest green on the scope; the shading under it falls away into the
// dark, and the aircraft glyphs are brighter still.
const lv_color_t kCoast = lv_color_hex(0x2c604a);
// Inland shades, one per parallel, stepping darker outward so the band fades
// instead of ending on a hard edge. Deliberately dim: three continuous lines
// next to a bright shore read as clutter unless their own weight is low, so the
// brightest of them is only as dark as the whole band used to bottom out at
// (each level is roughly half its former value). The steps are still ~10 units
// of green apart, which keeps them separable on the panel and offline.
const lv_color_t kCoastHash[] = {lv_color_hex(0x1c4a36), lv_color_hex(0x163a29),
                                 lv_color_hex(0x102a1d)};
const lv_color_t kRingText = lv_color_hex(0x3f8f55);
const lv_color_t kText = lv_color_hex(0xe6e6e6);
const lv_color_t kDim = lv_color_hex(0x8a8a8a);
const lv_color_t kPanelBg = lv_color_hex(0x101418);
const lv_color_t kDivider = lv_color_hex(0x263038);
const lv_color_t kButton = lv_color_hex(0x263038);
const lv_color_t kButtonPressed = lv_color_hex(0x3a4a56);
const lv_color_t kSelect = lv_color_hex(0xffffff);
const lv_color_t kEmergency = lv_color_hex(0xff3030);
const lv_color_t kSweep = kRingText;
const lv_font_t* const kRadarFont = &lv_font_montserrat_10;

struct Point {
  float eastNm, northNm;
};

struct Cluster {
  float x, y;  // scope coordinates of the first member
  int count;
};

// Per-aircraft bookkeeping lives in PSRAM: internal RAM is nearly full and
// Wi-Fi wants what is left. Exceptions are off, so a failed allocation aborts.
template <class T>
struct Psram {
  using value_type = T;
  using is_always_equal = std::true_type;
  Psram() = default;
  template <class U>
  Psram(const Psram<U>&) {}
  T* allocate(size_t n) {
    void* p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM);
    if (!p) abort();
    return static_cast<T*>(p);
  }
  void deallocate(T* p, size_t) { heap_caps_free(p); }
  template <class U>
  bool operator==(const Psram<U>&) const { return true; }
  template <class U>
  bool operator!=(const Psram<U>&) const { return false; }
};
template <class T>
using PsVector = std::vector<T, Psram<T>>;
template <class V>
using HexMap = std::unordered_map<std::string, V, std::hash<std::string>, std::equal_to<std::string>,
                                  Psram<std::pair<const std::string, V>>>;

// Owned by the LVGL task (draw and event callbacks, the tick timer).
struct State {
  double homeLat = 0, homeLon = 0;
  int radiusNm = 25;
  Ground ground = Ground::Group;
  bool configOpen = false;
  bool coast = true;
  bool metric = false;
  std::shared_ptr<const Snapshot> snap = std::make_shared<Snapshot>();
  uint32_t generation = 0;
  std::string selected;  // hex
  HexMap<PsVector<Point>> trails;
  // Where each aircraft was shown when its latest fix arrived, relative to that
  // fix, so the marker eases over rather than jumps.
  struct Ease {
    float eastNm, northNm;
    int64_t sinceUs;
  };
  HexMap<Ease> ease;
  HexMap<int> labelSpot;  // last spot used, so labels don't flip about
  // With the sweep on, each aircraft stays where the beam last painted it, as on a real scope.
  HexMap<Point> painted;
  std::vector<std::string> rowHex;
  Net net = Net::Connecting;
  bool busy = false;      // something with a known end is being waited for
  float spin = 0;         // the busy arc's start angle, degrees
  std::string message;
  std::string error;
  // Where the settings page answers, once there is a lease: the mDNS name and the
  // address. Kept in the gear menu, and shown over the scope for a moment after
  // the board joins somewhere new.
  std::string host, ip;
  int lastMinute = -1;
} s;

// Written from other tasks, picked up by the tick timer.
std::mutex s_inMutex;
Net s_inNet = Net::Connecting;
bool s_inBusy = false;
std::string s_inMessage;
bool s_inHomeDirty = false;
double s_inLat = 0, s_inLon = 0;
int s_inRadius = 25;
Ground s_inGround = Ground::Group;
bool s_inCoast = true;
bool s_inSweep = true;
bool s_inMetric = false;
std::string s_inHost, s_inIp;
uint32_t s_inGlyphGen = 0;  // glyphs::generation() at the last change
uint32_t s_glyphGen = 0;    // what the background was last built for
void (*s_unitsChosen)(bool) = nullptr;
void (*s_groundChosen)(Ground) = nullptr;
void (*s_coastChosen)(bool) = nullptr;
void (*s_rangeChosen)(int) = nullptr;
void (*s_sweepChosen)(bool) = nullptr;

bool s_sweepOn = false;
float s_sweepAngle = 0;  // of the beam, radians clockwise from north; what drawScope draws

// List rows are created once and refilled, so a poll arriving mid-scroll
// doesn't delete the row under the finger. Every field the table can show is
// formatted here, once per poll, and drawn as text.
struct Row {
  lv_obj_t* obj;
  std::string name, type, alt, gs, trk, dist;
  // What was actually drawn when a field did not fit its column: LVGL holds the
  // pointer until the frame is flushed, so it cannot be a temporary.
  std::string cut;
  lv_color_t color;
};

lv_obj_t* s_scope;
lv_obj_t* s_scopeMsg;
lv_obj_t* s_clock;
lv_obj_t* s_status;
lv_obj_t* s_range;
lv_obj_t* s_rangeOut;
lv_obj_t* s_rangeIn;
lv_obj_t* s_configBtn;
lv_obj_t* s_controls;
bool s_ctrlOpen = false;
lv_obj_t* s_officeLbl;
lv_obj_t* s_deskLbl;
bool s_officeOn = false;
bool s_deskOn = false;
lv_obj_t* s_config;
lv_obj_t* s_controlsBox;
constexpr Ground kGroundModes[] = {Ground::Group, Ground::Show, Ground::Hide};
constexpr const char* kGroundNames[] = {"Group", "Show each", "Hide"};
lv_obj_t* s_groundOpts[3];
lv_obj_t* s_sweepBtn;
lv_obj_t* s_metricBtn;
lv_obj_t* s_coastBtn;
lv_obj_t* s_brightLabel;
int s_brightness = 80;
void (*s_brightChosen)(int) = nullptr;
void (*s_resetChosen)() = nullptr;
lv_obj_t* s_resetBtn = nullptr;
lv_obj_t* s_webHost = nullptr;
lv_obj_t* s_webIp = nullptr;
int64_t s_resetArmedAtUs = 0;  // 0 when the button is not armed
lv_obj_t* s_list;
lv_obj_t* s_header;
Row s_rows[kMaxRows];
lv_obj_t* s_detail;
lv_obj_t* s_detailTitle;
lv_obj_t* s_detailBody;

// Which of the baked ranges the scope is showing. The table decides the
// presets, so the screen and the coastline can never disagree.
int rangeIndex(float nm) {
  int best = 0;
  for (int i = 1; i < coast::kScales; ++i)
    if (std::abs(coast::kRangeNm[i] - nm) < std::abs(coast::kRangeNm[best] - nm)) best = i;
  return best;
}

lv_color_t altColor(const Aircraft& a) {
  if (a.emergency) return kEmergency;
  if (!a.hasAlt) return kDim;
  if (a.onGround) return lv_color_hex(0x9a9a9a);
  if (a.altFt < 2000) return lv_color_hex(0xff9a2e);
  if (a.altFt < 10000) return lv_color_hex(0xffe14d);
  if (a.altFt < 20000) return lv_color_hex(0x6be36b);
  if (a.altFt < 30000) return lv_color_hex(0x4dd8ff);
  return lv_color_hex(0xc58cff);
}

float viewNm() { return s.radiusNm; }
// Farthest an aircraft can be and still show on the radar (the edge of the window).
float radarLimitNm() { return viewNm() * kVisibleR / kScopeR; }

lv_point_precise_t pt(float x, float y) {
  return {static_cast<lv_value_precise_t>(std::lround(x)), static_cast<lv_value_precise_t>(std::lround(y))};
}

// Whether the aircraft gets its own marker, label, trail and tap target. A parked
// aircraft picked from the list is pulled out of its badge.
bool drawnSingly(const Aircraft& a) {
  return !a.onGround || s.ground == Ground::Show || (s.ground == Ground::Group && a.hex == s.selected);
}

bool overlaps(const lv_area_t& a, const lv_area_t& b) {
  return a.x1 <= b.x2 && b.x1 <= a.x2 && a.y1 <= b.y2 && b.y1 <= a.y2;
}

bool inWindow(const lv_area_t& a, int cx, int cy) {
  const int r2 = (kVisibleR - 2) * (kVisibleR - 2);
  for (int x : {a.x1, a.x2}) {
    for (int y : {a.y1, a.y2}) {
      if ((x - cx) * (x - cx) + (y - cy) * (y - cy) > r2) return false;
    }
  }
  return true;
}

// Setting a label repaints it even when nothing changed, so check first.
void setText(lv_obj_t* label, const char* text) {
  if (strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
}

void setTextColor(lv_obj_t* label, lv_color_t color) {
  if (!lv_color_eq(lv_obj_get_style_text_color(label, 0), color)) lv_obj_set_style_text_color(label, color, 0);
}

// Distances are kept in nm, as the feed and the radius setting use them.
float distOut(float nm) { return s.metric ? nm * 1.852f : nm; }
const char* distUnit() { return s.metric ? " km" : " nm"; }

void rangeText(char* buf, size_t len, float nm, const char* suffix) {
  const float d = distOut(nm);
  snprintf(buf, len, d < 10 ? "%.1f%s" : "%.0f%s", d, suffix);
}

const Aircraft* findSelected();
bool renderBackground();

// Screen position relative to the scope centre.
void toScope(float eastNm, float northNm, float& x, float& y) {
  const float scale = kScopeR / viewNm();
  x = eastNm * scale;
  y = -northNm * scale;
}

void position(const Aircraft& a, float& eastNm, float& northNm) {
  eastNm = a.distNm * std::sin(a.bearing * geo::kDeg);
  northNm = a.distNm * std::cos(a.bearing * geo::kDeg);
}

// The fix carried forward to now along the track at the ground speed.
void reckoned(const Aircraft& a, int64_t nowUs, float& eastNm, float& northNm) {
  position(a, eastNm, northNm);
  if (a.onGround || a.gsKt <= 0 || !a.hasTrack) return;
  const float ageS = std::clamp((nowUs - s.snap->fetchedUs) / 1e6f + a.posAgeS, 0.0f, kReckonMaxS);
  const float nm = a.gsKt * ageS / 3600;
  eastNm += nm * std::sin(a.track * geo::kDeg);
  northNm += nm * std::cos(a.track * geo::kDeg);
}

// Where the aircraft is drawn: reckoned, plus what is left of the correction the
// latest fix made to the position shown before it.
void shownPosition(const Aircraft& a, int64_t nowUs, float& eastNm, float& northNm) {
  reckoned(a, nowUs, eastNm, northNm);
  auto it = s.ease.find(a.hex);
  if (it == s.ease.end()) return;
  const float left = 1 - static_cast<float>(nowUs - it->second.sinceUs) / kEaseUs;
  if (left <= 0) return;
  eastNm += it->second.eastNm * left;
  northNm += it->second.northNm * left;
}

// False for an aircraft the sweep hasn't reached yet.
bool drawnPosition(const Aircraft& a, int64_t nowUs, float& eastNm, float& northNm) {
  if (s_sweepOn) {
    auto it = s.painted.find(a.hex);
    if (it == s.painted.end()) return false;
    eastNm = it->second.eastNm;
    northNm = it->second.northNm;
    return true;
  }
  shownPosition(a, nowUs, eastNm, northNm);
  return true;
}

bool unpainted(const Aircraft& a) { return s_sweepOn && !s.painted.count(a.hex); }

// Called with the new snapshot in place and shown holding where each aircraft
// was drawn a moment before it arrived.
void startEasing(const HexMap<Point>& shown, int64_t nowUs) {
  HexMap<State::Ease> next;
  for (const Aircraft& a : s.snap->aircraft) {
    auto it = shown.find(a.hex);
    if (it == shown.end()) continue;
    float east, north;
    reckoned(a, nowUs, east, north);
    const float dEast = it->second.eastNm - east, dNorth = it->second.northNm - north;
    if (std::hypot(dEast, dNorth) > kEaseMaxNm) continue;
    next[a.hex] = {dEast, dNorth, nowUs};
  }
  s.ease = std::move(next);
}

std::string altText(const Aircraft& a) {
  if (!a.hasAlt) return "";
  if (a.onGround) return "GND";
  char buf[12];
  if (s.metric) {
    snprintf(buf, sizeof buf, "%ld", std::lround(a.altFt * 0.3048f / 10) * 10);
  } else if (a.altFt >= 18000) {
    snprintf(buf, sizeof buf, "FL%03d", (a.altFt + 50) / 100);
  } else {
    snprintf(buf, sizeof buf, "%d", (a.altFt + 50) / 100 * 100);
  }
  return buf;
}

// A climb or descent worth noting; level flight shows nothing.
const char* climbSymbol(const Aircraft& a) {
  if (a.onGround || !a.hasAlt) return "";
  return a.vrateFpm > 300 ? " " LV_SYMBOL_UP : (a.vrateFpm < -300 ? " " LV_SYMBOL_DOWN : "");
}

void drawLabel(lv_layer_t* layer, const char* text, const lv_font_t* font, lv_color_t color, int x, int y,
               int w = 120, lv_opa_t opa = LV_OPA_COVER) {
  lv_draw_label_dsc_t d;
  lv_draw_label_dsc_init(&d);
  d.text = text;
  d.text_local = 1;
  d.font = font;
  d.color = color;
  d.opa = opa;
  lv_area_t area = {x, y, x + w, y + lv_font_get_line_height(font)};
  lv_draw_label(layer, &d, &area);
}

void drawRing(lv_layer_t* layer, float x, float y, int radius, int width, lv_color_t color,
              lv_opa_t opa = LV_OPA_COVER) {
  lv_draw_arc_dsc_t d;
  lv_draw_arc_dsc_init(&d);
  d.color = color;
  d.opa = opa;
  d.width = width;
  d.radius = radius;
  d.start_angle = 0;
  d.end_angle = 360;
  d.center = {static_cast<int32_t>(std::lround(x)), static_cast<int32_t>(std::lround(y))};
  lv_draw_arc(layer, &d);
}

// A lone parked aircraft is a small dot; a group is a grey badge with the count.
// The area it covers, relative to the scope centre, so labels keep clear of it.
lv_area_t badgeArea(float x, float y, int count) {
  const int ix = std::lround(x), iy = std::lround(y);
  if (count == 1) return {ix - 3, iy - 3, ix + 3, iy + 3};
  char text[8];
  snprintf(text, sizeof text, "%d", count);
  lv_point_t size;
  lv_text_get_size(&size, text, kRadarFont, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  const int w = std::max<int>(size.x + 8, size.y + 2), h = size.y + 2;
  return {ix - w / 2, iy - h / 2, ix - w / 2 + w - 1, iy - h / 2 + h - 1};
}

void drawBadge(lv_layer_t* layer, const lv_area_t& area, int count) {
  if (count == 1) {
    drawRing(layer, (area.x1 + area.x2) / 2.0f, (area.y1 + area.y2) / 2.0f, 2, 3, lv_color_hex(0x9a9a9a));
    return;
  }
  char text[8];
  snprintf(text, sizeof text, "%d", count);
  const int h = lv_area_get_height(&area);
  lv_draw_rect_dsc_t bg;
  lv_draw_rect_dsc_init(&bg);
  bg.bg_color = lv_color_hex(0x5a5a5a);
  bg.bg_opa = LV_OPA_COVER;
  bg.radius = h / 2;
  lv_draw_rect(layer, &bg, &area);
  lv_draw_label_dsc_t d;
  lv_draw_label_dsc_init(&d);
  d.text = text;
  d.text_local = 1;
  d.font = kRadarFont;
  d.color = lv_color_hex(0xf0f0f0);
  d.align = LV_TEXT_ALIGN_CENTER;
  lv_area_t textArea = area;
  textArea.y1 += 1;
  lv_draw_label(layer, &d, &textArea);
}

// Everything placed on the scope, relative to its centre. It is worked out by
// updateScope, which repaints only the parts that differ from the last layout;
// LVGL renders those in 40-line strips and runs drawScope for each, and each
// strip only draws what touches it.
struct Segment {
  lv_point_precise_t p0, p1;
  lv_color_t color;
};
struct Badge {
  lv_area_t area;
  int count;
};
struct Marker {
  int x, y;  // whole pixels, so sub-pixel drift between polls repaints nothing
  float track;  // radians
  bool arrow, ground, selected, heli;
  lv_color_t color;
  lv_opa_t opa;
};
struct Callout {
  lv_area_t area;
  std::string text;
  lv_color_t color;
  lv_opa_t opa;
};

// How bright a blip at this position is now, from how far the beam has gone past
// it. The selected one stays bright so it can be found.
lv_opa_t glow(float eastNm, float northNm, bool selected) {
  if (!s_sweepOn || selected) return LV_OPA_COVER;
  const float behind = std::fmod(s_sweepAngle - std::atan2(eastNm, northNm) + 2 * kTwoPi, kTwoPi);
  const int step = std::min(static_cast<int>(behind * kGlowSteps / kTwoPi), kGlowSteps - 1);
  return LV_OPA_COVER - step * (LV_OPA_COVER - kGlowFloor) / (kGlowSteps - 1);
}
struct Layout {
  float viewNm = 0;
  std::vector<Segment> trails;
  std::vector<Badge> badges;
  std::vector<Marker> markers;  // farthest first, so near aircraft draw on top
  std::vector<Callout> callouts;
} s_layout;

void computeLayout() {
  Layout& l = s_layout;
  l.viewNm = viewNm();
  l.trails.clear();
  l.badges.clear();
  l.markers.clear();
  l.callouts.clear();
  const float limit = radarLimitNm();
  const int64_t now = esp_timer_get_time();

  for (const Aircraft& a : s.snap->aircraft) {
    if (a.distNm > limit || !drawnSingly(a) || unpainted(a)) continue;  // no trail without its marker
    auto it = s.trails.find(a.hex);
    if (it == s.trails.end()) continue;
    const auto& pts = it->second;
    for (size_t i = 1; i < pts.size(); ++i) {
      float x0, y0, x1, y1;
      toScope(pts[i - 1].eastNm, pts[i - 1].northNm, x0, y0);
      toScope(pts[i].eastNm, pts[i].northNm, x1, y1);
      if (std::hypot(x0, y0) > kVisibleR || std::hypot(x1, y1) > kVisibleR) continue;
      l.trails.push_back({pt(x0, y0), pt(x1, y1), altColor(a)});
    }
  }

  // Parked aircraft pile up at airports, so in Group mode they collapse into
  // count badges and take no labels.
  std::vector<Cluster> clusters;
  if (s.ground == Ground::Group) {
    for (const Aircraft& a : s.snap->aircraft) {
      if (drawnSingly(a) || a.distNm > limit) continue;
      float east, north, x, y;
      position(a, east, north);
      toScope(east, north, x, y);
      auto near = std::find_if(clusters.begin(), clusters.end(),
                               [&](const Cluster& c) { return std::hypot(c.x - x, c.y - y) < kClusterPx; });
      if (near == clusters.end()) {
        clusters.push_back({x, y, 1});
      } else {
        ++near->count;
      }
    }
  }
  std::vector<lv_area_t> taken;
  for (const Cluster& c : clusters) {
    l.badges.push_back({badgeArea(c.x, c.y, c.count), c.count});
    taken.push_back(l.badges.back().area);
  }

  for (auto it = s.snap->aircraft.rbegin(); it != s.snap->aircraft.rend(); ++it) {
    const Aircraft& a = *it;
    if (a.distNm > limit || !drawnSingly(a)) continue;
    float east, north, x, y;
    if (!drawnPosition(a, now, east, north)) continue;
    toScope(east, north, x, y);
    if (std::hypot(x, y) > kVisibleR) continue;  // reckoned out of the window
    const bool selected = a.hex == s.selected;
    l.markers.push_back({static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y)),
                         static_cast<float>(a.track * geo::kDeg), a.hasTrack && !a.onGround, a.onGround, selected,
                         a.rotorcraft && !a.onGround, altColor(a), glow(east, north, selected)});
  }

  // Callouts: the selected aircraft, then nearest first, each in the first of four
  // spots around its marker that is clear of labels already placed, trying the
  // spot it had last time first. Aircraft that find no spot stay unlabelled
  // (still tappable).
  std::vector<const Aircraft*> order;
  if (const Aircraft* sel = findSelected()) order.push_back(sel);
  for (const Aircraft& a : s.snap->aircraft) {
    if (a.hex != s.selected) order.push_back(&a);
  }
  HexMap<int> spotUsed;
  char buf[48];
  for (const Aircraft* a : order) {
    if (a->distNm > limit || !drawnSingly(*a)) continue;
    float east, north, x, y;
    if (!drawnPosition(*a, now, east, north)) continue;
    toScope(east, north, x, y);
    const int px = std::lround(x), py = std::lround(y);
    // Just the callsign; altitude is the marker's colour and is in the list.
    snprintf(buf, sizeof buf, "%s", a->label().c_str());
    lv_point_t size;
    lv_text_get_size(&size, buf, kRadarFont, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    const int w = size.x + 2, h = size.y;
    const lv_point_t spots[] = {{px + 9, py - h / 2}, {px - 9 - w, py - h / 2}, {px - w / 2, py - 10 - h},
                                {px - w / 2, py + 10}};
    auto last = s.labelSpot.find(a->hex);
    const int first = last == s.labelSpot.end() ? 0 : last->second;
    for (int n = -1; n < 4; ++n) {
      const int i = n < 0 ? first : n;
      if (n >= 0 && i == first) continue;
      const lv_point_t& sp = spots[i];
      const lv_area_t area = {sp.x, sp.y, sp.x + w - 1, sp.y + h - 1};
      if (!inWindow(area, 0, 0) ||
          std::any_of(taken.begin(), taken.end(), [&](const lv_area_t& t) { return overlaps(t, area); }))
        continue;
      const bool selected = a->hex == s.selected;
      l.callouts.push_back({area, buf, selected ? kSelect : altColor(*a), glow(east, north, selected)});
      taken.push_back(area);
      spotUsed[a->hex] = i;
      break;
    }
  }
  s.labelSpot = std::move(spotUsed);
}

lv_area_t offset(const lv_area_t& a, int dx, int dy) { return {a.x1 + dx, a.y1 + dy, a.x2 + dx, a.y2 + dy}; }

// Each drawn thing as the area it covers and a hash of how it is drawn, so two
// layouts can be compared without knowing which aircraft is which.
struct Piece {
  uint64_t key;
  lv_area_t area;
};

uint64_t mix(uint64_t h, int32_t v) { return (h ^ static_cast<uint32_t>(v)) * 0x100000001b3ULL; }
uint64_t mix(uint64_t h, const lv_area_t& a) { return mix(mix(mix(mix(h, a.x1), a.y1), a.x2), a.y2); }
uint64_t mix(uint64_t h, lv_color_t c) { return mix(h, c.red << 16 | c.green << 8 | c.blue); }

std::vector<Piece> pieces(const Layout& l) {
  std::vector<Piece> out;
  out.reserve(l.trails.size() + l.badges.size() + l.markers.size() + l.callouts.size());
  for (const Segment& t : l.trails) {
    // Anti-aliasing reaches a pixel past the end points.
    const lv_area_t a = {static_cast<int32_t>(std::min(t.p0.x, t.p1.x)) - 1,
                         static_cast<int32_t>(std::min(t.p0.y, t.p1.y)) - 1,
                         static_cast<int32_t>(std::max(t.p0.x, t.p1.x)) + 1,
                         static_cast<int32_t>(std::max(t.p0.y, t.p1.y)) + 1};
    out.push_back({mix(mix(1, a), t.color), a});
  }
  for (const Badge& b : l.badges) out.push_back({mix(mix(2, b.area), b.count), b.area});
  for (const Marker& m : l.markers) {
    const int reach = m.selected ? 15 : 10;  // the selection ring is the widest part
    const lv_area_t a = {m.x - reach, m.y - reach, m.x + reach, m.y + reach};
    uint64_t h = mix(mix(mix(mix(3, a), static_cast<int32_t>(m.track * 1000)), m.color), m.opa);
    out.push_back({mix(h, m.heli << 3 | m.arrow << 2 | m.ground << 1 | m.selected), a});
  }
  for (const Callout& c : l.callouts) {
    uint64_t h = mix(mix(mix(4, c.area), c.color), c.opa);
    for (char ch : c.text) h = mix(h, ch);
    out.push_back({h, c.area});
  }
  return out;
}

// LVGL keeps 32 invalid areas and falls back to the whole screen past that, so
// the patches are merged down to a few first. Absolute coordinates.
void invalidatePatches(std::vector<lv_area_t> patches) {
  // Each part costs a fixed amount however small, so fewer, bigger patches win.
  constexpr size_t kMaxPatches = 6;
  auto size = [](const lv_area_t& a) { return (a.x2 - a.x1 + 1) * (a.y2 - a.y1 + 1); };
  std::vector<lv_area_t> merged;
  for (const lv_area_t& p : patches) {
    size_t best = 0;
    int32_t bestCost = INT32_MAX;
    lv_area_t bestJoin{};
    for (size_t i = 0; i < merged.size(); ++i) {
      const lv_area_t& m = merged[i];
      const lv_area_t join = {std::min(m.x1, p.x1), std::min(m.y1, p.y1), std::max(m.x2, p.x2), std::max(m.y2, p.y2)};
      const int32_t cost = size(join) - size(m) - size(p);  // pixels the join adds beyond the two
      if (cost < bestCost) {
        bestCost = cost;
        best = i;
        bestJoin = join;
      }
    }
    if (merged.empty() || (bestCost > 0 && merged.size() < kMaxPatches)) {
      merged.push_back(p);
    } else {
      merged[best] = bestJoin;
    }
  }
  for (const lv_area_t& m : merged) lv_obj_invalidate_area(s_scope, &m);
}

// Lays the scope out afresh and repaints only what differs from the last layout.
// A range change moves everything, rings and labels included, so that repaints
// the lot.
std::vector<Piece> s_pieces;  // of s_layout, sorted by key

void updateScope() {
  std::vector<Piece> was = std::move(s_pieces);
  computeLayout();
  std::vector<Piece>& now = s_pieces;
  now = pieces(s_layout);
  std::sort(now.begin(), now.end(), [](const Piece& a, const Piece& b) { return a.key < b.key; });
  if (renderBackground()) {
    lv_obj_invalidate(s_scope);
    return;
  }
  lv_area_t box;
  lv_obj_get_coords(s_scope, &box);
  const int cx = box.x1 + kScope / 2, cy = box.y1 + kScope / 2;
  std::vector<lv_area_t> patches;
  size_t i = 0, j = 0;
  while (i < was.size() || j < now.size()) {
    if (j == now.size() || (i < was.size() && was[i].key < now[j].key)) {
      patches.push_back(offset(was[i++].area, cx, cy));
    } else if (i == was.size() || now[j].key < was[i].key) {
      patches.push_back(offset(now[j++].area, cx, cy));
    } else {
      ++i;
      ++j;
    }
  }
  if (!patches.empty()) invalidatePatches(std::move(patches));
}

// The rings, cross, labels and home mark change only with the range, and each
// LVGL arc or label costs the same few hundred microseconds however little of
// it a strip shows, so they are rendered once into an image that the strips
// copy from. In PSRAM: LVGL's own pool is far too small for it.
lv_draw_buf_t s_bgBuf;
lv_obj_t* s_bgCanvas;
uint16_t* s_bgPixels;  // the same buffer as s_bgBuf, as pixels, for the coastline

// What the image was built for. The rings only care about the range, but the
// coastline is cut for a range, a location and the units on its labels, so the
// whole lot has to match before it can be reused.
struct BgKey {
  float nm;
  bool metric, coast;
  double lat, lon;
  bool operator==(const BgKey& o) const {
    return nm == o.nm && metric == o.metric && coast == o.coast && lat == o.lat && lon == o.lon;
  }
};
BgKey s_bgKey{-1, false, false, 0, 0};

// Every coast segment of one range, as pixels, in table order.
template <typename OnSegment>
void walkCoast(int scale, OnSegment&& onSegment) {
  const int cx = kScope / 2, cy = kScope / 2;  // the table is pixels from here
  for (int i = coast::scaleStart[scale]; i < coast::scaleStart[scale + 1]; ++i) {
    int x = cx + coast::lineX[i], y = cy + coast::lineY[i];
    for (int d = coast::lineDelta[i]; d < coast::lineDelta[i + 1]; d += 2) {
      const int nx = x + coast::delta[d], ny = y + coast::delta[d + 1];
      onSegment(i, x, y, nx, ny);
      x = nx;
      y = ny;
    }
  }
}

// One Bresenham walk in canvas pixels, dropping anything off the canvas. The
// coast and its hachures both come through here, so a hachure always starts on a
// pixel the line itself owns.
template <typename OnPixel>
void walkPixels(int x0, int y0, int x1, int y1, OnPixel&& onPixel) {
  int dx = std::abs(x1 - x0), dy = std::abs(y1 - y0);
  const int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
  int err = dx - dy;
  while (true) {
    if (x0 >= 0 && x0 < kScope && y0 >= 0 && y0 < kScope) onPixel(x0, y0);
    if (x0 == x1 && y0 == y1) break;
    const int e2 = 2 * err;
    if (e2 > -dy) { err -= dy; x0 += sx; }
    if (e2 < dx) { err += dx; y0 += sy; }
  }
}

// One pixel line straight into the image, in canvas pixels.
void plotLine(int x0, int y0, int x1, int y1, uint16_t colour) {
  walkPixels(x0, y0, x1, y1, [colour](int x, int y) { s_bgPixels[y * kScope + x] = colour; });
}

// Room test scratch for drawCoast, one entry per coast segment of the range being
// drawn. kMaxSegments is a little over the worst range's segment count, and the
// room cap is how far inland the furthest line ever needs to reach.
constexpr int kMaxSegments = 1024;  // the harbour put 10 nm at 775 segments
// Free land needed by the furthest parallel, in pixels from the shore, and the
// few pixels nearest the shore that the walk ignores because the simplified
// coastline wanders within them.
int shadeRoom() { return coast::lineSpacing * (coast::lineCount - 1) + 1; }
// One harbour ring's points, gathered for the water fill.
constexpr int kMaxRing = 4096;
int16_t s_ringX[kMaxRing];
int16_t s_ringY[kMaxRing];
uint8_t s_room[kMaxSegments];
uint8_t s_roomSmooth[kMaxSegments];

// The coastline for one range, already simplified to this scale and clipped to
// the window by tools/coastgen.py: a start point per line, then int8 steps.
//
// The land shading is old-map contour hatching, derived here rather than baked:
// kLineCount lines run parallel to the shore, set back kLineSpacing pixels
// further than each other, and each is a shade darker than the one outside it,
// so tone falls away inland instead of stopping on an edge. Which of their two
// sides the land is on comes from kLineLand, the left of the stored order.
//
// Three lines need room. On open water they all fit, but a river mouth is four
// pixels across and a harbour six, so a line set six back from one bank is
// already on the other and the band doubles into a smear. Each level is therefore
// only drawn where the land is actually free that far inland: a segment measures
// the first chart ink along its own landward normal, and a level whose offset
// would reach past it is skipped. The measure is taken once per segment and then
// minimum-filtered over its neighbours, so levels drop out in stretches of feature
// rather than stippling from one segment to the next, and the innermost line is
// never dropped — every creek keeps its own edge.
//
// Ordering follows from that. The shore goes down first, because the room test
// has to measure against it, and then the levels run inward out, each one leaving
// any pixel that already carries ink, so a near line beats a far one and nothing
// ever eats the coast. The shore is repainted at the end to close the gaps where a
// skipped pixel grazed it.
void drawCoast(int scale) {
  const uint16_t colour = lv_color_to_u16(kCoast);
  static_assert(sizeof kCoastHash / sizeof kCoastHash[0] == 3, "one shade per parallel");
  const int shades_n = std::min(coast::lineCount, 3);
  uint16_t shades[3];  // inland ramp, one shade per parallel, lightest first
  for (int i = 0; i < shades_n; ++i) shades[i] = lv_color_to_u16(kCoastHash[i]);
  const auto inked = [&](uint16_t c) {
    if (c == colour) return true;
    for (int i = 0; i < shades_n; ++i) {
      if (c == shades[i]) return true;
    }
    return false;
  };
  // Water, filled from the harbour rings of this range — the lines that carry no
  // land side. The room test only sees water that happens to lie along a
  // segment's normal, so at coarse scales a parallel would run up a river between
  // its banks; the rings give the shape itself, and the fill clips the parallels
  // exactly where the map says there is water.
  static uint8_t* s_water = nullptr;
  if (s_water == nullptr) {
    s_water = static_cast<uint8_t*>(heap_caps_malloc(kScope * kScope, MALLOC_CAP_SPIRAM));
  }
  if (s_water != nullptr) {
    memset(s_water, 0, kScope * kScope);
    for (int i = coast::scaleStart[scale]; i < coast::scaleStart[scale + 1]; ++i) {
      if (coast::lineLand[i] != 0) continue;  // coast lines carry a side; harbour rings do not
      int n = 0;
      int x = kScope / 2 + coast::lineX[i], y = kScope / 2 + coast::lineY[i];
      s_ringX[n] = static_cast<int16_t>(x);
      s_ringY[n++] = static_cast<int16_t>(y);
      for (int d = coast::lineDelta[i]; d < coast::lineDelta[i + 1] && n < kMaxRing; d += 2) {
        x += coast::delta[d];
        y += coast::delta[d + 1];
        s_ringX[n] = static_cast<int16_t>(x);
        s_ringY[n++] = static_cast<int16_t>(y);
      }
      if (n < 3) continue;
      int lo = s_ringY[0], hi = s_ringY[0];
      for (int k = 1; k < n; ++k) {
        lo = std::min(lo, static_cast<int>(s_ringY[k]));
        hi = std::max(hi, static_cast<int>(s_ringY[k]));
      }
      lo = std::max(lo, 0);
      hi = std::min(hi, kScope - 1);
      for (int row = lo; row <= hi; ++row) {
        int xs[128];
        int count = 0;
        for (int k = 0; k < n && count < 128; ++k) {
          const int k2 = (k + 1) % n;  // rings come closed, but a clipped one may not
          const int y0 = s_ringY[k], y1 = s_ringY[k2];
          if ((y0 <= row) == (y1 <= row)) continue;
          const int x0 = s_ringX[k], x1 = s_ringX[k2];
          xs[count++] = x0 + (row - y0) * (x1 - x0) / (y1 - y0);
        }
        std::sort(xs, xs + count);
        for (int k = 0; k + 1 < count; k += 2) {
          const int from = std::max(xs[k], 0), to = std::min(xs[k + 1], kScope - 1);
          for (int col = from; col <= to; ++col) s_water[row * kScope + col] = 1;
        }
      }
    }
  }
  // Water and existing ink are both occupied. The water test is what keeps a
  // parallel out of a river at the coarse scales; the ink test only has to stop
  // the line drawing over the shore or an earlier band.
  const auto clearOfInk = [&](int x, int y) {
    if (s_water != nullptr && s_water[y * kScope + x] != 0) return false;
    return !inked(s_bgPixels[y * kScope + x]);
  };
  const auto plotOver = [&](int x0, int y0, int x1, int y1, uint16_t c) {
    walkPixels(x0, y0, x1, y1, [&](int x, int y) {
      if (!clearOfInk(x, y)) return;
      s_bgPixels[y * kScope + x] = c;
    });
  };
  // Landward normal of a segment, one pixel long, rounded once for the whole
  // segment: the lines only have to follow the shore, and a per-pixel normal makes
  // a diagonal crawl.
  const auto landward = [&](int i, int x, int y, int nx, int ny, float& ux, float& uy) {
    const int dx = nx - x, dy = ny - y;
    const float len = std::sqrt(static_cast<float>(dx * dx + dy * dy));
    if (len <= 0.0f) return false;
    // y runs down the scope, so the left of the walk — where the land is — is
    // (dy, -dx).
    const float side = static_cast<float>(coast::lineLand[i]);
    if (side == 0.0f) return false;  // 0: no shading on this line
    ux = side * dy / len;
    uy = -side * dx / len;
    return true;
  };

  walkCoast(scale, [&](int, int x, int y, int nx, int ny) { plotLine(x, y, nx, ny, colour); });

  // Free land inland of each segment, in pixels past the first line. Stopping at an
  // edge of the canvas counts as free: clipping, not the water, ends it there.
  int segs = 0;
  walkCoast(scale, [&](int i, int x, int y, int nx, int ny) {
    if (segs >= kMaxSegments) return;
    float ux = 0.0f, uy = 0.0f;
    uint8_t room = static_cast<uint8_t>(shadeRoom());
    if (landward(i, x, y, nx, ny, ux, uy)) {
      const float mx = 0.5f * static_cast<float>(x + nx);
      const float my = 0.5f * static_cast<float>(y + ny);
      for (int d = coast::lineSpacing + 1; d <= shadeRoom() + coast::lineSpacing; ++d) {
        const int px = static_cast<int>(lroundf(mx + ux * d));
        const int py = static_cast<int>(lroundf(my + uy * d));
        if (px < 0 || px >= kScope || py < 0 || py >= kScope) break;
        if (inked(s_bgPixels[py * kScope + px])) {
          room = static_cast<uint8_t>(d - coast::lineSpacing);
          break;
        }
      }
    }
    s_room[segs++] = room;
  });
  for (int k = 0; k < segs; ++k) {
    uint8_t room = s_room[k];
    if (k > 0) room = std::min(room, s_room[k - 1]);
    if (k + 1 < segs) room = std::min(room, s_room[k + 1]);
    s_roomSmooth[k] = room;
  }

  for (int l = 0; l < coast::lineCount; ++l) {
    const int off = coast::lineSpacing * (l + 1);
    const int need = off - coast::lineSpacing;  // free steps needed past the first line
    int seg = 0;
    walkCoast(scale, [&](int i, int x, int y, int nx, int ny) {
      const uint8_t room = segs > 0 ? s_roomSmooth[std::min(seg, segs - 1)] : shadeRoom();
      ++seg;
      if (room < need) return;
      float ux = 0.0f, uy = 0.0f;
      if (!landward(i, x, y, nx, ny, ux, uy)) return;
      const int ox = static_cast<int>(lroundf(off * ux));
      const int oy = static_cast<int>(lroundf(off * uy));
      plotOver(x + ox, y + oy, nx + ox, ny + oy, shades[l]);
    });
  }
  // The shore over the top again, so the gaps left by skipping inked pixels close.
  walkCoast(scale, [&](int, int x, int y, int nx, int ny) { plotLine(x, y, nx, ny, colour); });
}

// The points are pixels from the location the table was cut for, and are scaled
// for one range. A scope somewhere else, or at a range between presets — the
// settings are snapped at boot, but /config can set anything — would get the
// coast in the wrong place or at the wrong size. Draw nothing rather than that.
bool coastApplies() {
  float dist, bearing;
  geo::rangeBearing(s.homeLat, s.homeLon, coast::homeLat, coast::homeLon, dist, bearing);
  return dist < 0.1f && std::abs(coast::kRangeNm[rangeIndex(viewNm())] - viewNm()) < 0.5f;
}

// The landmarks, between the coast and the instrument: they are geography, so
// they belong under the rings. Baked into the background image rather than
// drawn per strip, because nothing about them moves between range changes.
void drawGlyphs(lv_layer_t* layer, int cx, int cy) {
  // The draw task keeps the descriptor until the layer is flushed, so it cannot
  // be a local: one per glyph, rewritten each rebuild.
  static lv_image_dsc_t s_dsc[glyphs::kMax];
  const int n = glyphs::count();
  for (int i = 0; i < n; ++i) {
    const glyphs::Glyph* g = glyphs::at(i);
    if (g == nullptr || g->alpha == nullptr) continue;
    float distNm = 0, bearing = 0;
    geo::rangeBearing(s.homeLat, s.homeLon, g->lat, g->lon, distNm, bearing);
    if (distNm > radarLimitNm()) continue;
    float x = 0, y = 0;
    toScope(distNm * std::sin(bearing * geo::kDeg), distNm * std::cos(bearing * geo::kDeg), x, y);
    const int left = cx + static_cast<int>(std::lround(x)) - g->w / 2;
    const int top = cy + static_cast<int>(std::lround(y)) - g->h / 2;
    const lv_area_t pos = {left, top, left + g->w - 1, top + g->h - 1};
    if (!inWindow(pos, cx, cy)) continue;  // the case hides the square's corners

    // A8 is a mask: the draw code blends it in the one colour it is given.
    lv_image_dsc_t& src = s_dsc[i];
    src = {};
    src.header.magic = LV_IMAGE_HEADER_MAGIC;
    src.header.cf = LV_COLOR_FORMAT_A8;
    src.header.w = static_cast<uint32_t>(g->w);
    src.header.h = static_cast<uint32_t>(g->h);
    src.header.stride = static_cast<uint32_t>(g->w);
    src.data = g->alpha;
    src.data_size = static_cast<uint32_t>(g->w * g->h);

    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = &src;
    const uint16_t c = g->rgb565;
    d.recolor = lv_color_make(static_cast<uint8_t>(((c >> 11) & 0x1F) * 255 / 31),
                              static_cast<uint8_t>(((c >> 5) & 0x3F) * 255 / 63),
                              static_cast<uint8_t>((c & 0x1F) * 255 / 31));
    d.recolor_opa = LV_OPA_COVER;
    lv_draw_image(layer, &d, &pos);
  }
}

bool renderBackground() {
  const BgKey key{viewNm(), s.metric, s.coast, s.homeLat, s.homeLon};
  if (key == s_bgKey) return false;
  s_bgKey = key;
  lv_canvas_fill_bg(s_bgCanvas, kBg, LV_OPA_COVER);
  // Before the rings: geography belongs under the scope marks.
  if (s.coast && coastApplies()) drawCoast(rangeIndex(viewNm()));
  lv_layer_t layer;
  lv_canvas_init_layer(s_bgCanvas, &layer);
  const int cx = kScope / 2, cy = kScope / 2;
  drawGlyphs(&layer, cx, cy);

  lv_draw_arc_dsc_t ring;
  lv_draw_arc_dsc_init(&ring);
  ring.color = kRing;
  ring.width = 1;
  ring.start_angle = 0;
  ring.end_angle = 360;
  ring.center = {cx, cy};
  char buf[48];
  for (int i = 1; i <= 3; ++i) {
    ring.radius = kScopeR * i / 3;
    lv_draw_arc(&layer, &ring);
    rangeText(buf, sizeof buf, viewNm() * i / 3, "");
    drawLabel(&layer, buf, kRadarFont, kRingText, cx + 3, cy - ring.radius + 1, 40);
  }
  lv_draw_line_dsc_t cross;
  lv_draw_line_dsc_init(&cross);
  cross.color = kRing;
  cross.width = 1;
  cross.p1 = {static_cast<lv_value_precise_t>(cx - kScopeR), static_cast<lv_value_precise_t>(cy)};
  cross.p2 = {static_cast<lv_value_precise_t>(cx + kScopeR), static_cast<lv_value_precise_t>(cy)};
  lv_draw_line(&layer, &cross);
  cross.p1 = {static_cast<lv_value_precise_t>(cx), static_cast<lv_value_precise_t>(cy - kScopeR)};
  cross.p2 = {static_cast<lv_value_precise_t>(cx), static_cast<lv_value_precise_t>(cy + kScopeR)};
  lv_draw_line(&layer, &cross);
  // Inside the outer ring, opposite its distance label, so the window's edge can't cut it.
  drawLabel(&layer, "N", &lv_font_montserrat_12, kRingText, cx - 14, cy - kScopeR + 1, 20);
  drawRing(&layer, cx, cy, 3, 2, kText);  // home
  lv_canvas_finish_layer(s_bgCanvas, &layer);
  return true;
}

// The busy arc sits above the message, far enough that a one-line message
// under it does not touch: the message is moved down while the arc shows.
constexpr int kBusyR = 15;
constexpr int kBusyFromCentre = 52;

void busyArea(lv_area_t& area) {
  lv_area_t box;
  lv_obj_get_coords(s_scope, &box);
  const int cx = box.x1 + kScope / 2, cy = box.y1 + kScope / 2 - kBusyFromCentre;
  area = {cx - kBusyR - 3, cy - kBusyR - 3, cx + kBusyR + 3, cy + kBusyR + 3};
}

void drawBusy(lv_layer_t* layer, int cx, int cy) {
  lv_draw_arc_dsc_t d;
  lv_draw_arc_dsc_init(&d);
  d.color = kCoast;
  d.width = 3;
  d.opa = LV_OPA_80;
  d.center = {static_cast<lv_coord_t>(cx), static_cast<lv_coord_t>(cy - kBusyFromCentre)};
  d.radius = kBusyR;
  // A quarter turn, so its speed reads as a rotation rather than a pulse.
  const float start = s.spin;
  d.start_angle = static_cast<lv_value_precise_t>(start);
  d.end_angle = static_cast<lv_value_precise_t>(start + 90);
  lv_draw_arc(layer, &d);
}

// 80 ms is one frame's worth of a turn every second and a half: fast enough to
// read as motion, cheap enough not to matter next to the sweep.
void busyTick(lv_timer_t*) {
  if (!s.busy) return;
  s.spin = std::fmod(s.spin + 20.0f, 360.0f);
  lv_area_t area;
  busyArea(area);
  lv_obj_invalidate_area(s_scope, &area);
}

void drawScope(lv_event_t* e) {
  lv_layer_t* layer = lv_event_get_layer(e);
  lv_area_t box;
  lv_obj_get_coords(s_scope, &box);
  const int cx = box.x1 + kScope / 2, cy = box.y1 + kScope / 2;

  lv_draw_image_dsc_t bg;
  lv_draw_image_dsc_init(&bg);
  bg.src = &s_bgBuf;
  lv_draw_image(layer, &bg, &box);

  if (s.busy) drawBusy(layer, cx, cy);

  // The strip being rendered; anything outside it would only be queued and clipped away.
  const lv_area_t strip = offset(layer->_clip_area, -cx, -cy);
  auto inStrip = [&](const lv_area_t& a) { return overlaps(a, strip); };

  if (s_sweepOn) {
    lv_draw_line_dsc_t beam;
    lv_draw_line_dsc_init(&beam);
    beam.color = kSweep;
    beam.width = 2;
    beam.p1 = {static_cast<lv_value_precise_t>(cx), static_cast<lv_value_precise_t>(cy)};
    for (size_t i = 0; i < sizeof kSweepOpa; ++i) {
      const float ang = s_sweepAngle - i * kSweepGap;
      const float x = kScopeR * std::sin(ang), y = -kScopeR * std::cos(ang);
      const lv_area_t bounds = {static_cast<int32_t>(std::min(0.0f, x)) - 2, static_cast<int32_t>(std::min(0.0f, y)) - 2,
                                static_cast<int32_t>(std::max(0.0f, x)) + 2, static_cast<int32_t>(std::max(0.0f, y)) + 2};
      if (!inStrip(bounds)) continue;
      beam.opa = kSweepOpa[i];
      beam.p2 = pt(cx + x, cy + y);
      lv_draw_line(layer, &beam);
    }
  }

  lv_draw_line_dsc_t trail;
  lv_draw_line_dsc_init(&trail);
  trail.width = 1;
  trail.opa = LV_OPA_50;
  for (const Segment& seg : s_layout.trails) {
    const lv_area_t bounds = {static_cast<int32_t>(std::min(seg.p0.x, seg.p1.x)),
                              static_cast<int32_t>(std::min(seg.p0.y, seg.p1.y)),
                              static_cast<int32_t>(std::max(seg.p0.x, seg.p1.x)),
                              static_cast<int32_t>(std::max(seg.p0.y, seg.p1.y))};
    if (!inStrip(bounds)) continue;
    trail.color = seg.color;
    trail.p1 = {seg.p0.x + cx, seg.p0.y + cy};
    trail.p2 = {seg.p1.x + cx, seg.p1.y + cy};
    lv_draw_line(layer, &trail);
  }

  for (const Badge& b : s_layout.badges) {
    if (inStrip(b.area)) drawBadge(layer, offset(b.area, cx, cy), b.count);
  }

  lv_draw_triangle_dsc_t tri;
  lv_draw_triangle_dsc_init(&tri);
  tri.bg_opa = LV_OPA_COVER;
  for (const Marker& m : s_layout.markers) {
    constexpr int kReach = 15;  // the selection ring is the widest part
    const lv_area_t bounds = {m.x - kReach, m.y - kReach, m.x + kReach, m.y + kReach};
    if (!inStrip(bounds)) continue;
    const float px = cx + m.x, py = cy + m.y;
    // Icon coordinates: x to the right of the nose, y forward along the track.
    const float heading = m.arrow ? m.track : 0;
    const float c = std::cos(heading), sn = std::sin(heading);
    auto at = [&](float x, float y) { return pt(px + x * c + y * sn, py + x * sn - y * c); };
    if (m.heli) {
      drawRing(layer, px, py, 2, 3, m.color, m.opa);
      lv_draw_line_dsc_t l;
      lv_draw_line_dsc_init(&l);
      l.color = m.color;
      l.opa = m.opa;
      l.width = 2;
      l.p1 = at(0, 0);
      l.p2 = at(0, -8);  // tail boom
      lv_draw_line(layer, &l);
      l.width = 1;
      l.p1 = at(-5, 5);  // rotor
      l.p2 = at(5, -5);
      lv_draw_line(layer, &l);
      l.p1 = at(5, 5);
      l.p2 = at(-5, -5);
      lv_draw_line(layer, &l);
    } else if (m.arrow) {
      tri.bg_color = m.color;
      tri.bg_opa = m.opa;
      constexpr float kPlane[][3][2] = {
          {{0, 9}, {-1.5f, -6}, {1.5f, -6}},   // fuselage
          {{0, 3}, {-8, -2}, {8, -2}},         // wings
          {{0, -3}, {-3.5f, -7}, {3.5f, -7}},  // tail
      };
      for (const auto& t : kPlane) {
        for (int k = 0; k < 3; ++k) tri.p[k] = at(t[k][0], t[k][1]);
        lv_draw_triangle(layer, &tri);
      }
    } else {
      drawRing(layer, px, py, m.ground ? 2 : 4, m.ground ? 3 : 4, m.color, m.opa);
    }
    if (m.selected) drawRing(layer, px, py, 13, 2, kSelect);
  }

  for (const Callout& c : s_layout.callouts) {
    if (!inStrip(c.area)) continue;
    drawLabel(layer, c.text.c_str(), kRadarFont, c.color, c.area.x1 + cx, c.area.y1 + cy,
              lv_area_get_width(&c.area), c.opa);
  }
}

// Marks the wedge between two angles as changed, in a few pieces along the
// radius: one box around a diagonal line would cover a whole quarter of the scope.
void invalidateWedge(float from, float to) {
  constexpr int kPieces = 5;
  constexpr float kStep = 5 * 3.14159265f / 180;
  lv_area_t box;
  lv_obj_get_coords(s_scope, &box);
  const int cx = box.x1 + kScope / 2, cy = box.y1 + kScope / 2;
  for (int k = 0; k < kPieces; ++k) {
    float x1 = 1e9f, y1 = 1e9f, x2 = -1e9f, y2 = -1e9f;
    for (int r : {kScopeR * k / kPieces, kScopeR * (k + 1) / kPieces}) {
      for (float ang = from;; ang = std::min(ang + kStep, to)) {
        const float x = r * std::sin(ang), y = -r * std::cos(ang);
        x1 = std::min(x1, x), y1 = std::min(y1, y), x2 = std::max(x2, x), y2 = std::max(y2, y);
        if (ang >= to) break;
      }
    }
    const lv_area_t a = {cx + static_cast<int32_t>(std::floor(x1)) - 2, cy + static_cast<int32_t>(std::floor(y1)) - 2,
                         cx + static_cast<int32_t>(std::ceil(x2)) + 2, cy + static_cast<int32_t>(std::ceil(y2)) + 2};
    lv_obj_invalidate_area(s_scope, &a);
  }
}

void sweepTick(lv_timer_t*) {
  if (!s_sweepOn) return;
  const float was = s_sweepAngle;
  s_sweepAngle = kTwoPi * (esp_timer_get_time() % kSweepPeriodUs) / kSweepPeriodUs;
  float moved = s_sweepAngle - was;
  if (moved < 0) moved += kTwoPi;
  // After a long stall the wedge is most of the circle; just repaint it all.
  const bool stalled = moved > kTwoPi / 8;
  if (stalled) {
    lv_obj_invalidate(s_scope);
  } else {
    invalidateWedge(was - kSweepTrail, was + moved);
  }

  const int64_t now = esp_timer_get_time();
  for (const Aircraft& a : s.snap->aircraft) {
    Point p;
    shownPosition(a, now, p.eastNm, p.northNm);
    float behind = std::fmod(s_sweepAngle - std::atan2(p.eastNm, p.northNm) + 2 * kTwoPi, kTwoPi);
    if (!stalled && behind >= moved) continue;
    s.painted[a.hex] = p;
  }
  updateScope();  // the blips fade as the beam goes round, even between paints
}

void applySweep(bool on) {
  if (on == s_sweepOn) return;
  if (s_sweepOn) invalidateWedge(s_sweepAngle - kSweepTrail, s_sweepAngle);
  s_sweepOn = on;
  // Switching it on shouldn't blank the scope until the beam comes round.
  s.painted.clear();
  const int64_t now = esp_timer_get_time();
  for (const Aircraft& a : s.snap->aircraft) {
    Point& p = s.painted[a.hex];
    shownPosition(a, now, p.eastNm, p.northNm);
  }
  lv_obj_set_state(s_sweepBtn, LV_STATE_CHECKED, on);
}

void applyCoast(bool on) {
  if (on == s.coast) return;
  s.coast = on;
  lv_obj_set_state(s_coastBtn, LV_STATE_CHECKED, on);
}

void onCoastClicked(lv_event_t*) {
  const bool on = !s.coast;
  setCoast(on);
  if (s_coastChosen) s_coastChosen(on);
}

void applyBrightness(int percent) {
  if (percent < 5) percent = 5;
  if (percent > 100) percent = 100;
  if (percent == s_brightness) return;
  s_brightness = percent;
  if (s_brightLabel != nullptr) lv_label_set_text_fmt(s_brightLabel, "%d%%", percent);
  if (s_brightChosen) s_brightChosen(percent);
}

void onBrightMinus(lv_event_t*) { applyBrightness(s_brightness - 5); }
void onBrightPlus(lv_event_t*) { applyBrightness(s_brightness + 5); }

void onSweepClicked(lv_event_t*) {
  const bool on = !s_sweepOn;
  setSweep(on);
  if (s_sweepChosen) s_sweepChosen(on);
}

const Aircraft* findSelected() {
  for (const Aircraft& a : s.snap->aircraft) {
    if (a.hex == s.selected) return &a;
  }
  return nullptr;
}

void setHidden(lv_obj_t* o, bool hidden) {
  if (hidden) {
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
  }
}

// The top of the panel shows settings, else the selected aircraft, else the list.
void showView() {
  const bool detail = !s.configOpen && !s.selected.empty();
  setHidden(s_config, !s.configOpen);
  // The controls box (clock + Blinds&lights + range row) sits at the top of the
  // panel; hide it while config is open so it does not cover the config screen.
  setHidden(s_controlsBox, s.configOpen);
  setHidden(s_detail, !detail);
  setHidden(s_list, s.configOpen || detail);
  // The header belongs to the list, so it goes with it.
  if (s_header != nullptr) setHidden(s_header, s.configOpen || detail);
  lv_obj_set_state(s_configBtn, LV_STATE_CHECKED, s.configOpen);
}

void refreshDetail() {
  const Aircraft* a = findSelected();
  if (!a) s.selected.clear();
  showView();
  if (!a) return;
  lv_label_set_text(s_detailTitle, a->label().c_str());
  lv_obj_set_style_text_color(s_detailTitle, altColor(*a), 0);

  std::string body;
  char line[64];
  if (!a->reg.empty() || !a->type.empty()) {
    snprintf(line, sizeof line, "%s  %s\n", a->reg.c_str(), a->type.c_str());
    body += line;
  }
  if (a->onGround) {
    body += "On ground\n";
  } else if (a->hasAlt) {
    if (s.metric) {
      snprintf(line, sizeof line, "%ld m%s\n", std::lround(a->altFt * 0.3048f), climbSymbol(*a));
    } else {
      snprintf(line, sizeof line, "%d ft%s\n", a->altFt, climbSymbol(*a));
    }
    body += line;
    if (std::abs(a->vrateFpm) > 300) {
      if (s.metric) {
        snprintf(line, sizeof line, "%+.1f m/s\n", a->vrateFpm * 0.00508f);
      } else {
        snprintf(line, sizeof line, "%+d fpm\n", a->vrateFpm);
      }
      body += line;
    }
  }
  if (a->gsKt >= 0) {
    snprintf(line, sizeof line, s.metric ? "%.0f km/h" : "%.0f kt", s.metric ? a->gsKt * 1.852f : a->gsKt);
    body += line;
    if (a->hasTrack) {
      snprintf(line, sizeof line, "  trk %03.0f", a->track);
      body += line;
    }
    body += "\n";
  }
  snprintf(line, sizeof line, "%.1f%s  brg %03.0f\n", distOut(a->distNm), distUnit(), a->bearing);
  body += line;
  if (!a->squawk.empty()) body += "Squawk " + a->squawk + "\n";
  if (a->emergency) body += "EMERGENCY\n";
  body += "Hex " + a->hex;
  lv_label_set_text(s_detailBody, body.c_str());
}

void onRowClicked(lv_event_t* e) {
  const size_t i = reinterpret_cast<uintptr_t>(lv_event_get_user_data(e));
  if (i >= s.rowHex.size()) return;
  s.selected = s.rowHex[i];
  refreshDetail();
  updateScope();
}

void onDetailClicked(lv_event_t*) {
  s.selected.clear();
  refreshDetail();
  updateScope();
}

// Numbers for the table. to_chars writes into an array it cannot overrun and
// says where it stopped, so there is no buffer size to get wrong and no
// truncation to miss; a value that is not finite comes back empty, which the
// row draws as a gap rather than as a number it made up.
std::string number(long v) {
  std::array<char, 24> buf{};  // a 64-bit long is 20 digits at most
  const auto [end, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), v);
  return ec == std::errc() ? std::string(buf.data(), end) : std::string();
}

std::string padded(long v, int width) {
  std::string text = number(v);
  if (text.size() < static_cast<std::size_t>(width)) text.insert(0, static_cast<std::size_t>(width) - text.size(), '0');
  return text;
}

std::string fixed(float v, int decimals) {
  if (!std::isfinite(v)) return {};
  std::array<char, 24> buf{};
  const auto [end, ec] =
      std::to_chars(buf.data(), buf.data() + buf.size(), v, std::chars_format::fixed, decimals);
  return ec == std::errc() ? std::string(buf.data(), end) : std::string();
}

// Ground speed reads in the units the panel is set to, or blank when the
// aircraft is not reporting one.
std::string speedText(float gsKt) {
  if (!std::isfinite(gsKt) || gsKt < 0) return {};  // lround on a NaN is undefined
  return number(std::lround(s.metric ? gsKt * 1.852f : gsKt));
}

// Track on the compass, 000-359, wrapping rather than printing a negative.
std::string trackText(float track) {
  if (!std::isfinite(track)) return {};
  float t = std::fmod(track, 360.0f);
  if (t < 0) t += 360.0f;
  return padded(std::lround(t) % 360, 3);
}

std::string distanceText(float nm) {
  const float d = distOut(nm);
  return fixed(d, d < 10 ? 1 : 0);
}

void rebuildList() {
  s.rowHex.clear();
  // What the radar shows: airborne first (nearest first, as the snapshot is
  // sorted), then parked.
  const float limit = radarLimitNm();
  std::vector<const Aircraft*> rows;
  for (const Aircraft& a : s.snap->aircraft) {
    if (!a.onGround && a.distNm <= limit) rows.push_back(&a);
  }
  if (s.ground != Ground::Hide) {
    for (const Aircraft& a : s.snap->aircraft) {
      if (a.onGround && a.distNm <= limit) rows.push_back(&a);
    }
  }
  for (int i = 0; i < kMaxRows; ++i) {
    Row& r = s_rows[i];
    if (i >= static_cast<int>(rows.size())) {
      if (!lv_obj_has_flag(r.obj, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(r.obj, LV_OBJ_FLAG_HIDDEN);
      continue;
    }
    const Aircraft& a = *rows[i];
    std::string alt = altText(a) + climbSymbol(a);
    // Unknown speed and track are blank rather than zero, so a column of
    // numbers never lies about an aircraft that is not reporting.
    std::string gs = speedText(a.gsKt);
    std::string trk = a.hasTrack ? trackText(a.track) : std::string();
    std::string dist = distanceText(a.distNm);
    if (r.name != a.label() || !lv_color_eq(r.color, altColor(a)) || r.alt != alt || r.dist != dist ||
        r.type != a.type || r.gs != gs || r.trk != trk) {
      r.name = a.label();
      r.color = altColor(a);
      r.alt = std::move(alt);
      r.type = a.type;
      r.gs = std::move(gs);
      r.trk = std::move(trk);
      r.dist = std::move(dist);
      lv_obj_invalidate(r.obj);
    }
    if (lv_obj_has_flag(r.obj, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(r.obj, LV_OBJ_FLAG_HIDDEN);
    s.rowHex.push_back(a.hex);
  }
}

// Where one cell of the table sits, in screen pixels.
struct Cell {
  int x, y, w, h;
  bool right;  // numbers align on their last digit
};

// One field of a row, vertically centred. Text wider than its column is cut
// rather than wrapped, as a second line would show under the row. `cut` is the
// caller's, because LVGL keeps the draw task's text pointer until the layer is
// flushed: a local string would be read back after it was destroyed.
void rowText(lv_layer_t* layer, const std::string& text, const lv_font_t* font, lv_color_t color, const Cell& cell,
             std::string& cut) {
  lv_draw_label_dsc_t d;
  lv_draw_label_dsc_init(&d);
  d.text = text.c_str();
  d.font = font;
  d.color = color;
  d.opa = kListOpa;
  d.align = cell.right ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT;
  d.flag = LV_TEXT_FLAG_EXPAND;
  lv_point_t size;
  lv_text_get_size(&size, text.c_str(), font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  if (size.x > cell.w) {
    cut = text;
    while (!cut.empty() && size.x > cell.w) {
      cut.pop_back();
      lv_text_get_size(&size, cut.c_str(), font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    }
    d.text = cut.c_str();
  }
  // With EXPAND the text is laid out at its own width, so align by hand.
  const int tx = cell.right ? cell.x + cell.w - size.x : cell.x;
  const int ty = cell.y + (cell.h - lv_font_get_line_height(font)) / 2;
  lv_area_t area = {tx, ty, tx + size.x, ty + lv_font_get_line_height(font)};
  lv_draw_label(layer, &d, &area);
}

// Which of the row's strings a column shows. Both the row and the header go
// through the table, so neither names a field and neither has to change when a
// column is added or removed.
const std::string& rowField(const Row& r, layout::Field f) {
  switch (f) {
    case layout::Field::Callsign: return r.name;
    case layout::Field::Type: return r.type;
    case layout::Field::Altitude: return r.alt;
    case layout::Field::Speed: return r.gs;
    case layout::Field::Track: return r.trk;
    case layout::Field::Distance: return r.dist;
  }
  std::unreachable();  // -Wswitch names any enumerator added without a case
}

const lv_font_t* fieldFont(layout::Field f) {
  return f == layout::Field::Callsign ? &lv_font_montserrat_14 : &lv_font_montserrat_12;
}

// The callsign is the one that has to be found at a glance and the altitude is
// the one that says whether an aircraft is worth a tap; the rest are dim.
lv_color_t fieldColor(const Row& r, layout::Field f) {
  switch (f) {
    case layout::Field::Callsign: return r.color;
    case layout::Field::Altitude: return kText;
    case layout::Field::Type:
    case layout::Field::Speed:
    case layout::Field::Track:
    case layout::Field::Distance: return kDim;
  }
  std::unreachable();
}

// A row draws its own fields: each LVGL widget costs a fixed few hundred
// microseconds per repaint, so a label per field made the list the slowest
// thing on the screen.
void drawRow(lv_event_t* e) {
  Row& r = s_rows[reinterpret_cast<uintptr_t>(lv_event_get_user_data(e))];  // cut is scratch
  lv_layer_t* layer = lv_event_get_layer(e);
  lv_area_t box;
  lv_obj_get_coords(r.obj, &box);
  const int x = box.x1 + 3, w = kInnerW - 6;
  for (std::size_t i = 0; i < layout::kColumnCount; ++i) {
    const layout::Column& c = layout::kColumns[i];
    const std::string& text = rowField(r, c.field);
    if (text.empty()) continue;
    const Cell cell{x + layout::columnX(i, w), box.y1, layout::columnW(i, w), kRowH, c.right};
    rowText(layer, text, fieldFont(c.field), fieldColor(r, c.field), cell, r.cut);
  }
}

// The header's whole job is to say which unit the numbers under it are in, and
// that is a setting, so the text is built here rather than baked into the table.
// It is kept in statics because LVGL holds the draw task's text pointer until
// the layer is flushed: a stack buffer would be read back after it was gone, and
// the header would paint whatever had been written over it.
std::array<std::string, layout::kColumnCount> s_headerText;
std::string s_headerCut;

void refreshHeader() {
  for (std::size_t i = 0; i < layout::kColumnCount; ++i) {
    std::string text{layout::kColumns[i].header};
    switch (layout::kColumns[i].field) {
      case layout::Field::Altitude: text += s.metric ? " m" : " ft"; break;
      case layout::Field::Speed: text += s.metric ? " km/h" : " kt"; break;
      case layout::Field::Distance: text += s.metric ? " km" : " nm"; break;
      case layout::Field::Callsign:
      case layout::Field::Type:
      case layout::Field::Track: break;
    }
    s_headerText[i] = std::move(text);
  }
}

void drawHeader(lv_event_t* e) {
  lv_layer_t* layer = lv_event_get_layer(e);
  lv_area_t box;
  lv_obj_get_coords(s_header, &box);
  const int x = box.x1 + 3, w = kInnerW - 6;
  for (std::size_t i = 0; i < layout::kColumnCount; ++i) {
    const layout::Column& c = layout::kColumns[i];
    const Cell cell{x + layout::columnX(i, w), box.y1, layout::columnW(i, w), layout::kHeaderH, c.right};
    rowText(layer, s_headerText[i], &lv_font_montserrat_12, kDim, cell, s_headerCut);
  }
}

// One line per aircraft, with the fields the table's columns ask for.
void createRows() {
  for (int i = 0; i < kMaxRows; ++i) {
    lv_obj_t* row = lv_obj_create(s_list);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), kRowH);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(row, kDivider, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_bg_color(row, kButtonPressed, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN));
    void* index = reinterpret_cast<void*>(static_cast<uintptr_t>(i));
    lv_obj_add_event_cb(row, onRowClicked, LV_EVENT_CLICKED, index);
    lv_obj_add_event_cb(row, drawRow, LV_EVENT_DRAW_MAIN, index);
    s_rows[i].obj = row;
  }
}

// The header scrolls with nothing: it is a sibling above the list, drawn from
// the same table, so a column and its heading cannot drift apart.
void createHeader() {
  if (!layout::kHeader) return;
  s_header = lv_obj_create(lv_obj_get_parent(s_list));
  lv_obj_remove_style_all(s_header);
  lv_obj_set_pos(s_header, kInset, kInset);
  lv_obj_set_size(s_header, kInnerW, layout::kHeaderH);
  lv_obj_remove_flag(s_header, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(s_header, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(s_header, drawHeader, LV_EVENT_DRAW_MAIN, nullptr);
  lv_obj_move_to_index(s_header, 0);
  refreshHeader();
}

void updateRange() {
  char buf[16];
  rangeText(buf, sizeof buf, viewNm(), distUnit());
  lv_label_set_text(s_range, buf);
  const int i = rangeIndex(viewNm());
  lv_obj_set_state(s_rangeOut, LV_STATE_DISABLED, i == coast::kScales - 1);
  lv_obj_set_state(s_rangeIn, LV_STATE_DISABLED, i == 0);
}

void applyUnits(bool metric) {
  if (metric == s.metric) return;
  s.metric = metric;
  lv_obj_set_state(s_metricBtn, LV_STATE_CHECKED, metric);
  updateRange();
  rebuildList();
  // The head of each column names its unit, so it is rebuilt with them.
  refreshHeader();
  if (s_header != nullptr) lv_obj_invalidate(s_header);
  if (!s.selected.empty()) refreshDetail();
  if (renderBackground()) lv_obj_invalidate(s_scope);  // the ring labels
}

// Two taps: the first arms the button and says so, the second wipes the network
// and restarts. A single tap would be too easy to hit while reaching for Done.
void onResetClicked(lv_event_t*) {
  lv_obj_t* label = lv_obj_get_child(s_resetBtn, 0);
  if (s_resetArmedAtUs == 0) {
    s_resetArmedAtUs = esp_timer_get_time();
    lv_obj_add_state(s_resetBtn, LV_STATE_CHECKED);
    lv_label_set_text(label, "Tap again to reset Wi-Fi");
    return;
  }
  s_resetArmedAtUs = 0;
  lv_obj_remove_state(s_resetBtn, LV_STATE_CHECKED);
  lv_label_set_text(label, "Reset Wi-Fi");
  if (s_resetChosen != nullptr) s_resetChosen();
}

void onMetricClicked(lv_event_t*) {
  const bool metric = !s.metric;
  setUnits(metric);
  if (s_unitsChosen) s_unitsChosen(metric);
}

// A range the user picked, as opposed to one restored from settings. The setting
// is the single source of truth: saving it reconfigures the feed, which calls
// setHome, which brings the scope to the same range a tick later.
void chooseRange(int index) {
  index = std::clamp(index, 0, coast::kScales - 1);
  const int nm = static_cast<int>(std::lround(coast::kRangeNm[index]));
  if (nm == s.radiusNm) return;
  if (s_rangeChosen) {
    s_rangeChosen(nm);
  } else {
    s.radiusNm = nm;
    updateRange();
    rebuildList();
    updateScope();
  }
}

void onRangeClicked(lv_event_t* e) {
  // "-" is wider, so it steps up the list; "+" is tighter.
  const int dir = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
  chooseRange(rangeIndex(s.radiusNm) + dir);
}

void updateGroundButtons() {
  for (int i = 0; i < 3; ++i) lv_obj_set_state(s_groundOpts[i], LV_STATE_CHECKED, s.ground == kGroundModes[i]);
}

void onGroundClicked(lv_event_t* e) {
  const Ground mode = kGroundModes[reinterpret_cast<intptr_t>(lv_event_get_user_data(e))];
  setGround(mode);
  if (s_groundChosen) s_groundChosen(mode);
}

void onConfigClicked(lv_event_t*) {
  s.configOpen = !s.configOpen;
  showView();
}

// Blinds/lights control menu. The command names are shared with the web /ctl
// endpoint through Ctl.h, so the panel and the web page send identical MQTT
// payloads. Indices here must match the order of kCtlCmds.
constexpr const char* kCtlCmds[] = {"light_on", "light_off", "desk_on",
                                    "desk_off", "blind_up", "blind_stop", "blind_down"};

void onControlsClicked(lv_event_t*) {
  s_ctrlOpen = !s_ctrlOpen;
  setHidden(s_controls, !s_ctrlOpen);
  if (s_ctrlOpen) lv_obj_move_foreground(s_controls);  // sit above the radar
}

void onCtlCmdClicked(lv_event_t* e) {
  const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
  ctlPublish(kCtlCmds[idx]);  // fire-and-forget; the menu stays open
}

void updateTrails() {
  HexMap<PsVector<Point>> next;
  for (const Aircraft& a : s.snap->aircraft) {
    auto& pts = next[a.hex];
    auto it = s.trails.find(a.hex);
    if (it != s.trails.end()) pts = std::move(it->second);
    Point p;
    position(a, p.eastNm, p.northNm);
    if (pts.empty() || std::hypot(p.eastNm - pts.back().eastNm, p.northNm - pts.back().northNm) > 0.02f) {
      pts.push_back(p);
      if (pts.size() > kTrailLen) pts.erase(pts.begin());
    }
  }
  s.trails = std::move(next);
}

void onScopeClicked(lv_event_t*) {
  lv_point_t pt;
  lv_indev_get_point(lv_indev_active(), &pt);
  lv_area_t box;
  lv_obj_get_coords(s_scope, &box);
  const float tx = pt.x - (box.x1 + kScope / 2), ty = pt.y - (box.y1 + kScope / 2);
  const Aircraft* best = nullptr;
  float bestD = kPickRadiusPx;
  const int64_t now = esp_timer_get_time();
  for (const Aircraft& a : s.snap->aircraft) {
    // A tap on a ground badge falls through to the range, which splits the crowd.
    if (!drawnSingly(a)) continue;
    float east, north, x, y;
    if (!drawnPosition(a, now, east, north)) continue;
    toScope(east, north, x, y);
    const float d = std::hypot(x - tx, y - ty);
    if (d < bestD) {
      bestD = d;
      best = &a;
    }
  }
  if (best) {
    s.selected = best->hex;
    s.configOpen = false;
  } else {
    chooseRange((rangeIndex(s.radiusNm) - 1 + coast::kScales) % coast::kScales);
  }
  refreshDetail();
  updateScope();
}

int flyingNow() {
  return std::count_if(s.snap->aircraft.begin(), s.snap->aircraft.end(),
                       [](const Aircraft& a) { return !a.onGround; });
}

// Different aircraft seen flying in the last hour. In PSRAM, as internal RAM is tight.
struct Seen {
  uint32_t icao;
  uint32_t minute;
};
constexpr int kSeenCap = 2048;
constexpr uint32_t kHourMin = 60;
Seen* s_seen;
int s_seenCount;

// The in-the-air count once a minute, for the hourly average.
int s_samples[kHourMin];
int s_sampleCount;
int s_sampleNext;
uint32_t s_sampleMinute = UINT32_MAX;

uint32_t icaoKey(const std::string& hex) {
  const bool tisb = !hex.empty() && hex[0] == '~';  // non-ICAO address
  return strtoul(hex.c_str() + tisb, nullptr, 16) | (tisb ? 0x1000000u : 0);
}

void recordSeen() {
  if (!s_seen) return;
  const uint32_t now = esp_timer_get_time() / 60000000;
  for (const Aircraft& a : s.snap->aircraft) {
    if (a.onGround) continue;
    const uint32_t key = icaoKey(a.hex);
    Seen* end = s_seen + s_seenCount;
    Seen* it = std::find_if(s_seen, end, [key](const Seen& e) { return e.icao == key; });
    if (it != end) {
      it->minute = now;
    } else if (s_seenCount < kSeenCap) {
      s_seen[s_seenCount++] = {key, now};
    }
  }
  Seen* end = std::remove_if(s_seen, s_seen + s_seenCount, [now](const Seen& e) { return now - e.minute >= kHourMin; });
  s_seenCount = end - s_seen;
  if (now != s_sampleMinute) {
    s_sampleMinute = now;
    s_samples[s_sampleNext] = flyingNow();
    s_sampleNext = (s_sampleNext + 1) % kHourMin;
    s_sampleCount = std::min<int>(s_sampleCount + 1, kHourMin);
  }
}

void updateStatus() {
  const int64_t now = esp_timer_get_time();
  char buf[96];
  if (s.net == Net::Unprovisioned) {
    snprintf(buf, sizeof buf, "No Wi-Fi\nset up");
  } else if (s.net == Net::Connecting) {
    snprintf(buf, sizeof buf, "Wi-Fi\nconnecting");
  } else if (!s.error.empty() && s.snap->fetchedUs == 0) {
    snprintf(buf, sizeof buf, "%s", s.error.c_str());
  } else if (s.snap->fetchedUs == 0) {
    snprintf(buf, sizeof buf, "Fetching");
  } else {
    const int age = static_cast<int>((now - s.snap->fetchedUs) / 1000000);
    // The feed is fetched for the range on show, so every aircraft is in view.
    char count[40];
    snprintf(count, sizeof count, "%d in the air", flyingNow());
    snprintf(buf, sizeof buf, "%s\n%s%ds ago", count, s.error.empty() ? "" : "STALE ", age);
  }
  setText(s_status, buf);
  setTextColor(s_status, s.error.empty() || s.snap->fetchedUs == 0 ? kDim : kEmergency);
}

void updateClock() {
  time_t t = time(nullptr);
  struct tm tm;
  localtime_r(&t, &tm);
  // RTC keeps time across soft resets, so a plausible year means synced.
  const int minute = tm.tm_year + 1900 >= 2025 ? tm.tm_hour * 60 + tm.tm_min : -2;
  if (minute == s.lastMinute) return;
  s.lastMinute = minute;
  if (minute < 0) {
    lv_label_set_text(s_clock, "--:--");
  } else {
    char buf[8];
    strftime(buf, sizeof buf, "%H:%M", &tm);
    lv_label_set_text(s_clock, buf);
  }
}

void tick(lv_timer_t*) {
  bool homeDirty, groundChanged, sweep, metric, coast, busy, addressChanged;
  uint32_t glyphGen;
  {
    std::lock_guard<std::mutex> g(s_inMutex);
    s.net = s_inNet;
    if (s.message != s_inMessage) {
      s.message = s_inMessage;
      lv_label_set_text(s_scopeMsg, s.message.c_str());
      if (s.message.empty()) {
        lv_obj_add_flag(s_scopeMsg, LV_OBJ_FLAG_HIDDEN);
      } else {
        lv_obj_remove_flag(s_scopeMsg, LV_OBJ_FLAG_HIDDEN);
      }
    }
    homeDirty = s_inHomeDirty;
    s_inHomeDirty = false;
    if (homeDirty) {
      s.homeLat = s_inLat;
      s.homeLon = s_inLon;
      s.radiusNm = s_inRadius;
    }
    busy = s_inBusy;
    glyphGen = s_inGlyphGen;
    addressChanged = s_inHost != s.host || s_inIp != s.ip;
    if (addressChanged) {
      s.host = s_inHost;
      s.ip = s_inIp;
    }
    groundChanged = s.ground != s_inGround;
    s.ground = s_inGround;
    coast = s_inCoast;
    sweep = s_inSweep;
    metric = s_inMetric;
  }
  applySweep(sweep);
  applyUnits(metric);
  if (busy != s.busy) {
    s.busy = busy;
    // The message moves down to make room for the arc, and back up when it goes.
    lv_obj_align(s_scopeMsg, LV_ALIGN_CENTER, 0, busy ? kBusyFromCentre / 2 : 0);
    lv_obj_invalidate(s_scope);
  }
  applyCoast(coast);
  if (homeDirty) {
    s.trails.clear();
    updateRange();
  }
  if (groundChanged) {
    const Aircraft* sel = findSelected();
    if (sel && sel->onGround && s.ground == Ground::Hide) s.selected.clear();
    updateGroundButtons();
    rebuildList();
    refreshDetail();
  }
  if (s_resetBtn != nullptr && s_resetArmedAtUs != 0 && esp_timer_get_time() - s_resetArmedAtUs > 4000000) {
    s_resetArmedAtUs = 0;
    lv_obj_remove_state(s_resetBtn, LV_STATE_CHECKED);
    lv_label_set_text(lv_obj_get_child(s_resetBtn, 0), "Reset Wi-Fi");
  }
  s.error = feed::lastError();
  const uint32_t gen = feed::generation();
  const int64_t now = esp_timer_get_time();
  if (gen != s.generation) {
    s.generation = gen;
    HexMap<Point> shown;
    for (const Aircraft& a : s.snap->aircraft) {
      if (a.onGround) continue;
      Point& p = shown[a.hex];
      shownPosition(a, now, p.eastNm, p.northNm);
    }
    s.snap = feed::latest();
    startEasing(shown, now);
    HexMap<Point> painted;
    for (const Aircraft& a : s.snap->aircraft) {
      auto it = s.painted.find(a.hex);
      if (it != s.painted.end()) painted.emplace(a.hex, it->second);
    }
    s.painted = std::move(painted);
    recordSeen();
    updateTrails();
    rebuildList();
    if (!s.selected.empty()) refreshDetail();
  }
  if (addressChanged && s_webHost != nullptr) {
    lv_label_set_text(s_webHost, s.host.empty() ? "not on a network yet" : s.host.c_str());
    lv_label_set_text(s_webIp, s.host.empty() ? "" : s.ip.c_str());
  }
  if (glyphGen != s_glyphGen) {
    s_glyphGen = glyphGen;
    s_bgKey = BgKey{};  // a landmark set changed: rebuild the background
  }
  updateScope();  // every tick, as aircraft are carried on between polls
  updateStatus();
  updateClock();
}

lv_obj_t* plainBox(lv_obj_t* parent) {
  lv_obj_t* o = lv_obj_create(parent);
  lv_obj_set_style_radius(o, 0, 0);
  lv_obj_set_style_border_width(o, 0, 0);
  lv_obj_set_style_pad_all(o, 0, 0);
  return o;
}

constexpr int kButtonH = 28;  // the gear menu stacks five rows, so no taller
constexpr int kBarButtonH = 36;

lv_obj_t* button(lv_obj_t* parent, const char* text, const lv_font_t* font, int x, int w, lv_event_cb_t cb,
                 intptr_t arg, int h = kButtonH) {
  lv_obj_t* b = lv_button_create(parent);
  lv_obj_remove_style_all(b);
  lv_obj_set_size(b, w, h);
  // A fingertip is wider than these buttons and the touch controller reports
  // its centre, so a touch just outside the drawn edge still counts.
  lv_obj_set_ext_click_area(b, 4);
  lv_obj_set_style_radius(b, 6, 0);
  lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_color(b, kButton, 0);
  lv_obj_set_style_bg_color(b, kButtonPressed, LV_STATE_PRESSED);
  lv_obj_set_style_opa(b, LV_OPA_40, LV_STATE_DISABLED);
  lv_obj_align(b, LV_ALIGN_BOTTOM_LEFT, x, -2);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, reinterpret_cast<void*>(arg));
  lv_obj_t* l = lv_label_create(b);
  lv_label_set_text(l, text);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, kText, 0);
  lv_obj_center(l);
  return b;
}

// Office/desk lights are toggles that display their state, so the menu shows
// status instead of separate on/off buttons.
void onToggleClicked(lv_event_t* e) {
  const int which = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
  if (which == 0) {
    s_officeOn = !s_officeOn;
    ctlPublish(s_officeOn ? "light_on" : "light_off");
    lv_label_set_text(s_officeLbl, s_officeOn ? "Office ON" : "Office OFF");
  } else {
    s_deskOn = !s_deskOn;
    ctlPublish(s_deskOn ? "desk_on" : "desk_off");
    lv_label_set_text(s_deskLbl, s_deskOn ? "Desk ON" : "Desk OFF");
  }
}

// Full-screen blinds/lights control menu. Created hidden on the active screen;
// the opener button in the right-hand panel toggles it. It covers the radar and
// panel while open, but both keep updating underneath, so closing shows a live
// view. Every button publishes through ctlPublish(), the same path the web /ctl
// endpoint uses, so the payloads are identical.
void buildControlsMenu(lv_obj_t* screen) {
  s_controls = plainBox(screen);
  // Confine the menu to the portrait window so the buttons read as one tidy
  // column instead of being sliced across the circular and rectangular cutouts.
  constexpr int kRectX = 330;
  constexpr int kRectW = 104;
  lv_obj_set_pos(s_controls, kRectX, 0);
  lv_obj_set_size(s_controls, kRectW, board::kHeight);
  lv_obj_set_style_bg_color(s_controls, kBg, 0);
  lv_obj_set_style_bg_opa(s_controls, LV_OPA_COVER, 0);
  lv_obj_remove_flag(s_controls, LV_OBJ_FLAG_SCROLLABLE);
  // Clickable so taps land here instead of falling through to the radar.
  lv_obj_add_flag(s_controls, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN));

  const lv_font_t* const btnFont = &lv_font_montserrat_16;
  lv_obj_t* title = lv_label_create(s_controls);
  lv_obj_set_style_text_font(title, btnFont, 0);
  lv_obj_set_style_text_color(title, kText, 0);
  lv_label_set_text(title, "Lights");
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 4);

  int y = 28;
  lv_obj_t* office = button(s_controls, "Office", btnFont, 0, kRectW - 8, onToggleClicked, 0, 34);
  lv_obj_align(office, LV_ALIGN_TOP_LEFT, 4, y);
  y += 36;
  s_officeLbl = lv_obj_get_child(office, 0);
  lv_label_set_text(s_officeLbl, "Office OFF");
  lv_obj_t* desk = button(s_controls, "Desk", btnFont, 0, kRectW - 8, onToggleClicked, 1, 34);
  lv_obj_align(desk, LV_ALIGN_TOP_LEFT, 4, y);
  y += 36;
  s_deskLbl = lv_obj_get_child(desk, 0);
  lv_label_set_text(s_deskLbl, "Desk OFF");
  lv_obj_t* blindUp = button(s_controls, "Blind Up", btnFont, 0, kRectW - 8, onCtlCmdClicked, 4, 34);
  lv_obj_align(blindUp, LV_ALIGN_TOP_LEFT, 4, y);
  y += 36;
  lv_obj_t* blindStop = button(s_controls, "Blind Stop", btnFont, 0, kRectW - 8, onCtlCmdClicked, 5, 34);
  lv_obj_align(blindStop, LV_ALIGN_TOP_LEFT, 4, y);
  y += 36;
  lv_obj_t* blindDown = button(s_controls, "Blind Down", btnFont, 0, kRectW - 8, onCtlCmdClicked, 6, 34);
  lv_obj_align(blindDown, LV_ALIGN_TOP_LEFT, 4, y);
  y += 36;
  lv_obj_t* back = button(s_controls, "Back", btnFont, 0, kRectW - 8, onControlsClicked, 0, 34);
  lv_obj_align(back, LV_ALIGN_TOP_LEFT, 4, y);
}

}  // namespace

// A different map is loaded than the one the last background was painted from.
// The key covers where the scope is, not which tables were used, so nudge it and
// let the next tick rebuild — otherwise a fetch for the same place leaves the old
// coast on screen.
void refreshCoast() { s_bgKey.nm = -2.0f; }

void init(double homeLat, double homeLon, int radiusNm) {
  display::Guard lock;
  s.homeLat = homeLat;
  s.homeLon = homeLon;
  s.radiusNm = radiusNm;
  s_seen = static_cast<Seen*>(heap_caps_malloc(kSeenCap * sizeof(Seen), MALLOC_CAP_SPIRAM));

  lv_obj_t* screen = lv_screen_active();
  lv_obj_set_style_bg_color(screen, kBg, 0);
  lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

  s_scope = plainBox(screen);
  lv_obj_set_pos(s_scope, 0, 0);
  lv_obj_set_size(s_scope, kScope, kScope);
  lv_obj_set_style_bg_color(s_scope, kBg, 0);
  lv_obj_remove_flag(s_scope, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(s_scope, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(s_scope, drawScope, LV_EVENT_DRAW_MAIN, nullptr);
  lv_obj_add_event_cb(s_scope, onScopeClicked, LV_EVENT_CLICKED, nullptr);

  s_bgPixels = static_cast<uint16_t*>(heap_caps_malloc(kScope * kScope * sizeof(uint16_t), MALLOC_CAP_SPIRAM));
  assert(s_bgPixels);
  lv_draw_buf_init(&s_bgBuf, kScope, kScope, LV_COLOR_FORMAT_RGB565, kScope * sizeof(uint16_t), s_bgPixels,
                   kScope * kScope * sizeof(uint16_t));
  s_bgCanvas = lv_canvas_create(screen);
  lv_canvas_set_draw_buf(s_bgCanvas, &s_bgBuf);
  lv_obj_add_flag(s_bgCanvas, LV_OBJ_FLAG_HIDDEN);  // only ever drawn into
  renderBackground();

  s_scopeMsg = lv_label_create(s_scope);
  lv_obj_set_width(s_scopeMsg, kScope - 80);  // stays inside the round window
  lv_label_set_long_mode(s_scopeMsg, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_align(s_scopeMsg, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_font(s_scopeMsg, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(s_scopeMsg, kText, 0);
  lv_obj_set_style_bg_color(s_scopeMsg, kPanelBg, 0);
  lv_obj_set_style_bg_opa(s_scopeMsg, LV_OPA_80, 0);
  lv_obj_set_style_pad_all(s_scopeMsg, 8, 0);
  lv_obj_center(s_scopeMsg);
  lv_obj_add_flag(s_scopeMsg, LV_OBJ_FLAG_HIDDEN);

  lv_obj_t* panel = plainBox(screen);
  lv_obj_set_pos(panel, kPanelX, 0);
  lv_obj_set_size(panel, kPanelW, board::kHeight);
  lv_obj_set_style_bg_color(panel, kPanelBg, 0);
  lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

  s_list = plainBox(panel);
  // The case's portrait window only shows the top of the panel, so the controls
  // box sits above the list and the list is trimmed to end at the window's edge
  // instead of running down under the plastic.
  lv_obj_set_pos(s_list, kInset, kListY + kControlsH + 4);
  lv_obj_set_size(s_list, kInnerW, kListBodyH - kControlsH - 4);
  lv_obj_set_style_bg_color(s_list, kPanelBg, 0);
  lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(s_list, 0, 0);
  lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_ACTIVE);
  createRows();
  createHeader();

  s_detail = plainBox(panel);
  lv_obj_set_pos(s_detail, kInset, kInset);
  lv_obj_set_size(s_detail, kInnerW, kListH);
  lv_obj_set_style_bg_color(s_detail, kPanelBg, 0);
  lv_obj_set_style_pad_all(s_detail, 4, 0);
  lv_obj_remove_flag(s_detail, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(s_detail, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN));
  lv_obj_add_event_cb(s_detail, onDetailClicked, LV_EVENT_CLICKED, nullptr);

  s_detailTitle = lv_label_create(s_detail);
  lv_obj_set_style_text_font(s_detailTitle, &lv_font_montserrat_16, 0);
  lv_obj_align(s_detailTitle, LV_ALIGN_TOP_LEFT, 0, 0);

  s_detailBody = lv_label_create(s_detail);
  lv_obj_set_width(s_detailBody, kInnerW - 8);
  lv_obj_set_style_text_font(s_detailBody, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(s_detailBody, kText, 0);
  lv_obj_set_style_text_line_space(s_detailBody, 2, 0);
  lv_obj_align(s_detailBody, LV_ALIGN_TOP_LEFT, 0, 24);

  lv_obj_t* hint = lv_label_create(s_detail);
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(hint, kDim, 0);
  lv_label_set_text(hint, "tap to go back");
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, 0);

  s_config = plainBox(panel);
  lv_obj_set_pos(s_config, kInset, kInset);
  lv_obj_set_size(s_config, kInnerW, kListH);
  lv_obj_set_style_bg_color(s_config, kPanelBg, 0);
  lv_obj_set_style_pad_all(s_config, 4, 0);
  lv_obj_remove_flag(s_config, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(s_config, LV_OBJ_FLAG_HIDDEN);

  lv_obj_t* title = lv_label_create(s_config);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(title, kText, 0);
  lv_label_set_text(title, "Settings");
  lv_obj_align(title, LV_ALIGN_TOP_LEFT, 0, 0);

  lv_obj_t* groundTitle = lv_label_create(s_config);
  lv_obj_set_style_text_font(groundTitle, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(groundTitle, kDim, 0);
  lv_label_set_text(groundTitle, "Aircraft on the ground");
  lv_obj_align(groundTitle, LV_ALIGN_TOP_LEFT, 0, 28);
  for (int i = 0; i < 3; ++i) {
    s_groundOpts[i] = button(s_config, kGroundNames[i], &lv_font_montserrat_14, 0, kInnerW - 8, onGroundClicked, i);
    lv_obj_align(s_groundOpts[i], LV_ALIGN_TOP_LEFT, 0, 46 + i * (kButtonH + 4));
    lv_obj_set_style_bg_color(s_groundOpts[i], kRing, LV_STATE_CHECKED);
  }
  // Three across, so the labels drop to 12 px to fit 45 px of button.
  constexpr int kGap = 4, kThirdW = (kInnerW - 8 - 2 * kGap) / 3;
  constexpr int kTogglesY = 46 + 3 * (kButtonH + 4) + 6;
  s_sweepBtn = button(s_config, "Sweep", &lv_font_montserrat_12, 0, kThirdW, onSweepClicked, 0);
  lv_obj_align(s_sweepBtn, LV_ALIGN_TOP_LEFT, 0, kTogglesY);
  lv_obj_set_style_bg_color(s_sweepBtn, kRing, LV_STATE_CHECKED);
  s_metricBtn = button(s_config, "Metric", &lv_font_montserrat_12, 0, kThirdW, onMetricClicked, 0);
  lv_obj_align(s_metricBtn, LV_ALIGN_TOP_LEFT, kThirdW + kGap, kTogglesY);
  lv_obj_set_style_bg_color(s_metricBtn, kRing, LV_STATE_CHECKED);
  s_coastBtn = button(s_config, "Coast", &lv_font_montserrat_12, 0, kThirdW, onCoastClicked, 0);
  lv_obj_align(s_coastBtn, LV_ALIGN_TOP_LEFT, 2 * (kThirdW + kGap), kTogglesY);
  lv_obj_set_style_bg_color(s_coastBtn, kRing, LV_STATE_CHECKED);
  lv_obj_set_state(s_coastBtn, LV_STATE_CHECKED, s.coast);
#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B
  // The 4" panel has no room left below the toggles; its brightness is set from
  // the web page.
  const int kBriteY = kTogglesY + kButtonH + 10;
  lv_obj_t* brightTitle = lv_label_create(s_config);
  lv_obj_set_style_text_font(brightTitle, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(brightTitle, kDim, 0);
  lv_label_set_text(brightTitle, "Brightness");
  lv_obj_align(brightTitle, LV_ALIGN_TOP_LEFT, 0, kBriteY);
  s_brightLabel = lv_label_create(s_config);
  lv_obj_set_style_text_font(s_brightLabel, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(s_brightLabel, kRingText, 0);
  lv_label_set_text_fmt(s_brightLabel, "%d%%", s_brightness);
  lv_obj_align(s_brightLabel, LV_ALIGN_TOP_RIGHT, 0, kBriteY);
  const int kHalf = (kInnerW - 8 - kGap) / 2;
  lv_obj_t* minus = button(s_config, "-", &lv_font_montserrat_16, 0, kHalf, onBrightMinus, 0, 26);
  lv_obj_align(minus, LV_ALIGN_TOP_LEFT, 0, kBriteY + 18);
  lv_obj_t* plus = button(s_config, "+", &lv_font_montserrat_16, 0, kHalf, onBrightPlus, 0, 26);
  lv_obj_align(plus, LV_ALIGN_TOP_LEFT, kHalf + kGap, kBriteY + 18);
#endif
  lv_obj_t* done = button(s_config, "Done", &lv_font_montserrat_14, 0, kInnerW - 8, onConfigClicked, 0);
  lv_obj_align(done, LV_ALIGN_BOTTOM_LEFT, 0, 0);
  // Forgetting the network is the only way back in when the router changes, and
  // the 7" boards have no BOOT key to hold, so it lives here. The 4" keeps the
  // key and has no room for the row. Disarmed on its own after four seconds so a
  // stray tap cannot leave it primed.
  if (!board::kHasBootKey) {
    s_resetBtn = button(s_config, "Reset Wi-Fi", &lv_font_montserrat_14, 0, kInnerW - 8, onResetClicked, 0);
    lv_obj_align(s_resetBtn, LV_ALIGN_BOTTOM_LEFT, 0, -(kButtonH + 6));
    lv_obj_set_style_bg_color(s_resetBtn, kRing, LV_STATE_CHECKED);

    // Where to find this page again. Somebody setting the monitor up at a
    // friend's house has the address once, on the screen, and then in the menu.
    const int kWebY = kButtonH + 6 + kButtonH + 14;  // the reset button and a gap
    lv_obj_t* webTitle = lv_label_create(s_config);
    lv_obj_set_style_text_font(webTitle, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(webTitle, kDim, 0);
    lv_label_set_text(webTitle, "Web page");
    lv_obj_align(webTitle, LV_ALIGN_BOTTOM_LEFT, 0, -(kWebY + 30));

    s_webHost = lv_label_create(s_config);
    lv_obj_set_style_text_font(s_webHost, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_webHost, kRingText, 0);
    lv_label_set_text(s_webHost, "not on a network yet");
    lv_obj_align(s_webHost, LV_ALIGN_BOTTOM_LEFT, 0, -(kWebY + 15));

    s_webIp = lv_label_create(s_config);
    lv_obj_set_style_text_font(s_webIp, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_webIp, kRingText, 0);
    lv_label_set_text(s_webIp, "");
    lv_obj_align(s_webIp, LV_ALIGN_BOTTOM_LEFT, 0, -kWebY);
  }

  lv_obj_t* controls = plainBox(panel);
  lv_obj_set_pos(controls, kInset, kInset);
  lv_obj_set_size(controls, kInnerW, kControlsH);
  lv_obj_set_style_bg_opa(controls, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_side(controls, LV_BORDER_SIDE_TOP, 0);
  lv_obj_set_style_border_color(controls, kDivider, 0);
  lv_obj_set_style_border_width(controls, 1, 0);
  lv_obj_remove_flag(controls, LV_OBJ_FLAG_SCROLLABLE);
  s_controlsBox = controls;

  s_clock = lv_label_create(controls);
  lv_obj_set_style_text_font(s_clock, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(s_clock, kText, 0);
  lv_label_set_text(s_clock, "--:--");
  lv_obj_align(s_clock, LV_ALIGN_TOP_LEFT, 2, 6);

  s_status = lv_label_create(controls);
  lv_obj_set_size(s_status, 84, 2 * lv_font_get_line_height(&lv_font_montserrat_12));
  lv_label_set_long_mode(s_status, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_font(s_status, &lv_font_montserrat_12, 0);
  lv_obj_set_style_text_color(s_status, kDim, 0);
  lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_RIGHT, 0);
  lv_label_set_text(s_status, "");
  lv_obj_align(s_status, LV_ALIGN_TOP_RIGHT, -2, 2);

  // Blinds & lights: opens the full-screen control menu. Sits above the
  // [-] range [+] [settings] row so it is always reachable.
  lv_obj_t* controlsBtn =
      button(controls, "Blinds & lights", &lv_font_montserrat_14, 0, kInnerW, onControlsClicked, 0, 28);
  lv_obj_align(controlsBtn, LV_ALIGN_TOP_LEFT, 0, 36);

  // [-] range [+] [settings]; "+" steps to a tighter range, as on a map.
  constexpr int kStepW = 35, kRangeW = 50, kConfigW = kInnerW - 2 * kStepW - kRangeW - 2;
  s_rangeOut = button(controls, LV_SYMBOL_MINUS, &lv_font_montserrat_14, 0, kStepW, onRangeClicked, 1, kBarButtonH);
  s_rangeIn = button(controls, LV_SYMBOL_PLUS, &lv_font_montserrat_14, kStepW + kRangeW, kStepW, onRangeClicked, -1,
                     kBarButtonH);
  s_configBtn = button(controls, LV_SYMBOL_SETTINGS, &lv_font_montserrat_14, kInnerW - kConfigW, kConfigW,
                       onConfigClicked, 0, kBarButtonH);
  lv_obj_set_style_bg_color(s_configBtn, kButtonPressed, LV_STATE_CHECKED);
  s_range = lv_label_create(controls);
  lv_obj_set_width(s_range, kRangeW);
  lv_obj_set_style_text_align(s_range, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_font(s_range, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(s_range, kRingText, 0);
  lv_obj_align(s_range, LV_ALIGN_BOTTOM_LEFT, kStepW, -12);
  updateRange();
  updateGroundButtons();

  // The full-screen blinds/lights menu is built last so it sits on top of the
  // radar and panel; it starts hidden and is toggled by the opener button.
  buildControlsMenu(screen);

  lv_timer_create(tick, 250, nullptr);
  lv_timer_create(sweepTick, kSweepFrameMs, nullptr);
  lv_timer_create(busyTick, 80, nullptr);
}

void setHome(double lat, double lon, int radiusNm) {
  std::lock_guard<std::mutex> g(s_inMutex);
  s_inLat = lat;
  s_inLon = lon;
  s_inRadius = radiusNm;
  s_inHomeDirty = true;
}

void setGround(Ground mode) {
  std::lock_guard<std::mutex> g(s_inMutex);
  s_inGround = mode;
}

void onGroundChosen(void (*cb)(Ground mode)) { s_groundChosen = cb; }

void setBrightness(int percent) {
  applyBrightness(percent);
  if (percent < 5) percent = 5;
  if (percent > 100) percent = 100;
  s_brightness = percent;
  if (s_brightLabel != nullptr) lv_label_set_text_fmt(s_brightLabel, "%d%%", percent);
}

void onBrightnessChosen(void (*cb)(int percent)) { s_brightChosen = cb; }

void onResetChosen(void (*cb)()) { s_resetChosen = cb; }

void setCoast(bool on) {
  std::lock_guard<std::mutex> g(s_inMutex);
  s_inCoast = on;
}

void onCoastChosen(void (*cb)(bool on)) { s_coastChosen = cb; }

void onRangeChosen(void (*cb)(int nm)) { s_rangeChosen = cb; }

void setSweep(bool on) {
  std::lock_guard<std::mutex> g(s_inMutex);
  s_inSweep = on;
}

void onSweepChosen(void (*cb)(bool on)) { s_sweepChosen = cb; }

void setUnits(bool metric) {
  std::lock_guard<std::mutex> g(s_inMutex);
  s_inMetric = metric;  // the tick rebuilds the header, which names the units
}

void onUnitsChosen(void (*cb)(bool metric)) { s_unitsChosen = cb; }

void setNet(Net net, const std::string& message) {
  std::lock_guard<std::mutex> g(s_inMutex);
  s_inNet = net;
  s_inMessage = message;
}

void setBusy(bool busy) {
  std::lock_guard<std::mutex> g(s_inMutex);
  s_inBusy = busy;
}

void setAddress(const std::string& host, const std::string& ip) {
  std::lock_guard<std::mutex> g(s_inMutex);
  s_inHost = host;
  s_inIp = ip;
}

void refreshGlyphs() {
  std::lock_guard<std::mutex> g(s_inMutex);
  s_inGlyphGen = glyphs::generation();
}

}  // namespace ui
