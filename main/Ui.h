#pragma once
#include <string>

// Landscape 480x320: a round radar scope on the left 320x320 (the case hides the
// corners), and on the right a scrolling nearest-aircraft list (or the selected
// aircraft's details, or settings) above the clock, status, range +/- and the
// settings button.
// Tap a plane on the scope or a list row to select it; tap empty scope to zoom.
namespace ui {

enum class Net { Unprovisioned, Connecting, Online };
// Parked aircraft crowd airports: hide them, collapse each crowd into a count
// badge, or draw every one. Values match the "ground" setting.
enum class Ground { Hide = 0, Group = 1, Show = 2 };

void init(double homeLat, double homeLon, int radiusNm);
void setHome(double lat, double lon, int radiusNm);
// Rebuild the background after the coastline tables change.
void refreshCoast();
void setGround(Ground mode);
// Called on the UI task when the settings view changes the mode, so it can be saved.
void onGroundChosen(void (*cb)(Ground mode));
// The coastline on the scope; the "coast" setting.
void setCoast(bool on);
void onCoastChosen(void (*cb)(bool on));
// The range the user stepped to with + / -, in nm, to be saved as "radius_nm".
void onRangeChosen(void (*cb)(int nm));
// The decorative rotating sweep line; the "sweep" setting.
void setSweep(bool on);
void onSweepChosen(void (*cb)(bool on));
// The panel backlight, 1-100; the "brightness" setting. Set from the device's
// own settings view, which is the only way to change it without the web page.
void setBrightness(int percent);
void onBrightnessChosen(void (*cb)(int percent));
// Clear the stored network from the panel itself: the 7" boards have no BOOT key
// to hold, and the alternative is finding the web page on a phone the customer
// may no longer have paired. The UI asks for a second tap before calling this.
void onResetChosen(void (*cb)());
// Metric (m, km, km/h) or aviation units (ft, nm, kt); the "units" setting.
void setUnits(bool metric);
void onUnitsChosen(void (*cb)(bool metric));
// Thread-safe; applied on the next UI tick. A non-empty message is shown across
// the scope (provisioning, Wi-Fi reset).
void setNet(Net net, const std::string& message);
// A rotating arc beside the message, for a wait that has a known end: joining
// Wi-Fi, or a fetch that is in progress. Nothing else animates while it shows,
// so it is the only thing moving on the screen.
void setBusy(bool busy);
// The landmark set changed (a POST from the page): rebuild the scope background.
void refreshGlyphs();
// Where the settings page answers, once the station has a lease. Empty until
// then; the gear menu shows it, so it can be found from the screen itself.
void setAddress(const std::string& host, const std::string& ip);

}  // namespace ui
