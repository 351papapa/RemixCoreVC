#pragma once
#include <cstdint>
#include <cstddef>

// ============================================================
// CoronaBoard -- restore the city's 2DFX lamp coronas as world-space im3d
// billboards (or Remix API mesh instances), with a configurable distance band.
//
// Data source
// -----------
// The boards are driven by the city-lamp database that CityLights already builds
// from VCLodLights.dat. That list carries resolved world positions and does not
// depend on the Project2DFX (VCLodLights.asi) plugin being loaded.
//
// The older sprite-capture path (g_collected2DFX, fed by the CalcScreenCoors and
// RenderBufferedOneXLUSprite_Rotate_Aspect hooks) does NOT see these coronas:
// Project2DFX reads the camera view matrix itself and batches its own sprites
// through its own buffer, so neither hook fires for it. That path is kept for
// other 2DFX providers but is no longer the board source.
//
// Distance behaviour (default): bright far away, fading out as you approach.
//   <= NearFadeEnd              : fully invisible (close range is left to the
//                                 RTX light)
//   NearFadeEnd..NearFadeStart  : linear fade in, full brightness at NearFadeStart
//   NearFadeStart..FarFadeStart : full brightness
//   FarFadeStart..FarFadeEnd    : linear fade out to zero
//
// Config section: [CoronaBoard] in VCRTXRemix\RTXLights.ini
// ============================================================

namespace coronaboard {

enum class StarKind : uint32_t;
enum class VehicleBulb;

// Which producer a board came from, for diagnostics only. The three city light
// paths are independent and it matters to know which one is actually feeding the
// boards on a given install.
enum BoardSource {
    kSrcUnknown = 0,
    kSrcDatLamp,      // additional_coronas rows: the street lamps
    kSrcDatEntity,    // lamp entities found in the building/object pools
    kSrcBridgeTraffic,// traffic lamps via the Project2DFX bridge provider
    kSrcStockTraffic, // traffic lamps read from the provider's memory, read-only
    kSrcVehicleHead,
    kSrcVehicleTail,
    kSrcCount
};

// ---- lamp records from the city-lamp database ----
// Project2DFX inlines its own screen projection and batches its sprites, so the
// sprite-capture hooks never see its LOD coronas. CityLights already builds the
// authoritative lamp list from VCLodLights.dat (world positions, no dependency on
// the Project2DFX plugin), so the boards are driven from that instead.
struct LampRecord {
    float x, y, z;      // world position
    unsigned char r, g, b;
    unsigned char lit;  // 0 when the lamp is dark (wrong time window, traffic phase)
    unsigned char source; // BoardSource, diagnostics only
    StarKind starKind;
    uint64_t starId;
    float starRadius; // Unattenuated emitter radius in world units.
    // Group the lamp came from, e.g. "Streetlamp1" or "MTraffic1", or empty when
    // the producer has no such grouping. Checked against the Sections list.
    const char* section;
    // True when the same physical lamp is also supplied by the Project2DFX
    // provider (the DAT marks these with "# @2dfx"). Drawing both would double up.
    bool providerDuplicate;
};

// Called by CityLights for every lamp that survives its gates, once per frame,
// immediately before it emits the matching RTX light. Keeping the two in the same
// place is what guarantees a glow only appears where a light exists.
//
// This does the distance gate and the de-duplication itself, so producers only
// have to hand over what they emitted. Pushing the whole city (thousands of lamps,
// most beyond the far fade) would fill the fixed-size board list with lamps that
// can never be drawn and starve the ones that can.
void PushLampAt(float x, float y, float z,
    unsigned char r, unsigned char g, unsigned char b, bool lit,
    BoardSource source, StarKind starKind, uint64_t starId, float starRadius,
    const char* section = nullptr,
    bool providerDuplicate = false);

// Diagnostics: a producer calls this for every lamp row it skipped because the row
// is pointlight-derived. Reported in the diagnostic line so the filter is
// observable rather than silent -- a row that loses its glow otherwise just does
// not appear, with nothing to say why.
void NotePointlightSkipped();
// Active vehicle sources queue independently of the city-lamp reset; current frame only.
void PushVehicleFlare(unsigned long long identity, float x, float y, float z,
    float dx, float dy, float dz, float coneDegrees,
    float r, float g, float b, float alpha, VehicleBulb bulb, float starRadius);

// Call at the start of each frame, before the producer runs.
void BeginLamps();

// Maximum distance the board band can ever accept, i.e. MaxDist from the INI.
float BoardMaxDist();

// Called by the producer at the end of its frame. Reports the producer-side view
// of the list, so a count of zero in Render() can be told apart from "nothing was
// ever pushed".
void DiagProducerFrame();

// ---- diagnostics ----
// The sprite capture only works if the 2DFX module calls CalcScreenCoors before
// each sprite draw. These counters make an empty capture visible instead of
// silent; see the data-source note above.
void DiagSpriteCall(bool pendingCapture);

// Reports how Render() exited, once every few seconds. Call it from the frame
// handler independently of Render(), so a guard that returns early still shows up
// instead of leaving a silently empty frame.
void DiagRenderPath();

// Call once per frame (hooked into Events::drawingEvent).
// Performs its own camera culling and distance attenuation.
void Render(bool drawBoards);

// Whether the feature is enabled by config.
bool Enabled();
void CoreStatus(char* buffer, size_t capacity);

} // namespace coronaboard
