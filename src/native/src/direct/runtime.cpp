#include "mcrtx/direct/runtime.hpp"
#include "mcrtx/direct/thread_affinity.hpp"
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <fstream>
#include <iomanip>
#include <utility>
#include "mcrtx/lifecycle/perf_log.hpp"
#include "mcrtx/core/runtime_config.hpp"
#if defined(__APPLE__)
#include <dispatch/dispatch.h>
#endif

namespace mcrtx::direct {
namespace {
template<class T> T handle(std::uint64_t id) { return reinterpret_cast<T>(std::uintptr_t(id)); }
template<class T> T function(remixapi_HMODULE library, const char *name, bool required = true) {
#if defined(_WIN32)
  auto result = reinterpret_cast<T>(GetProcAddress(library, name));
#else
  auto result = reinterpret_cast<T>(dlsym(library, name));
#endif
  if (!result && required) throw std::runtime_error(std::string("Missing native extension: ") + name);
  return result;
}
#if defined(_WIN32)
// OpenRemix's Windows StartupInfo takes a host window or none: its own is
// "Remix Shell" at 1280x720. Name and size the one this thread just made.
void adoptWindow(unsigned width, unsigned height) {
  struct Request { unsigned width, height; } request{width, height};
  EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM parameter) -> BOOL {
    if (GetWindow(window, GW_OWNER) || !IsWindowVisible(window)) return TRUE;
    const auto &request = *reinterpret_cast<const Request *>(parameter);
    SetWindowTextW(window, L"BetaRT");
    RECT frame = {0, 0, LONG(request.width), LONG(request.height)};
    if (AdjustWindowRectEx(&frame, DWORD(GetWindowLongPtrW(window, GWL_STYLE)), FALSE,
                           DWORD(GetWindowLongPtrW(window, GWL_EXSTYLE))))
      SetWindowPos(window, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    return FALSE;
  }, reinterpret_cast<LPARAM>(&request));
}
#endif
std::filesystem::path texturePath(std::uint64_t texture) {
  std::ostringstream stream;
  stream << "0x" << std::hex << texture;
  return stream.str();
}
// Water (terrain material class 2) as a translucent body, as main's terrain
// water and garrys-mod-rtx-remixed's: Fresnel reflection at water's refractive
// index and, behind the surface, its colour to the power of the depth over the
// measurement distance.
constexpr std::uint64_t kWaterMaterialId = 1 + 2;
// The colour is what the measurement distance of water leaves of white light,
// and OpenRemix lights the rest as a surface of that colour (pathtrace.comp
// thickSheet): it is also the colour of deep water in the sun, so a pale one
// is white water. A dark blue over a long distance: a pool is clear, a lake's
// bed is blue and the sea is the colour.
constexpr remixapi_Float3D kWaterTransmittance = {0.02f, 0.08f, 0.22f};
constexpr float kWaterMeasurementDistance = 10.f, kWaterRefractiveIndex = 1.333f;
// Under water the view fogs as vanilla's does (exponential, density 0.1 per
// block, dark blue): the surface's clear colour keeps blue whole and would
// barely haze. Luminance passing falls to about 28% over 10 blocks, red and
// green first, so distance fades into blue; what is absorbed becomes this
// colour lit by the sky (OpenRemix's camera medium), dark at night.
constexpr remixapi_Float3D kUnderwaterTransmittance = {0.1f, 0.3f, 0.55f};
constexpr float kUnderwaterMeasurementDistance = 10.f;
}

Runtime &Runtime::instance() { static Runtime runtime; return runtime; }
Runtime::~Runtime() { stop(); perf::shutdown(); }
void Runtime::check(remixapi_ErrorCode error) {
  if (error != REMIXAPI_ERROR_CODE_SUCCESS)
    throw std::runtime_error("Remix API failed: " + std::to_string(unsigned(error)));
}
void Runtime::setError(const std::string &error) {
  std::lock_guard lock(m_mutex);
  m_error = error;
}
std::string Runtime::error() const { std::lock_guard lock(m_mutex); return m_error; }

bool Runtime::start(const std::filesystem::path &library, unsigned width, unsigned height) {
  if (!width || !height || width > 16384 || height > 16384) return false;
  stop();
  m_mailbox.reset();
  m_terrain.clear();
  m_stop = false;
  m_ready = false;
  m_presented = m_fresh = 0;
  m_lastSequence = m_pendingSequence = 0;
  m_grabRequested = m_grabApplied = m_debugVisible = false;
  m_origin = {}; m_floatingOrigin = {}; m_view = {}; m_projection = {};
  m_retainedOrigin = {};
  m_observedPresentations = 0;
  m_asyncPresentation = false;
  m_fireSections = 0;
  m_lastFog = {};
  m_skyPreset = nullptr;
  {
    std::lock_guard lock(m_mutex);
    m_error.clear();
    m_window = {};
    m_metrics = {};
  }
#if defined(__APPLE__)
  // macOS windows belong to the main thread. Java runs off the first thread
  // (scripts-macos/launch.py), which stays in Cocoa's run loop and so serves
  // the main queue; the worker waits there while the renderer runs on it.
  m_worker = std::thread([this, library, width, height] {
    struct Start { Runtime *runtime; std::filesystem::path library; unsigned width, height; } start{this, library, width, height};
    dispatch_sync_f(dispatch_get_main_queue(), &start, [](void *context) {
      auto &start = *static_cast<Start *>(context);
      start.runtime->run(start.library, start.width, start.height);
    });
  });
#else
  m_worker = std::thread(&Runtime::run, this, library, width, height);
#endif
  std::unique_lock lock(m_mutex);
  m_started.wait(lock, [&] { return m_ready; });
  return m_running;
}

void Runtime::stop() {
  m_stop = true;
  m_mailbox.stop();
  if (m_worker.joinable()) m_worker.join();
  m_running = false;
}

bool Runtime::submit(Bytes resources, Bytes frame) {
  if (!m_running) return false;
  try {
    validatePacket(resources, true);
    validatePacket(frame, false);
    return m_mailbox.publish(std::move(resources), std::move(frame));
  } catch (const std::exception &exception) {
    setError(exception.what());
    return false;
  }
}

std::array<std::uint64_t, 4> Runtime::counts() const {
  return {m_mailbox.published(), m_fresh.load(), m_presented.load(), m_mailbox.replaced()};
}

void Runtime::handAdjust(const float h[7]) {
  const float d = 3.14159265f / 180, y = h[3] * d, p = h[4] * d, r = h[5] * d;
  const float cy = std::cos(y), sy = std::sin(y), cp = std::cos(p), sp = std::sin(p), cr = std::cos(r), sr = std::sin(r);
  // Ry * Rx * Rz, scaled, columns.
  const float rotation[3][3] = {{cy * cr + sy * sp * sr, cp * sr, -sy * cr + cy * sp * sr},
                                {-cy * sr + sy * sp * cr, cp * cr, sy * sr + cy * sp * cr},
                                {sy * cp, -sp, cy * cp}};
  for (int c = 0; c < 3; ++c) {
    for (int row = 0; row < 3; ++row) m_handAdjust[c][row] = rotation[c][row] * h[6];
    m_handAdjust[c][3] = 0;
  }
  m_handAdjust[3][0] = h[0]; m_handAdjust[3][1] = h[1]; m_handAdjust[3][2] = h[2]; m_handAdjust[3][3] = 1;
  m_handScale = h[6];
}

bool Runtime::control(unsigned operation, int value, float x, float y, std::string text) {
  std::lock_guard lock(m_mutex);
  if (!m_running || m_controls.size() >= 1024 || !std::isfinite(x) || !std::isfinite(y)) return false;
  if (operation < 1 || operation > 12) return false;
  m_controls.push_back([this, operation, value, x, y, text = std::move(text)] {
    switch (operation) {
    case 1: m_grabRequested = value != 0; break;
    case 2: check(m_api.SetFullscreen(value != 0)); break;
    case 3: check(m_textInput(value != 0)); break;
    case 4: check(m_api.SetUIState((value < 0 ? m_api.GetUIState() == REMIXAPI_UI_STATE_NONE : value != 0)
      ? REMIXAPI_UI_STATE_ADVANCED : REMIXAPI_UI_STATE_NONE)); break;
    case 5: check(m_api.SetCursorPosition(x, y)); break;
    case 6: check(m_api.RequestPresentedScreenshot(text.c_str())); break;
    case 7: check(m_api.SetConfigVariable("rtx.native.vsync", value ? "True" : "False")); break;
    case 8: {
      // The settings menu's water body: "r,g,b,distance,index".
      float v[5];
      if (std::sscanf(text.c_str(), "%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4]) != 5 ||
          !std::all_of(v, v + 5, [](float f) { return std::isfinite(f) && f > 0; }) ||
          !std::all_of(v, v + 3, [](float f) { return f <= 1; }) || v[4] < 1 || v[4] > 4)
        break;
      m_waterColor = {v[0], v[1], v[2]};
      m_waterDistance = v[3];
      m_waterIndex = v[4];
      if (m_materials.count(kWaterMaterialId)) material(kWaterMaterialId);
      break;
    }
    case 9: {
      // The settings menu's OpenRemix setting: "key=value". One this runtime
      // lacks or refuses is reported, never fatal.
      const auto split = text.find('=');
      if (split == std::string::npos || split == 0) break;
      const auto key = text.substr(0, split), setting = text.substr(split + 1);
      const auto result = m_api.SetConfigVariable(key.c_str(), setting.c_str());
      if (result != REMIXAPI_ERROR_CODE_SUCCESS)
        std::fprintf(stderr, "[mcrtx] setting %s=%s refused by this runtime (%u)\n", key.c_str(), setting.c_str(), unsigned(result));
      break;
    }
    case 10: {
      // A player's held torch light (value: the entity): "x,y,z,r,g,b" about
      // the floating origin, or no text when it is put away. It is the next
      // frame's: applied when that frame is taken.
      std::array<float, 6> v {};
      const bool lit = std::sscanf(text.c_str(), "%f,%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6 &&
          std::all_of(v.begin(), v.end(), [](float f) { return std::isfinite(f); }) &&
          std::all_of(v.begin() + 3, v.end(), [](float f) { return f >= 0; });
      m_heldLightChanges[value] = {lit, v};
      m_quietControl = true;
      break;
    }
    case 11: {
      // The settings menu's VR: "x,y,z,yaw,pitch,roll,scale" for the hand (meters,
      // degrees), then "smooth,snap degrees,smooth degrees per second" for turning.
      float h[7], t[3], menu = 0;
      if (std::sscanf(text.c_str(), "%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f", &h[0], &h[1], &h[2], &h[3], &h[4], &h[5], &h[6],
                      &t[0], &t[1], &t[2], &menu) < 10 ||
          !std::all_of(h, h + 7, [](float f) { return std::isfinite(f); }) ||
          !std::all_of(t, t + 3, [](float f) { return std::isfinite(f); }))
        break;
      handAdjust(h);
      m_vr.setTurning(t[0] != 0, t[1], t[2]);
      m_vr.setMenu(menu != 0);
      m_quietControl = true;
      break;
    }
    case 12:
      // VR: a screen (a menu) is open (value), for the UI panel and its pointer.
      m_vr.setScreen(value != 0);
      break;
    case 13:
      // VR: a controller's buzz (value: 0 left, 1 right; x amplitude, y seconds).
      m_vr.haptic(value, x, y);
      m_quietControl = true;
      break;
    }
  });
  return true;
}

std::vector<std::uint32_t> Runtime::poll(unsigned maxEvents) {
  std::lock_guard lock(m_mutex);
  const auto count = std::min<std::size_t>({m_input.size(), maxEvents, 4096});
  std::vector<std::uint32_t> values(9 + count * 8);
  values[0] = m_metrics.logicalWidth; values[1] = m_metrics.logicalHeight;
  values[2] = m_metrics.drawableWidth; values[3] = m_metrics.drawableHeight;
  values[4] = m_window.focused; values[5] = m_window.closeRequested || (!m_running && m_ready);
  values[6] = m_window.minimized;
  values[7] = m_window.guiWantsKeyboard | (m_window.guiWantsMouse << 1) | (unsigned(m_debugVisible) << 2) |
              (unsigned(m_fireSections.load() > 0) << 3) | (unsigned(m_numos.load()) << 4);
  values[8] = static_cast<std::uint32_t>(count);
  for (std::size_t i = 0; i < count; ++i) {
    std::memcpy(values.data() + 9 + i * 8, &m_input.front(), 32);
    m_input.pop_front();
  }
  return values;
}

bool Runtime::events() {
  const bool debug = m_api.GetUIState() != REMIXAPI_UI_STATE_NONE;
  const bool grabbed = m_grabRequested && !debug;
  if (grabbed != m_grabApplied) {
    check(m_api.SetMouseGrabbed(grabbed));
    m_grabApplied = grabbed;
  }
  {
    std::lock_guard lock(m_mutex);
    if (debug != m_debugVisible) {
      m_input.clear();
      remixapi_InputEvent reset = {};
      reset.type = REMIXAPI_INPUT_RESET;
      m_input.push_back(reset);
      m_debugVisible = debug;
    }
  }
  check(m_api.PumpEvents());
  remixapi_WindowState state = {};
  remixapi_WindowMetrics metrics = {};
  check(m_api.GetWindowState(&state));
  check(m_getMetrics(&metrics));
  std::array<remixapi_InputEvent, 256> events;
  std::uint32_t count;
  bool changed = false;
  do {
    check(m_poll(events.data(), events.size(), &count));
    std::lock_guard lock(m_mutex);
    changed |= state.drawableWidth != m_window.drawableWidth || state.drawableHeight != m_window.drawableHeight ||
               state.minimized != m_window.minimized;
    m_window = state;
    m_metrics = metrics;
    for (unsigned i = 0; i < count; ++i) {
      if (m_input.size() >= 4096) {
        m_input.clear();
        remixapi_InputEvent reset = {};
        reset.type = REMIXAPI_INPUT_RESET;
        m_input.push_back(reset);
      }
      m_input.push_back(events[i]);
    }
  } while (count == events.size());
  return changed;
}

void Runtime::run(std::filesystem::path library, unsigned width, unsigned height) {
  try {
#if defined(_WIN32)
    // MCRTX_NATIVE_LOG=path: the runtime's log (SDL writes to the process's standard
    // error handle) and the VR module's in a file, for launchers that keep the console.
    if (const auto log = detail::readEnvironmentVariable("MCRTX_NATIVE_LOG"); !log.empty()) {
      HANDLE file = CreateFileA(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
      if (file != INVALID_HANDLE_VALUE) {
        // SDL writes its log to standard error only with a console attached (a
        // launcher such as Prism gives none): a hidden one, its error handle the file.
        if (!GetConsoleWindow() && AllocConsole())
          if (HWND console = GetConsoleWindow()) ShowWindow(console, SW_HIDE);
        SetStdHandle(STD_ERROR_HANDLE, file);
      }
    }
#endif
    // VR (MCRTX_VR=1, mcrtx-runtime.env): OpenRemix makes its XR session at startup
    // (REMIX_XR, which it reads from the process's environment when it starts).
    if (detail::isTruthyEnvValue(detail::readEnvironmentVariable("MCRTX_VR").c_str())) {
#if defined(_WIN32)
      SetEnvironmentVariableA("REMIX_XR", "1");
#else
      setenv("REMIX_XR", "1", 1);
#endif
    }
    detail::exportRuntimeEnvironment();
    const auto loadResult = remixapi_lib_loadRemixDllAndInitialize(library.c_str(), &m_api, &m_library);
#if !defined(_WIN32)
    if (loadResult == REMIXAPI_ERROR_CODE_LOAD_LIBRARY_FAILURE) {
      // The SDK helper leaves dlerror intact. Preserve the actual dependency or
      // symbol-version failure before another loader call can overwrite it.
      const char *reason = dlerror();
      throw std::runtime_error("Cannot load Remix library '" + library.string() + "': " +
                               (reason ? reason : "dynamic loader returned no details"));
    }
#endif
    check(loadResult);
    m_poll = function<PFN_remixapi_PollInputEvents>(m_library, "remixapi_PollInputEvents");
    m_getMetrics = function<PFN_remixapi_GetWindowMetrics>(m_library, "remixapi_GetWindowMetrics");
    m_textInput = function<PFN_remixapi_SetTextInputEnabled>(m_library, "remixapi_SetTextInputEnabled");
    m_presentCount = function<PFN_remixapi_GetPresentationCount>(m_library, "remixapi_GetPresentationCount");
    m_traceStats = function<PFN_remixapi_GetTracingStatisticsEXT>(m_library, "remixapi_GetTracingStatisticsEXT");
    m_denoiseStats = function<PFN_remixapi_GetDenoisingStatisticsEXT>(m_library, "remixapi_GetDenoisingStatisticsEXT");
#if MCRTX_HAS_SAMPLING_STATISTICS
    m_samplingStats = function<PFN_remixapi_GetSamplingStatisticsEXT>(m_library, "remixapi_GetSamplingStatisticsEXT", false);
#endif
#if MCRTX_HAS_LIGHTING_STATISTICS
    m_lightingStats = function<PFN_remixapi_GetLightingStatisticsEXT>(m_library, "remixapi_GetLightingStatisticsEXT", false);
#endif
#if MCRTX_HAS_LOCALLIGHT_STATISTICS
    m_localStats = function<PFN_remixapi_GetLocalLightStatisticsEXT>(m_library, "remixapi_GetLocalLightStatisticsEXT", false);
#endif
#if MCRTX_HAS_LOCALLIGHTGUIDING_STATISTICS
    m_localGuidingStats = function<PFN_remixapi_GetLocalLightGuidingStatisticsEXT>(m_library, "remixapi_GetLocalLightGuidingStatisticsEXT", false);
#endif
#if MCRTX_HAS_SHADOW_STATISTICS
    m_shadowStats = function<PFN_remixapi_GetShadowStatisticsEXT>(m_library, "remixapi_GetShadowStatisticsEXT", false);
#endif
#if MCRTX_HAS_SHARC_STATISTICS
    m_sharcStats = function<PFN_remixapi_GetSharcStatisticsEXT>(m_library, "remixapi_GetSharcStatisticsEXT", false);
#endif
    m_backendCaps = function<PFN_remixapi_GetBackendCapabilitiesEXT>(m_library, "remixapi_GetBackendCapabilitiesEXT", false);
#if MCRTX_HAS_DYNAMIC_TEXTURES
    m_updateTexture = function<PFN_remixapi_UpdateTextureEXT>(m_library, "remixapi_UpdateTextureEXT", false);
    m_updateUiTexture = function<PFN_remixapi_UpdateUITextureRegionEXT>(m_library, "remixapi_UpdateUITextureRegionEXT", false);
    if (detail::readEnvironmentVariable("MCRTX_DYNAMIC_TEXTURES") == "0") m_updateTexture = nullptr;
#endif
    {
      // Rain and snow are lit by the scene and fade into what they meet. The
      // same for particles is opt-in: it blends them, and darkens flames and
      // other particles vanilla draws at full brightness.
      const auto weather = detail::readEnvironmentVariable("MCRTX_PT_LIT_WEATHER");
      m_weatherSprites = weather.empty() || detail::isTruthyEnvValue(weather.c_str());
      m_particleSprites = detail::isTruthyEnvValue(detail::readEnvironmentVariable("MCRTX_PT_LIT_PARTICLES").c_str());
      m_spriteLit = false;
#if MCRTX_HAS_SPRITES
      const auto lit = function<PFN_remixapi_SpriteLitSupportedEXT>(m_library, "remixapi_SpriteLitSupportedEXT", false);
      m_spriteLit = lit && lit() == REMIXAPI_ERROR_CODE_SUCCESS;
#else
      m_weatherSprites = m_particleSprites = false;
#endif
    }
#if MCRTX_HAS_RETAINED_INSTANCES
    m_createRetained = function<PFN_remixapi_AddSceneInstancesEXT>(m_library, "remixapi_AddSceneInstancesEXT", false);
    m_updateRetained = function<PFN_remixapi_SetSceneInstanceEXT>(m_library, "remixapi_SetSceneInstanceEXT", false);
    m_updateRetainedMany = function<PFN_remixapi_ChangeSceneInstancesEXT>(m_library, "remixapi_ChangeSceneInstancesEXT", false);
    m_destroyRetained = function<PFN_remixapi_RemoveSceneInstancesEXT>(m_library, "remixapi_RemoveSceneInstancesEXT", false);
    m_drawRetained = function<PFN_remixapi_DrawSceneInstancesEXT>(m_library, "remixapi_DrawSceneInstancesEXT", false);
    // Chunks are registered once and replayed by the runtime; MCRTX_RETAINED_TERRAIN=0 keeps per-frame draws.
    const auto retained = detail::readEnvironmentVariable("MCRTX_RETAINED_TERRAIN");
    m_useRetained = m_createRetained && m_updateRetained && m_updateRetainedMany && m_destroyRetained && m_drawRetained &&
                    (retained.empty() || detail::isTruthyEnvValue(retained.c_str()));
    std::fprintf(stderr, "[mcrtx] terrain submission: %s\n", m_useRetained ? "retained instances" : "per-frame draws");
#else
    m_useRetained = false;
#endif
    remixapi_StartupInfo startup = {};
    startup.sType = REMIXAPI_STRUCT_TYPE_STARTUP_INFO;
#if !defined(_WIN32)
    startup.windowTitle = "BetaRT";
    startup.windowWidth = width;
    startup.windowHeight = height;
#endif
    check(m_api.Startup(&startup));
#if defined(_WIN32)
    adoptWindow(width, height);
#endif
    // With the runtime's XR session (rtx.native.xr.enable): the head and controllers.
    if (m_vr.start(m_library)) {
      // The view model at the hand: x,y,z (meters, grip axes), yaw,pitch,roll (degrees), scale.
      float h[7] = {0, 0, 0, -90, 0, 0, .5f};
      const auto text = detail::readEnvironmentVariable("MCRTX_VR_HAND");
      if (!text.empty())
        std::sscanf(text.c_str(), "%f,%f,%f,%f,%f,%f,%f", &h[0], &h[1], &h[2], &h[3], &h[4], &h[5], &h[6]);
      handAdjust(h);
    }
    const auto translucentWater = detail::readEnvironmentVariable("MCRTX_WATER_TRANSLUCENT");
    m_translucentWater = translucentWater.empty() || detail::isTruthyEnvValue(translucentWater.c_str());
    m_underwaterColor = kUnderwaterTransmittance;
    m_underwaterDistance = kUnderwaterMeasurementDistance;
    {
      const auto color = detail::readEnvironmentVariable("MCRTX_UNDERWATER_COLOR");
      float c[3];
      if (!color.empty() && std::sscanf(color.c_str(), "%f,%f,%f", &c[0], &c[1], &c[2]) == 3 &&
          std::all_of(c, c + 3, [](float v) { return v > 0 && v <= 1; }))
        m_underwaterColor = {c[0], c[1], c[2]};
      const auto distance = detail::readEnvironmentVariable("MCRTX_UNDERWATER_DISTANCE");
      const float d = distance.empty() ? 0 : std::strtof(distance.c_str(), nullptr);
      if (d > 0 && std::isfinite(d)) m_underwaterDistance = d;
    }
    // The client's settings menu sets these once it has started (control 8).
    m_waterColor = kWaterTransmittance;
    m_waterDistance = kWaterMeasurementDistance;
    m_waterIndex = kWaterRefractiveIndex;
    const auto vsync = detail::readEnvironmentVariable("MCRTX_VSYNC");
    if (!vsync.empty()) check(m_api.SetConfigVariable("rtx.native.vsync", detail::isTruthyEnvValue(vsync.c_str()) ? "True" : "False"));
    const auto backend = detail::readEnvironmentVariable("MCRTX_RENDER_BACKEND");
    if (!backend.empty()) {
      const auto result = m_api.SetConfigVariable("rtx.native.backend", backend.c_str());
      if (result == REMIXAPI_ERROR_CODE_FEATURE_UNAVAILABLE) std::fprintf(stderr, "Requested path tracing unavailable; using raster (see Remix capability log).\n");
      else check(result);
    }
    for (const auto &[environment, setting] : {std::pair{"MCRTX_PT_SAMPLES", "samples"},
        {"MCRTX_PT_UPSCALER", "upscaler"}, {"MCRTX_PT_DLSS_QUALITY", "dlssQuality"},
        {"MCRTX_PT_DLSS_RR", "dlssRayReconstruction"},
        {"MCRTX_PT_RESTIR_CANDIDATES", "restirCandidates"},
        {"MCRTX_PT_RESTIR_SPATIAL_SAMPLES", "restirSpatialSamples"},
        {"MCRTX_PT_RESTIR_TEMPORAL_HISTORY", "restirTemporalHistory"},
        {"MCRTX_PT_OPACITY_MICROMAPS", "opacityMicromaps"},
        {"MCRTX_PT_LOCAL_LIGHTS", "localLights"}, {"MCRTX_PT_LOCAL_SAMPLES", "localSamples"},
        {"MCRTX_PT_LOCAL_DIRECT_CLAMP", "localDirectClamp"},
        {"MCRTX_PT_INDIRECT_CLAMP", "indirectClamp"},
        {"MCRTX_PT_LOCAL_FIREFLY_FILTER", "localFireflyFilter"},
        {"MCRTX_PT_LOCAL_DENOISER", "localDenoiser"}, {"MCRTX_PT_LOCAL_INTENSITY", "localIntensity"},
        {"MCRTX_PT_SEPARATE_LOCAL_LIGHTING", "separateLocalLighting"},
        {"MCRTX_PT_LOCAL_RANGE", "localRange"}, {"MCRTX_PT_LOCAL_GUIDING", "localGuiding"},
        {"MCRTX_PT_SIGMA", "sigma"}, {"MCRTX_PT_SUN_DIAMETER", "sunAngularDiameter"},
        {"MCRTX_PT_SHADOW_DEBUG", "shadowDebug"}, {"MCRTX_PT_BOUNCES", "bounces"}, {"MCRTX_PT_ACCUMULATE", "accumulate"},
        {"MCRTX_PT_RUSSIAN_ROULETTE", "russianRoulette"},
        {"MCRTX_PT_ROULETTE_MIN_BOUNCES", "rouletteMinBounces"},
        {"MCRTX_PT_FORCE_REBUILD", "forceRebuild"}, {"MCRTX_PT_DENOISER", "denoiser"}, {"MCRTX_PT_TAA", "taa"}, {"MCRTX_PT_SHARC", "sharc"},
        {"MCRTX_PT_SHARC_DOWNSCALE", "sharcDownscale"}, {"MCRTX_PT_SHARC_SCALE", "sharcSceneScale"},
        {"MCRTX_PT_SHARC_CAPACITY_LOG2", "sharcCapacityLog2"}, {"MCRTX_PT_SHARC_DEBUG", "sharcDebug"},
        {"MCRTX_PT_SKY", "sky"}}) {
      auto value = detail::readEnvironmentVariable(environment);
      if (value.empty()) continue;
      // A setting this runtime has renamed or dropped, or a value it refuses,
      // is reported and skipped: it must not stop the renderer starting.
      const auto key = std::string("rtx.native.pathtrace.") + setting;
      const auto result = m_api.SetConfigVariable(key.c_str(), value.c_str());
      if (result != REMIXAPI_ERROR_CODE_SUCCESS)
        std::fprintf(stderr, "[mcrtx] %s=%s ignored: %s=%s refused by this runtime (%u)\n",
                     environment, value.c_str(), key.c_str(), value.c_str(), unsigned(result));
    }
    // Runtime features BetaRT enables by default. Unset, each is the host's
    // default (SetConfigDefaultEXT): a value the user saved in the runtime
    // menu's profile stays. Set (0 or 1), it applies at every launch over the
    // profile, as it does on a runtime without host defaults. Runtimes without
    // a setting keep their own default.
    const auto configDefault = function<PFN_remixapi_SetConfigDefaultEXT>(m_library, "remixapi_SetConfigDefaultEXT", false);
    for (const auto &[environment, key] : {std::pair{"MCRTX_ASYNC_PRESENT", "rtx.native.asyncPresent"},
        {"MCRTX_PERSISTENT_STATIC", "rtx.native.scene.persistentStatic"},
        {"MCRTX_PT_SHADOW_EARLY_OUT", "rtx.native.pathtrace.shadowEarlyOut"},
        {"MCRTX_PT_HARDWARE_FACE_CULLING", "rtx.native.pathtrace.hardwareFaceCulling"},
        // Torches as a game's point lights: no hard disc where one meets its wall.
        {"MCRTX_PT_SOFT_SPHERE_LIGHTS", "rtx.native.pathtrace.softSphereLights"}}) {
      const auto value = detail::readEnvironmentVariable(environment);
      const bool enabled = value.empty() || detail::isTruthyEnvValue(value.c_str());
      const auto result = value.empty() && configDefault ? configDefault(key, "1")
                                                         : m_api.SetConfigVariable(key, enabled ? "1" : "0");
      if (result != REMIXAPI_ERROR_CODE_SUCCESS)
        std::fprintf(stderr, "[mcrtx] %s unavailable in this runtime (%u)\n", key, unsigned(result));
    }
    {
      // Vanilla's fog. MCRTX_FOG: vanilla (the default: the game's own fog as a
      // raster game draws it, clear near, opaque at the view distance, the sky
      // untouched), glow (the same with the glow of lights, sun and sky in
      // it), volumetric (a traced medium) or off. Unset, the settings are the
      // host's defaults and a saved profile's stay; set, they apply over it.
      const auto fog = detail::readEnvironmentVariable("MCRTX_FOG");
      const bool glow = detail::equalsIgnoreCase(fog, "glow"), traced = detail::equalsIgnoreCase(fog, "volumetric");
      m_fog = fog.empty() || glow || traced || detail::equalsIgnoreCase(fog, "vanilla");
      if (m_fog) {
        const auto apply = [&](const char *key, const char *value) {
          const auto result = fog.empty() && configDefault ? configDefault(key, value) : m_api.SetConfigVariable(key, value);
          if (result != REMIXAPI_ERROR_CODE_SUCCESS)
            std::fprintf(stderr, "[mcrtx] %s unavailable in this runtime (%u)\n", key, unsigned(result));
        };
        apply("rtx.native.pathtrace.volumetrics", "1");
        apply("rtx.native.pathtrace.volumetricOverride", "0");
        apply("rtx.native.pathtrace.volumetricRaster", traced ? "0" : "1");
        if (!traced)
          for (const char *key : {"rtx.native.pathtrace.volumetricRasterGlowLights", "rtx.native.pathtrace.volumetricRasterGlowEmissive",
                                  "rtx.native.pathtrace.volumetricRasterGlowSun", "rtx.native.pathtrace.volumetricRasterGlowSky"})
            apply(key, glow ? "1" : "0");
        const auto brightness = detail::readEnvironmentVariable("MCRTX_FOG_BRIGHTNESS");
        if (!brightness.empty()) {
          const auto result = m_api.SetConfigVariable("rtx.native.pathtrace.volumetricRasterBrightness", brightness.c_str());
          if (result != REMIXAPI_ERROR_CODE_SUCCESS) std::fprintf(stderr, "[mcrtx] MCRTX_FOG_BRIGHTNESS refused (%u)\n", unsigned(result));
        }
      }
      std::fprintf(stderr, "[mcrtx] fog: %s\n", !m_fog ? "off" : traced ? "volumetric" : glow ? "vanilla with glow" : "vanilla");
    }
    m_numos = false;
    m_skyBuilt = false;
#if MCRTX_HAS_SKY
    {
      // MCRTX_SKY=numos: OpenRemix's physical sky and clouds in place of the
      // game's, at the game's time and weather. vanilla turns it off over a
      // saved profile; unset leaves the profile's choice (the menu's Sky tab),
      // which skyUpdate follows.
      m_skyTime = function<PFN_remixapi_SetSkyTimeEXT>(m_library, "remixapi_SetSkyTimeEXT", false);
      m_skyWeather = function<PFN_remixapi_SetSkyWeatherPresetEXT>(m_library, "remixapi_SetSkyWeatherPresetEXT", false);
      m_skyState = function<PFN_remixapi_GetSkyStateEXT>(m_library, "remixapi_GetSkyStateEXT", false);
      remixapi_SkyStateEXT built {};
      built.structSize = sizeof(built); built.version = 1;
      m_skyBuilt = m_skyTime && m_skyWeather && m_skyState && m_skyState(&built) == REMIXAPI_ERROR_CODE_SUCCESS && (built.flags & 1);
      // A block is a metre, and the world ends a few hundred of them away:
      // NUMOS's air at that scale leaves the horizon bare. A tenth of the scale
      // (MCRTX_SKY_HAZE_SCALE; the Sky tab's Haze world scale) hazes it.
      if (m_skyBuilt) {
        const auto haze = detail::readEnvironmentVariable("MCRTX_SKY_HAZE_SCALE");
        const auto result = haze.empty() && configDefault ? configDefault("rtx.atmosphere.hazeWorldScale", "0.1")
                                                          : m_api.SetConfigVariable("rtx.atmosphere.hazeWorldScale", haze.empty() ? "0.1" : haze.c_str());
        if (result != REMIXAPI_ERROR_CODE_SUCCESS)
          std::fprintf(stderr, "[mcrtx] sky haze scale refused by this runtime (%u)\n", unsigned(result));
      }
      const auto sky = detail::readEnvironmentVariable("MCRTX_SKY");
      if (detail::equalsIgnoreCase(sky, "numos")) {
        const bool enabled = m_skyBuilt && m_api.SetConfigVariable("rtx.native.sky.enabled", "1") == REMIXAPI_ERROR_CODE_SUCCESS;
        if (enabled) {
          for (const auto &[environment, key] : {std::pair{"MCRTX_SKY_NORTH", "rtx.atmosphere.northOffsetDegrees"},
                                                 {"MCRTX_SKY_RADIANCE", "rtx.native.sky.radianceScale"}}) {
            const auto value = detail::readEnvironmentVariable(environment);
            if (!value.empty() && m_api.SetConfigVariable(key, value.c_str()) != REMIXAPI_ERROR_CODE_SUCCESS)
              std::fprintf(stderr, "[mcrtx] %s refused by this runtime\n", environment);
          }
        }
        std::fprintf(stderr, "[mcrtx] sky: %s\n", enabled ? "NUMOS" : "NUMOS unavailable in this runtime; the game's sky");
      } else if (detail::equalsIgnoreCase(sky, "vanilla")) {
        m_api.SetConfigVariable("rtx.native.sky.enabled", "0");
      }
    }
#endif
    remixapi_LightInfoDistantEXT distant = {};
    distant.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_DISTANT_EXT;
    distant.angularDiameterDegrees = .533f;
    distant.direction = {-.423999f, -.847998f, -.317999f};
    remixapi_LightInfo daylight = {};
    daylight.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO; daylight.pNext = &distant;
    daylight.hash = 0x6fffffffffffffffull;
    check(m_api.CreateLight(&daylight, &m_daylight));
    events();
    // Apply after renderer startup so existing driver threads keep their policy.
    const auto affinity = setRenderThreadCpus(detail::readEnvironmentVariable("MCRTX_RENDER_CPUS"));
    if (!affinity.message.empty()) std::fprintf(stderr, "[mcrtx] %s\n", affinity.message.c_str());
    {
      std::lock_guard lock(m_mutex);
      m_running = true;
      m_ready = true;
    }
    m_started.notify_all();
    std::ofstream profile;
    const auto profilePath = detail::readEnvironmentVariable("MCRTX_PT_PROFILE");
    if (!profilePath.empty()) {
      profile.open(profilePath);
      profile << "time_ms,fresh,interval_ms,gpu_build_ms,gpu_trace_ms,upload_bytes,acceleration_bytes,blas_builds,blas_refits,compactions,static_builds,dynamic_builds,dynamic_refits,rebuild_reason,scene_generation,samples,accumulation,temporal_redraw,gpu_confidence_ms,gpu_nrd_ms,gpu_taa_ms,denoise_bytes,history_resets,denoiser,taa,rtxdi,sharc,emitters,gpu_light_prepare_ms,gpu_rtxdi_ms,gpu_sharc_update_ms,gpu_sharc_resolve_ms,lighting_bytes,cache_queries,cache_hits,cache_occupied,cache_resets,gpu_direct_nrd_ms,requested_sampler,sampler,requested_downscale,downscale,requested_indirect,indirect,lighting_width,lighting_height,light_candidates,sky,primary_shading_locations,transparent_records,unavailable_opaque,unavailable_transparent,gpu_candidates_ms,gpu_temporal_reuse_ms,gpu_spatial_reuse_ms,gpu_visibility_ms,gpu_reconstruction_ms,gpu_lightbvh_ms,lightbvh_builds,lightbvh_refits,sharc_sampled_queries,sharc_sampled_hits,sigma,gpu_sigma_ms,sigma_history_resets,sun_diameter_degrees,local_lights,local_active_lights,local_samples,local_nodes,local_tree_depth,local_bvh_builds,local_bvh_refits,local_bvh_cpu_ms,local_bvh_bytes,local_denoiser,gpu_local_nrd_ms,local_range,local_guiding,local_observed_samples,local_guided_samples,local_visible_samples,local_guiding_bytes,local_guiding_resets,submission_sequence,presentation_count\n";
    }
    auto lastPresent = std::chrono::steady_clock::now();
    auto profilePresent = lastPresent;
    while (!m_stop) {
      auto next = m_mailbox.take(std::chrono::milliseconds(8));
      if (m_stop) break;
      bool redraw = events();
      std::deque<std::function<void()>> controls;
      remixapi_WindowState state;
      {
        std::lock_guard lock(m_mutex);
        controls.swap(m_controls);
        state = m_window;
      }
      for (auto &command : controls) {
        // An unavailable optional control (e.g. screenshot format) does not stop gameplay.
        // A held light's is drawn with its frame, not on its own.
        m_quietControl = false;
        const struct Redraw { bool &redraw; const bool &quiet; ~Redraw() { redraw |= !quiet; } } drawn {redraw, m_quietControl};
        try { command(); } catch (const std::exception &error) {
          std::fprintf(stderr, "Optional Remix control failed: %s\n", error.what());
        }
      }
      if (state.closeRequested) break;
      if (next.frame) {
        for (const auto &resources : next.resources) { resourcePacket(resources); m_uploadBytes += resources.size(); }
        m_lastFrame = std::move(next.frame);
        m_pendingSequence = next.sequence;
        for (const auto &[entity, change] : m_heldLightChanges) {
          const auto &[lit, v] = change;
          if (lit && (m_heldLights.count(entity) || m_heldLights.size() < 64)) {
            auto &light = m_heldLights[entity];
            light.position = {v[0], v[1], v[2]};
            light.radiance = {v[3], v[4], v[5]};
            light.seen = false;
          } else if (const auto found = m_heldLights.find(entity); found != m_heldLights.end()) {
            if (found->second.handle) m_droppedHeldLights.push_back(found->second.handle);
            m_heldLights.erase(found);
          }
        }
        m_heldLightChanges.clear();
      }
      const bool terrainChanged = terrainPublish();
      const auto now = std::chrono::steady_clock::now();
      redraw |= m_api.GetUIState() != REMIXAPI_UI_STATE_NONE &&
        now - lastPresent >= std::chrono::microseconds(16667);
      remixapi_TracingStatisticsEXT tracing = {};
      tracing.structSize = sizeof(tracing);
      check(m_traceStats(&tracing));
      const bool accumulation = tracing.accumulationEnabled != 0;
      remixapi_DenoisingStatisticsEXT denoising = {};
      denoising.structSize = sizeof(denoising);
      check(m_denoiseStats(&denoising));
      bool lightingRedraw = false;
#if MCRTX_HAS_LIGHTING_STATISTICS
      remixapi_LightingStatisticsEXT illumination{};
      illumination.structSize = sizeof(illumination);
      bool lightingAvailable = m_lightingStats && m_lightingStats(&illumination) == REMIXAPI_ERROR_CODE_SUCCESS;
      lightingRedraw = lightingAvailable && illumination.redrawRequested;
#endif
#if MCRTX_HAS_SAMPLING_STATISTICS
      remixapi_SamplingStatisticsEXT sampling{};
      sampling.structSize = sizeof(sampling);
      bool samplingAvailable = m_samplingStats && m_samplingStats(&sampling) == REMIXAPI_ERROR_CODE_SUCCESS;
#endif
      const bool temporal = denoising.redrawRequested != 0 || lightingRedraw;
      if (state.minimized || !state.drawableWidth || !state.drawableHeight) continue;
      // VR redraws every headset frame: the head moves the camera (beginFrame paces it).
      if (m_lastFrame && (m_vr.active() || m_pendingSequence != m_lastSequence || terrainChanged || redraw || accumulation || tracing.redrawRequested || temporal)) {
        m_vr.beginFrame();        MCRTX_PERF_CPU_SCOPE(perf::Side::Native, "direct.frame");
        framePacket(*m_lastFrame);
        drawTerrain();
        check(m_api.DrawLightInstance(m_daylight));
        std::uint64_t before = 0, after = 0;
        check(m_presentCount(&before));
        // A count that advanced since the last Present returned means the runtime
        // presents asynchronously (rtx.native.asyncPresent): Present hands the frame
        // to its render thread and the count follows. There, success means handed off.
        m_asyncPresentation |= before != m_observedPresentations;
        check(m_api.Present(nullptr));
        check(m_presentCount(&after));
        m_observedPresentations = after;
        if (after == before && !m_asyncPresentation) continue;
        ++m_presented;
        const bool fresh = m_pendingSequence != m_lastSequence;
        if (fresh) {
          ++m_fresh;
          m_lastSequence = m_pendingSequence;
        }
        perf::recordCount(perf::Side::Native, "direct.fresh", fresh ? 1 : 0);
        perf::recordCount(perf::Side::Native, "direct.accumulationRedraw", !fresh && accumulation ? 1 : 0);
        check(m_traceStats(&tracing));
        check(m_denoiseStats(&denoising));
#if MCRTX_HAS_LIGHTING_STATISTICS
        lightingAvailable = m_lightingStats && m_lightingStats(&illumination) == REMIXAPI_ERROR_CODE_SUCCESS;
#endif
#if MCRTX_HAS_SAMPLING_STATISTICS
        samplingAvailable = m_samplingStats && m_samplingStats(&sampling) == REMIXAPI_ERROR_CODE_SUCCESS;
#endif
#if MCRTX_HAS_SHARC_STATISTICS
        remixapi_SharcStatisticsEXT cache{};
        cache.structSize = sizeof(cache);
        const bool cacheAvailable = m_sharcStats && m_sharcStats(&cache) == REMIXAPI_ERROR_CODE_SUCCESS;
#endif
        perf::recordCount(perf::Side::Native, "direct.temporalRedraw", !fresh && temporal ? 1 : 0);
        perf::recordCount(perf::Side::Native, "trace.samples", tracing.samplesPerPixel);
        perf::recordCount(perf::Side::Native, "trace.accumulation", tracing.accumulationCount);
        perf::recordCount(perf::Side::Native, "trace.generation", tracing.sceneGeneration);
        perf::recordCount(perf::Side::Native, "trace.blasBuilds", tracing.blasBuilds);
        perf::recordCount(perf::Side::Native, "trace.blasRefits", tracing.blasRefits);
        perf::recordCount(perf::Side::Native, "trace.compactions", tracing.blasCompactions);
        perf::recordCount(perf::Side::Native, "trace.staticBuilds", tracing.staticTlasBuilds);
        perf::recordCount(perf::Side::Native, "trace.dynamicBuilds", tracing.dynamicTlasBuilds);
        perf::recordCount(perf::Side::Native, "trace.dynamicRefits", tracing.dynamicTlasRefits);
        perf::recordCount(perf::Side::Native, "trace.rebuildReason", tracing.dynamicRebuildReason);
        perf::recordCount(perf::Side::Native, "trace.accelerationBytes", tracing.accelerationBytes);
        perf::recordCount(perf::Side::Native, "trace.gpuBuildUs", std::uint64_t(tracing.gpuBuildMilliseconds*1000));
        perf::recordCount(perf::Side::Native, "trace.gpuTraceUs", std::uint64_t(tracing.gpuTraceMilliseconds*1000));
        const auto completed = std::chrono::steady_clock::now();
        if (profile.is_open()) {
          const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
          profile << stamp << ',' << fresh << ',' << std::fixed << std::setprecision(6)
            << std::chrono::duration<double, std::milli>(completed-profilePresent).count() << ','
            << tracing.gpuBuildMilliseconds << ',' << tracing.gpuTraceMilliseconds << ',' << m_uploadBytes << ','
            << tracing.accelerationBytes << ',' << tracing.blasBuilds << ',' << tracing.blasRefits << ',' << tracing.blasCompactions << ','
            << tracing.staticTlasBuilds << ',' << tracing.dynamicTlasBuilds << ',' << tracing.dynamicTlasRefits << ','
            << tracing.dynamicRebuildReason << ',' << tracing.sceneGeneration << ',' << tracing.samplesPerPixel << ',' << tracing.accumulationCount << ',' << (!fresh && temporal ? 1 : 0) << ',' << denoising.gpuConfidenceMilliseconds << ',' << denoising.gpuDenoiseMilliseconds << ',' << denoising.gpuTaaMilliseconds << ',' << denoising.memoryBytes << ',' << denoising.historyResets << ',' << denoising.activeDenoiser << ',' << denoising.activeTaa;
#if MCRTX_HAS_LIGHTING_STATISTICS
          if (lightingAvailable) {
            profile << ',' << illumination.activeRtxdi << ',' << illumination.activeSharc << ',' << illumination.emitterCount << ',' << illumination.gpuLightPrepareMilliseconds << ',' << illumination.gpuRtxdiMilliseconds << ',' << illumination.gpuSharcUpdateMilliseconds << ',' << illumination.gpuSharcResolveMilliseconds << ',' << illumination.memoryBytes << ',' << illumination.cacheQueries << ',' << illumination.cacheHits << ',' << illumination.cacheOccupied << ',' << illumination.cacheResets << ',' << illumination.gpuDirectDenoiseMilliseconds;
          } else
#endif
#if MCRTX_HAS_SHARC_STATISTICS
          if (cacheAvailable) {
            // Keep unsupported systems and full-ray counters explicitly unavailable.
            // This SDK's query diagnostics sample pixels; report those separately.
            profile << ",unavailable," << cache.active << ",unavailable,unavailable,unavailable,";
            if (cache.gpuTimingsAvailable) profile << cache.gpuUpdateMilliseconds << ',' << cache.gpuResolveMilliseconds;
            else profile << "unavailable,unavailable";
            profile << ',' << cache.memoryBytes << ",unavailable,unavailable," << cache.occupiedEntries << ',' << cache.resets << ",unavailable";
          } else
#endif
          {
            for (unsigned i = 0; i < 13; ++i) profile << ",unavailable";
          }
#if MCRTX_HAS_SAMPLING_STATISTICS
          if (samplingAvailable) {
            profile << ',' << sampling.requestedSampler << ',' << sampling.activeSampler << ',' << sampling.requestedDownscale << ',' << sampling.activeDownscale
            << ',' << sampling.requestedIndirect << ',' << sampling.activeIndirect << ',' << sampling.lightingWidth << ',' << sampling.lightingHeight
            << ',' << sampling.lightCandidates << ',' << sampling.skyEnabled << ',' << sampling.primaryShadingLocations << ',' << sampling.transparentRecords
            << ',' << sampling.unavailableOpaque << ',' << sampling.unavailableTransparent << ',' << sampling.gpuCandidatesMilliseconds
            << ',' << sampling.gpuTemporalReuseMilliseconds << ',' << sampling.gpuSpatialReuseMilliseconds << ',' << sampling.gpuVisibilityMilliseconds
            << ',' << sampling.gpuReconstructionMilliseconds << ',' << sampling.gpuLightBvhMilliseconds << ',' << sampling.lightBvhBuilds << ',' << sampling.lightBvhRefits;
          } else
#endif
          {
            for (unsigned i = 0; i < 22; ++i) profile << ",unavailable";
          }
#if MCRTX_HAS_SHARC_STATISTICS
          if (cacheAvailable) profile << ',' << cache.queryAttempts << ',' << cache.queryHits;
          else
#endif
          profile << ",unavailable,unavailable";
#if MCRTX_HAS_SHADOW_STATISTICS
          remixapi_ShadowStatisticsEXT shadow{};
          shadow.structSize = sizeof(shadow);
          if (m_shadowStats && m_shadowStats(&shadow) == REMIXAPI_ERROR_CODE_SUCCESS) {
            profile << ',' << shadow.active << ',';
            if (shadow.gpuTimingsAvailable) profile << shadow.gpuSigmaMilliseconds;
            else profile << "unavailable";
            profile << ',' << shadow.historyResets << ',' << shadow.sunAngularDiameterDegrees;
          } else
#endif
          profile << ",unavailable,unavailable,unavailable,unavailable";
#if MCRTX_HAS_LOCALLIGHT_STATISTICS
          remixapi_LocalLightStatisticsEXT local{};
          local.structSize = sizeof(local);
          if (m_localStats && m_localStats(&local) == REMIXAPI_ERROR_CODE_SUCCESS) {
            profile << ',' << local.lightCount << ',' << local.activeLights << ',' << local.samples << ',' << local.nodeCount
                    << ',' << local.treeDepth << ',' << local.builds << ',' << local.refits << ',' << local.cpuUpdateMilliseconds
                    << ',' << local.memoryBytes << ',' << local.denoiserActive << ',';
            if (local.gpuTimingsAvailable) profile << local.gpuDenoiseMilliseconds;
            else profile << "unavailable";
          } else
#endif
          for (unsigned i = 0; i < 11; ++i) profile << ",unavailable";
#if MCRTX_HAS_LOCALLIGHTGUIDING_STATISTICS
          remixapi_LocalLightGuidingStatisticsEXT guiding{};
          guiding.structSize = sizeof(guiding);
          if (m_localGuidingStats && m_localGuidingStats(&guiding) == REMIXAPI_ERROR_CODE_SUCCESS) {
            profile << ',' << guiding.influenceRange << ',' << guiding.active << ',' << guiding.sampledQueries
                    << ',' << guiding.sampledGuided << ',' << guiding.sampledVisible << ',' << guiding.memoryBytes
                    << ',' << guiding.historyResets;
          } else
#endif
          for (unsigned i = 0; i < 7; ++i) profile << ",unavailable";
          profile << ',' << m_lastSequence << ',' << after << '\n';
        }
        profilePresent = completed; m_uploadBytes = 0;
        perf::onFramePresented();
        lastPresent = now;
      }
    }
  } catch (const std::exception &exception) {
    setError(exception.what());
  } catch (...) {
    setError("Native renderer failed");
  }
  m_running = false;
  m_mailbox.stop();
  m_terrain.clear();
  m_vr.stop();
  if (m_library) remixapi_lib_shutdownAndUnloadRemixDll(&m_api, m_library);
  m_library = nullptr;
  m_api = {};
  m_materials.clear();
  m_dynamicTextures.clear();
  m_chunks.clear();
  m_fireSections = 0;
  m_torchLights.clear();
  m_heldLights.clear();
  m_heldLightChanges.clear();
  m_droppedHeldLights.clear();
  m_lastFrame.reset();
  {
    std::lock_guard lock(m_mutex);
    m_controls.clear();
    m_input.clear();
    m_ready = true;
    m_window.closeRequested = true;
  }
  m_started.notify_all();
}

void Runtime::material(std::uint64_t id) {
  const auto &source = m_materials.at(id);
  const auto path = texturePath(source.texture);
  remixapi_MaterialInfoOpaqueEXT opaque = {};
  opaque.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
  opaque.albedoConstant = {1, 1, 1};
  opaque.opacityConstant = 1;
  opaque.roughnessConstant = 1;
  opaque.metallicConstant = 0;
  const auto &normalPath=source.pbr[0], &roughnessPath=source.pbr[1];
  const auto &metallicPath=source.pbr[2], &authoredEmissionPath=source.pbr[3];
  opaque.roughnessTexture=roughnessPath.empty()?nullptr:roughnessPath.c_str();
  opaque.metallicTexture=metallicPath.empty()?nullptr:metallicPath.c_str();
  opaque.alphaTestType = 7;
  opaque.useDrawCallAlphaState = 1;
  remixapi_MaterialInfo info = {};
  info.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
  info.hash = id;
  info.pNext = &opaque;
  // Reserved terrain material IDs encode block, intrinsic light level and
  // material class. Torches already have stable sphere lights; only suppress
  // their generated area lights, keeping authored/procedural visible emission.
  constexpr std::uint64_t terrainMaterialBase = 0x6000000000000000ull;
  const auto block = id >= terrainMaterialBase && id < terrainMaterialBase + 256 * 16 * 8
      ? (id - terrainMaterialBase) / (16 * 8) : 0;
  remixapi_MaterialInfoEmissionEXT emission{};
  emission.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_EMISSION_EXT;
  emission.suppressLightGeneration = 1;
  if (block == 50 || block == 76) opaque.pNext = &emission;
  info.albedoTexture = source.texture ? path.c_str() : nullptr;
  info.normalTexture=normalPath.empty()?nullptr:normalPath.c_str();
  const auto emissionPath=texturePath(source.emissionTexture);
  info.emissiveTexture=!authoredEmissionPath.empty()?authoredEmissionPath.c_str():source.emissionTexture?emissionPath.c_str():nullptr;
  info.emissiveColorConstant={source.emission[0],source.emission[1],source.emission[2]};
  info.emissiveIntensity=1;
  info.filterMode = source.filter;
  info.wrapModeU = source.wrapU;
  info.wrapModeV = source.wrapV;
  // Water: the body's colour instead of the texture (the surface reflects and
  // refracts; its normal map, the animated frame Java uploads, ripples both).
  remixapi_MaterialInfoTranslucentEXT translucent = {};
  if (id == kWaterMaterialId && m_translucentWater) {
    translucent.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_TRANSLUCENT_EXT;
    translucent.refractiveIndex = m_waterIndex;
    translucent.transmittanceColor = m_waterColor;
    translucent.transmittanceMeasurementDistance = m_waterDistance;
    info.pNext = &translucent;
    info.albedoTexture = nullptr;
  }
  remixapi_MaterialHandle result;
  check(m_api.CreateMaterial(&info, &result));
}

void Runtime::createTexture(std::uint64_t id, const remixapi_TextureInfo &source, bool dynamic) {
  auto info = source;
  bool inPlace = false;
#if MCRTX_HAS_DYNAMIC_TEXTURES
  remixapi_TextureInfoDynamicEXT dynamicInfo = {};
  dynamicInfo.sType = REMIXAPI_STRUCT_TYPE_TEXTURE_DYNAMIC_EXT;
  dynamicInfo.dynamic = 1;
  if (dynamic && m_updateTexture) { info.pNext = &dynamicInfo; inPlace = true; }
#endif
  if (dynamic) m_dynamicTextures[id] = {info.width, info.height, info.format, inPlace};
  else m_dynamicTextures.erase(id);
  remixapi_TextureHandle result;
  check(m_api.CreateTexture(&info, &result));
  check(m_api.RegisterUITexture(id, info.width, info.height, info.format, info.data, info.dataSize));
  // A texture under a hash again is a new one: its materials name it afresh.
  const auto path = texturePath(id);
  for (const auto &[materialId, material_] : m_materials) {
    if (material_.texture == id || material_.emissionTexture == id || material_.pbr[0] == path) material(materialId);
  }
}

void Runtime::skyUpdate(float angle, float rain, float thunder) {
#if MCRTX_HAS_SKY
  if (!m_skyBuilt) return;
  // Whether it rendered last frame: on from MCRTX_SKY or the runtime menu.
  remixapi_SkyStateEXT state {};
  state.structSize = sizeof(state); state.version = 1;
  const bool active = m_skyState(&state) == REMIXAPI_ERROR_CODE_SUCCESS && (state.flags & 2);
  if (active != m_numos.load()) {
    m_numos = active;
    m_skyPreset = nullptr;
    if (active) {
      // The sun overhead at noon, as Minecraft's; +Y up.
      m_api.SetConfigVariable("rtx.atmosphere.latitudeDegrees", "0");
      m_api.SetConfigVariable("rtx.native.pathtrace.volumetricUpAxis", "1");
    }
  }
  if (!active) return;
  // Minecraft's celestial angle is 0 at noon; the sky's clock is stopped at it.
  remixapi_SkyTimeEXT time {};
  time.structSize = sizeof(time); time.version = 1;
  time.timeOfDayHours = std::fmod(angle * 24.f + 12.f, 24.f);
  m_skyTime(&time);
  const char *preset = thunder > .2f ? "Storm" : rain > .2f ? "Overcast" : "PartlyCloudy";
  if (preset != m_skyPreset) {
    m_skyWeather(preset, m_skyPreset ? 5.f : 0.f, rain);
    m_skyPreset = preset;
  }
#else
  (void)angle; (void)rain; (void)thunder;
#endif
}

void Runtime::resourcePacket(const Bytes &bytes) {
  MCRTX_PERF_SCOPE(perf::Side::Native, "direct.resources");
  perf::recordCount(perf::Side::Native, "direct.resourceBytes", bytes.size());
  if (bytes.empty()) return;
  Reader stream(bytes);
  stream.header();
  while (stream.remaining()) {
    const auto op = static_cast<Op>(stream.read<std::uint32_t>());
    auto data = stream.slice(stream.read<std::uint32_t>());
    const auto id = data.read<std::uint64_t>();
    switch (op) {
    case Op::Texture:
    case Op::LinearTexture:
    case Op::DynamicTexture: {
      remixapi_TextureInfo info = {};
      info.sType = REMIXAPI_STRUCT_TYPE_TEXTURE_INFO;
      info.hash = id;
      info.width = data.read<std::uint32_t>();
      info.height = data.read<std::uint32_t>();
      info.depth = info.mipLevels = 1;
      const bool dynamic = op == Op::DynamicTexture;
      const bool linear = dynamic ? (data.read<std::uint32_t>() & 1) != 0 : op == Op::LinearTexture;
      info.format = linear ? REMIXAPI_FORMAT_R8G8B8A8_UNORM : REMIXAPI_FORMAT_R8G8B8A8_SRGB;
      info.data = data.data();
      info.dataSize = data.remaining();
      createTexture(id, info, dynamic);
      break;
    }
    case Op::UpdateTexture: {
      const auto x = data.read<std::uint32_t>(), y = data.read<std::uint32_t>();
      const auto width = data.read<std::uint32_t>(), height = data.read<std::uint32_t>();
      const auto found = m_dynamicTextures.find(id);
      if (found == m_dynamicTextures.end() || x > found->second.width || y > found->second.height ||
          width > found->second.width - x || height > found->second.height - y)
        throw std::invalid_argument("Update of a texture that was not created dynamic");
      const auto &texture = found->second;
#if MCRTX_HAS_DYNAMIC_TEXTURES
      if (texture.dynamic) {
        check(m_updateTexture(handle<remixapi_TextureHandle>(id), x, y, width, height, texture.format, data.data(), width * 4));
        if (m_updateUiTexture) check(m_updateUiTexture(id, x, y, width, height, texture.format, data.data(), width * 4));
        break;
      }
#endif
      // A runtime without in-place updates: a whole image replaces the texture.
      if (x || y || width != texture.width || height != texture.height)
        throw std::invalid_argument("Partial texture update without runtime support");
      remixapi_TextureInfo info = {};
      info.sType = REMIXAPI_STRUCT_TYPE_TEXTURE_INFO;
      info.hash = id; info.width = width; info.height = height;
      info.depth = info.mipLevels = 1;
      info.format = texture.format;
      info.data = data.data(); info.dataSize = data.remaining();
      createTexture(id, info, true);
      break;
    }
    case Op::Material: {
      Material value;
      value.texture = data.read<std::uint64_t>();
      value.filter = data.read<std::uint32_t>();
      value.wrapU = data.read<std::uint32_t>();
      value.wrapV = data.read<std::uint32_t>();
      value.emissionTexture=data.read<std::uint64_t>();
      for(auto &component:value.emission)component=data.read<float>();
      for(auto &map:value.pbr) {
        const auto text=data.text();
        map=std::filesystem::path(std::u8string(text.begin(),text.end()));
      }
      m_materials[id] = value;
      material(id);
      break;
    }
    case Op::Mesh: {
      remixapi_MeshInfoSurfaceTriangles surface = {};
      surface.material = handle<remixapi_MaterialHandle>(data.read<std::uint64_t>());
      surface.vertices_count = data.read<std::uint32_t>();
      surface.indices_count = data.read<std::uint32_t>();
      std::vector<remixapi_HardcodedVertex> vertices(surface.vertices_count);
      std::vector<std::uint32_t> indices(surface.indices_count);
      for (auto &vertex : vertices) {
        for (float &position : vertex.position) position = data.read<float>();
        vertex.texcoord[0] = data.read<float>(); vertex.texcoord[1] = data.read<float>();
        vertex.color = data.read<std::uint32_t>();
        // The streamed xyz/uv/color format has no authored normals. Leave the
        // zero normal so Remix derives each triangle's geometric normal. An
        // invented +Y normal makes vertical faces change lighting at the
        // camera horizon when the renderer rejects backfacing shading normals.
      }
      for (auto &index : indices) index = data.read<std::uint32_t>();
      surface.vertices_values = vertices.data(); surface.indices_values = indices.data();
      remixapi_MeshInfo info = {};
      info.sType = REMIXAPI_STRUCT_TYPE_MESH_INFO;
      info.hash = id; info.surfaces_count = 1; info.surfaces_values = &surface;
      remixapi_MeshHandle result;
      check(m_api.CreateMesh(&info, &result));
      break;
    }
    case Op::DestroyTexture:
      check(m_api.DestroyTexture(handle<remixapi_TextureHandle>(id)));
      check(m_api.FreeUITexture(id));
      m_dynamicTextures.erase(id);
      break;
    case Op::DestroyMaterial:
      check(m_api.DestroyMaterial(handle<remixapi_MaterialHandle>(id)));
      m_materials.erase(id);
      break;
    case Op::DestroyMesh: check(m_api.DestroyMesh(handle<remixapi_MeshHandle>(id))); break;
    default: throw std::invalid_argument("Unexpected resource opcode");
    }
  }
}

void Runtime::framePacket(const Bytes &bytes) {
  perf::recordCount(perf::Side::Native, "direct.frameBytes", bytes.size());
  Reader stream(bytes);
  stream.header();
  check(m_api.SubmitUIDrawList(nullptr));
  remixapi_InstanceRasterStateEXT rasterState = {};
  rasterState.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_RASTER_STATE_EXT;
  bool hasRasterState = false;
  while (stream.remaining()) {
    const auto op = static_cast<Op>(stream.read<std::uint32_t>());
    auto data = stream.slice(stream.read<std::uint32_t>());
    switch (op) {
    case Op::Camera: {
      remixapi_CameraInfo info = {};
      info.sType = REMIXAPI_STRUCT_TYPE_CAMERA_INFO;
      info.type = static_cast<remixapi_CameraType>(data.read<std::uint32_t>());
      for (auto &column : info.view) for (float &v : column) v = data.read<float>();
      for (auto &column : info.projection) for (float &v : column) v = data.read<float>();
      if (info.type == REMIXAPI_CAMERA_TYPE_WORLD) std::memcpy(m_projection.data(), info.projection, sizeof(info.projection));
      if (info.type == REMIXAPI_CAMERA_TYPE_VIEW_MODEL) std::memcpy(m_viewModelView, info.view, sizeof(info.view));
      remixapi_CameraTemporalEXT temporal = {};
      temporal.sType = REMIXAPI_STRUCT_TYPE_CAMERA_TEMPORAL_EXT;
      temporal.worldEpoch = data.read<std::uint64_t>();
      temporal.historyResetEpoch = data.read<std::uint64_t>();
      remixapi_CameraEnvironmentEXT environment{};
      environment.sType=REMIXAPI_STRUCT_TYPE_CAMERA_ENVIRONMENT_EXT;
      environment.enabled=data.read<std::uint32_t>();
      environment.radiance={data.read<float>(),data.read<float>(),data.read<float>()};
      remixapi_LightInfoDistantEXT sun{};
      sun.sType=REMIXAPI_STRUCT_TYPE_LIGHT_INFO_DISTANT_EXT;
      sun.angularDiameterDegrees=.533f;
      sun.direction={data.read<float>(),data.read<float>(),data.read<float>()};
      remixapi_LightInfo sunlight{};
      sunlight.sType=REMIXAPI_STRUCT_TYPE_LIGHT_INFO;sunlight.pNext=&sun;
      sunlight.hash=0x6fffffffffffffffull;
      sunlight.radiance={data.read<float>(),data.read<float>(),data.read<float>()};
      if(!environment.enabled)sunlight.radiance={};
#if MCRTX_HAS_CAMERA_MEDIUM
      remixapi_CameraMediumEXT medium{};
      medium.sType=REMIXAPI_STRUCT_TYPE_CAMERA_MEDIUM_EXT;
      medium.inside=m_cameraInWater&&m_translucentWater;
      medium.transmittanceColor=m_underwaterColor;
      medium.transmittanceMeasurementDistance=m_underwaterDistance;
      environment.pNext=&medium;
#endif
      if(info.type==REMIXAPI_CAMERA_TYPE_WORLD) {
        temporal.pNext=&environment;
        check(m_api.UpdateLightDefinition(m_daylight,&sunlight));
      }
      info.pNext = &temporal;
      // VR: the world camera at the head; the sky turns with it.
      float game[4][4] = {};
      std::memcpy(game, info.view, sizeof(game));
      if (m_vr.active() && (info.type == REMIXAPI_CAMERA_TYPE_WORLD || info.type == REMIXAPI_CAMERA_TYPE_SKY))
        m_vr.composeView(info.view, info.type == REMIXAPI_CAMERA_TYPE_WORLD);
      check(m_api.SetupCamera(&info));
      if (m_vr.active() && info.type == REMIXAPI_CAMERA_TYPE_SKY) {
        m_skyInfo = info;
        m_skyTemporal = temporal;
        m_skyTemporal.pNext = nullptr;
        m_skyPending = true;
      }
      if (m_vr.active() && info.type == REMIXAPI_CAMERA_TYPE_WORLD && m_skyPending) {
        // The vanilla sky is drawn with the game camera's rotation G already applied
        // (its camera is the identity): the head's view H then takes H * G^T, so the
        // sky stays put in the world as the head turns.
        float head[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
        m_vr.composeView(head, false);
        for (int c = 0; c < 3; ++c)
          for (int r = 0; r < 3; ++r) {
            float sum = 0;
            for (int k = 0; k < 3; ++k) sum += head[k][r] * game[k][c];
            m_skyInfo.view[c][r] = sum;
          }
        for (int i = 0; i < 3; ++i) m_skyInfo.view[3][i] = m_skyInfo.view[i][3] = 0;
        m_skyInfo.view[3][3] = 1;
        m_skyInfo.pNext = &m_skyTemporal;
        check(m_api.SetupCamera(&m_skyInfo));
        m_skyPending = false;
      }
      break;
    }
    case Op::Medium:
      m_cameraInWater = data.read<std::uint32_t>() != 0;
      break;
    case Op::Atmosphere: {
      remixapi_FogInfo fog {};
      fog.sType = REMIXAPI_STRUCT_TYPE_FOG_INFO;
      fog.mode = data.read<std::uint32_t>();
      fog.color = {data.read<float>(), data.read<float>(), data.read<float>()};
      const float start = data.read<float>();
      fog.end = data.read<float>(); fog.density = data.read<float>();
      if (fog.mode == 3) fog.scale = 1 / (fog.end - start);
      const float angle = data.read<float>(), rain = data.read<float>(), thunder = data.read<float>();
      // Water has its own medium (CameraMediumEXT): no second fog under it.
      skyUpdate(angle, rain, thunder);
      // The NUMOS sky has its own air: the game's fog colour is not its horizon's.
      if (!m_fog || m_numos.load() || (m_cameraInWater && m_translucentWater)) { fog = {}; fog.sType = REMIXAPI_STRUCT_TYPE_FOG_INFO; }
      if (m_api.SetFogState && std::memcmp(&fog, &m_lastFog, sizeof(fog)) != 0) {
        const auto result = m_api.SetFogState(&fog);
        if (result != REMIXAPI_ERROR_CODE_SUCCESS && m_fog) {
          std::fprintf(stderr, "[mcrtx] fog refused by this runtime (%u)\n", unsigned(result));
          m_fog = false;
        }
        m_lastFog = fog;
      }
      break;
    }
    case Op::Draw: {
      remixapi_InstanceInfo info = {};
      info.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
      info.mesh = handle<remixapi_MeshHandle>(data.read<std::uint64_t>());
      remixapi_InstanceIdentityEXT identity = {};
      identity.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_IDENTITY_EXT;
      identity.instanceId = data.read<std::uint64_t>();
      identity.classification = data.read<std::uint32_t>(); identity.rasterVisible = data.read<std::uint32_t>();
      identity.pNext = hasRasterState ? &rasterState : nullptr;
      for (auto &row : info.transform.matrix) for (float &v : row) v = data.read<float>();
      info.categoryFlags = data.read<std::uint32_t>();
      info.doubleSided = data.read<std::uint32_t>();
      // VR: the view model (the hand and what it holds) in the world at the right
      // controller's grip: vanilla's hold point in front of the eye (where it puts a
      // held item, 0.56 right, 0.52 down, 0.72 ahead) at the grip, its animations
      // (swing, equip) about it. A world instance from then on.
      float hand[4][4];
      // The left arm (DirectGameClient.vrLeftHand): drawn in the left grip's space.
      constexpr uint32_t leftHand = 1u << 30;
      if (info.categoryFlags & leftHand) {
        info.categoryFlags &= ~leftHand;
        if (m_vr.active() && m_vr.hand(0, hand)) {
          float model[4][4] = {};
          for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
              model[c][r] = r < 3 ? info.transform.matrix[r][c] * (c < 3 ? m_handScale : 1.f) : (c == 3 ? 1.f : 0.f);
          for (int c = 0; c < 3; ++c) model[3][c] *= m_handScale;
          for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) {
              float sum = 0;
              for (int k = 0; k < 4; ++k) sum += hand[k][r] * model[c][k];
              info.transform.matrix[r][c] = sum;
            }
          info.categoryFlags &= ~uint32_t(REMIXAPI_INSTANCE_CATEGORY_BIT_VIEW_MODEL);
        }
      } else if (m_vr.active() && (info.categoryFlags & REMIXAPI_INSTANCE_CATEGORY_BIT_VIEW_MODEL) && m_vr.hand(1, hand)) {
        float model[4][4] = {}, anchored[4][4] = {}, viewed[4][4] = {}, world[4][4] = {};
        for (int c = 0; c < 4; ++c)
          for (int r = 0; r < 4; ++r) model[c][r] = r < 3 ? info.transform.matrix[r][c] : (c == 3 ? 1.f : 0.f);
        const auto multiply = [](const float a[4][4], const float b[4][4], float out[4][4]) {
          for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) {
              float sum = 0;
              for (int k = 0; k < 4; ++k) sum += a[k][r] * b[c][k];
              out[c][r] = sum;
            }
        };
        const float anchor[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {-.56f, .52f, .72f, 1}};
        float adjusted[4][4] = {};
        multiply(m_viewModelView, model, viewed);
        multiply(anchor, viewed, anchored);
        multiply(m_handAdjust, anchored, adjusted);
        multiply(hand, adjusted, world);
        for (int r = 0; r < 3; ++r)
          for (int c = 0; c < 4; ++c) info.transform.matrix[r][c] = world[c][r];
        info.categoryFlags &= ~uint32_t(REMIXAPI_INSTANCE_CATEGORY_BIT_VIEW_MODEL);
      }
      // A mirroring transform (vanilla's held blocks and tools: a negative scale)
      // turns a one-sided mesh's outside into back faces, which rays pass: its
      // unlit inside showed. Both sides then.
      {
        const auto &m = info.transform.matrix;
        const float det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                          m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                          m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
        if (det < 0) info.doubleSided = 1;
      }
      remixapi_InstanceInfoBlendEXT blend = {};
      blend.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_BLEND_EXT;
      blend.pNext = &identity;
      blend.tFactor = data.read<std::uint32_t>();
      blend.alphaTestCompareOp = data.read<std::uint32_t>();
      blend.alphaTestReferenceValue = data.read<std::uint32_t>();
      blend.alphaTestEnabled = blend.alphaTestCompareOp != 7;
      blend.alphaBlendEnabled = data.read<std::uint32_t>();
      blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = data.read<std::uint32_t>();
      blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = data.read<std::uint32_t>();
      const bool vertexColor = data.read<std::uint32_t>() != 0;
      blend.textureColorArg1Source = blend.textureAlphaArg1Source = 1; // texture
      blend.textureColorArg2Source = blend.textureAlphaArg2Source = vertexColor ? 2 : 3;
      blend.textureColorOperation = blend.textureAlphaOperation = 3; // modulation
      const auto spriteClass = data.read<std::uint32_t>();
#if MCRTX_HAS_SPRITES
      remixapi_InstanceInfoSpriteEXT sprite = {};
      if ((spriteClass == 2 && m_weatherSprites) || (spriteClass == 1 && m_particleSprites)) {
        sprite.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_SPRITE_EXT;
        sprite.flags = REMIXAPI_SPRITE_SOFT_DEPTH_EXT | (m_spriteLit ? REMIXAPI_SPRITE_LIT_EXT : 0u);
        sprite.softDistance = spriteClass == 1 ? .25f : .5f; // blocks
        if (!blend.alphaBlendEnabled) { // The extension applies to blended draws; vanilla's particles are alpha-tested.
          blend.alphaBlendEnabled = 1;
          blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = 6;
          blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = 7;
        }
        sprite.pNext = identity.pNext; identity.pNext = &sprite;
      }
#else
      (void)spriteClass;
#endif
      info.pNext = &blend;
      check(m_api.DrawInstance(&info));
      break;
    }
    case Op::Ui: {
      remixapi_UIDrawList info = {};
      info.sType = REMIXAPI_STRUCT_TYPE_UI_DRAW_LIST;
      info.displayWidth = data.read<std::uint32_t>(); info.displayHeight = data.read<std::uint32_t>();
      info.vertexCount = data.read<std::uint32_t>(); info.indexCount = data.read<std::uint32_t>();
      info.commandCount = data.read<std::uint32_t>();
      std::vector<remixapi_UIVertex> vertices(info.vertexCount);
      std::vector<std::uint32_t> indices(info.indexCount);
      std::vector<remixapi_UIDrawCommand> commands(info.commandCount);
      for (auto &vertex : vertices) {
        vertex.x = data.read<float>(); vertex.y = data.read<float>(); vertex.z = data.read<float>();
        vertex.u = data.read<float>(); vertex.v = data.read<float>(); vertex.color = data.read<std::uint32_t>();
      }
      for (auto &index : indices) index = data.read<std::uint32_t>();
      for (auto &cmd : commands) {
        cmd.textureId = data.read<std::uint64_t>(); cmd.indexCount = data.read<std::uint32_t>();
        cmd.indexOffset = data.read<std::uint32_t>(); cmd.vertexOffset = data.read<std::int32_t>();
        cmd.flags = data.read<std::uint32_t>();
      }
      m_vr.setCanvas(info.displayWidth, info.displayHeight);
      // VR: the pointer's cursor where it meets the panel (a white square in a black one).
      if (float u, v; m_vr.pointer(u, v)) {
        const float x = u * float(info.displayWidth), y = v * float(info.displayHeight);
        const float size = std::max(4.f, float(info.displayHeight) / 120);
        const auto square = [&](float half, std::uint32_t color) {
          const std::uint32_t first = std::uint32_t(vertices.size()), at = std::uint32_t(indices.size());
          for (const auto &[dx, dy] : {std::pair{-1.f, -1.f}, {1.f, -1.f}, {1.f, 1.f}, {-1.f, 1.f}}) {
            remixapi_UIVertex vertex{};
            vertex.x = x + dx * half; vertex.y = y + dy * half; vertex.color = color;
            vertices.push_back(vertex);
          }
          for (std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(first + i);
          remixapi_UIDrawCommand command{};
          command.indexCount = 6; command.indexOffset = at;
          commands.push_back(command);
        };
        square(size, 0xff000000u);
        square(size * .6f, 0xffffffffu);
        info.vertexCount = std::uint32_t(vertices.size()); info.indexCount = std::uint32_t(indices.size());
        info.commandCount = std::uint32_t(commands.size());
      }
      info.pVertices = vertices.data(); info.pIndices = indices.data(); info.pCommands = commands.data();
      check(m_api.SubmitUIDrawList(&info));
      break;
    }
    case Op::TerrainView:
      for (auto &v : m_origin) v = data.read<double>();
      for (auto &v : m_floatingOrigin) v = data.read<double>();
      for (auto &v : m_view) v = data.read<float>();
      break;
    case Op::RasterState:
      rasterState.depthTest = data.read<std::uint32_t>();
      rasterState.depthWrite = data.read<std::uint32_t>();
      rasterState.depthCompare = data.read<std::uint32_t>();
      rasterState.disableColorWrites = data.read<std::uint32_t>();
      hasRasterState = true;
      break;
    default: throw std::invalid_argument("Unexpected frame opcode");
    }
  }
}

bool Runtime::terrainPublish() {
  m_terrain.pump(m_origin);
  bool changed = false;
  for (const auto &key : m_terrain.takeResidencyChanges()) {
    const auto found = m_chunks.find(key);
    if (found != m_chunks.end() && found->second.lifetime != m_terrain.lifetime(key)) {
#if MCRTX_HAS_RETAINED_INSTANCES
      releaseTerrain(found->second); // Before the meshes it names.
#endif
      for (const auto mesh : found->second.handles) if (mesh) check(m_api.DestroyMesh(mesh));
      if (found->second.fire) --m_fireSections;
      m_chunks.erase(found);
      changed = true;
    }
  }
  const auto started = std::chrono::steady_clock::now();
  std::size_t bytes = 0;
  for (unsigned count = 0; count < 4 && bytes < 8 * 1024 * 1024; ++count) {
    auto result = m_terrain.takeCompleted();
    if (!result) break;
    if (result->failed) { m_terrain.retry(std::move(result)); break; }
    TerrainMesh next;
    next.fire = result->fire;
    next.lifetime = result->inputs.lifetime;
    next.world = result->inputs.world;
    const auto previous = m_chunks.find(result->inputs.key);
    const bool sameLifetime = previous != m_chunks.end() && previous->second.lifetime == next.lifetime &&
                              previous->second.world == next.world;
    for (const auto& source : result->torches) {
      std::uint64_t id = 0;
      if (sameLifetime) {
        const auto& old = previous->second.torches;
        const auto found = std::lower_bound(old.begin(), old.end(), source.cell,
            [](const Torch& torch, std::uint32_t cell) { return torch.source.cell < cell; });
        if (found != old.end() && found->source.cell == source.cell) id = found->id;
      }
      next.torches.push_back({source, id ? id : m_nextTerrainId++});
    }
    std::array<bool, 2> reused = {};
    for (unsigned pass = 0; pass < 2; ++pass) {
      next.fingerprints[pass] = result->passes[pass].fingerprint;
      next.identities[pass] = previous != m_chunks.end() && previous->second.lifetime == next.lifetime && previous->second.world == next.world
        ? previous->second.identities[pass] : m_nextTerrainId++;
      if (previous != m_chunks.end() && previous->second.lifetime == next.lifetime &&
          previous->second.fingerprints[pass] == next.fingerprints[pass]) {
        next.handles[pass] = previous->second.handles[pass];
        reused[pass] = true;
        continue;
      }
      std::vector<remixapi_MeshInfoSurfaceTriangles> surfaces;
      for (const auto &source : result->passes[pass].surfacesToBuild) {
        if (source.indices.empty()) continue;
        // IDs 1..8 are diffuse classes; emissive variants are immutable per block/light level.
        const std::uint64_t materialId=source.emissionKey?0x6000000000000000ull+source.emissionKey*8+source.materialClass:1+source.materialClass;
        if (!m_materials.count(materialId)) {
          for (unsigned p = 0; p < 2; ++p) if (next.handles[p] && !reused[p]) check(m_api.DestroyMesh(next.handles[p]));
          m_terrain.retry(std::move(result));
          return changed;
        }
        remixapi_MeshInfoSurfaceTriangles surface = {};
        surface.vertices_values = source.vertices.data(); surface.vertices_count = source.vertices.size();
        surface.indices_values = source.indices.data(); surface.indices_count = source.indices.size();
        surface.material = handle<remixapi_MaterialHandle>(materialId);
        surfaces.push_back(surface);
      }
      next.fingerprints[pass] = result->passes[pass].fingerprint;
      if (surfaces.empty()) continue;
      remixapi_MeshInfo info = {};
      info.sType = REMIXAPI_STRUCT_TYPE_MESH_INFO;
      info.hash = m_nextTerrainId++;
      info.surfaces_values = surfaces.data(); info.surfaces_count = surfaces.size();
      check(m_api.CreateMesh(&info, &next.handles[pass]));
    }
    bytes += result->bytes; m_uploadBytes += result->bytes;
    bool committed = m_terrain.finish(*result, [&] {
      auto &previous = m_chunks[result->inputs.key];
      // A rebuilt section keeps its retained instances (and so its temporal
      // identity) exactly when it keeps its identities above.
      if (sameLifetime) {
        next.retained = std::exchange(previous.retained, {});
        next.retainedMeshes = previous.retainedMeshes;
        next.visible = previous.visible;
      }
      std::swap(previous, next);
    });
#if MCRTX_HAS_RETAINED_INSTANCES
    // Point retained instances at the new meshes, and retire the previous
    // section's own ones, before any mesh they name is destroyed.
    if (committed && m_useRetained) retainTerrain(result->inputs.key, m_chunks[result->inputs.key]);
    if (committed) releaseTerrain(next);
#endif
    // After the swap `next` is the section replaced (or a new key's empty one).
    if (committed) m_fireSections += int(m_chunks[result->inputs.key].fire) - int(next.fire);
    // Destroy discarded allocations or the previous committed section after swapping.
    for (unsigned p = 0; p < 2; ++p) if (next.handles[p] && !reused[p]) check(m_api.DestroyMesh(next.handles[p]));
    changed |= committed;
    if (std::chrono::steady_clock::now() - started > std::chrono::milliseconds(1)) break;
  }
  return changed;
}

remixapi_Transform Runtime::terrainTransform(const ChunkKey &key) const {
  remixapi_Transform transform = {};
  const double absolute[3] = {double(key.originX), double(key.originY), double(key.originZ)};
  for (unsigned row = 0; row < 3; ++row) {
    for (unsigned col = 0; col < 3; ++col) transform.matrix[row][col] = row == col ? 1.f : 0.f;
    transform.matrix[row][3] = float(absolute[row] - m_floatingOrigin[row]);
  }
  return transform;
}

void Runtime::terrainBlend(remixapi_InstanceInfoBlendEXT &blend, unsigned pass) {
  blend.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_BLEND_EXT;
  blend.alphaTestEnabled = 1; blend.alphaTestCompareOp = 4; blend.alphaTestReferenceValue = 1;
  blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = 6;
  blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = 7;
  blend.alphaBlendEnabled = pass != 0;
}

bool Runtime::rasterBackend() const {
  if (!m_backendCaps) return false;
  remixapi_BackendCapabilitiesEXT capabilities = {};
  capabilities.structSize = sizeof(capabilities);
  return m_backendCaps(&capabilities) == REMIXAPI_ERROR_CODE_SUCCESS && capabilities.activeBackend == 0;
}

#if MCRTX_HAS_RETAINED_INSTANCES
void Runtime::retainTerrain(const ChunkKey &key, TerrainMesh &chunk) {
  for (unsigned pass = 0; pass < 2; ++pass) {
    auto &handle = chunk.retained[pass];
    const auto mesh = chunk.handles[pass];
    if (!mesh) {
      if (handle) check(m_destroyRetained(&handle, 1));
      handle = 0;
      chunk.retainedMeshes[pass] = nullptr;
      continue;
    }
    if (handle && chunk.retainedMeshes[pass] == mesh) continue;
    // No InstanceIdentityEXT: the runtime classifies the chunk static and keeps
    // its temporal identity with the handle, across mesh replacements.
    remixapi_InstanceInfoBlendEXT blend = {};
    terrainBlend(blend, pass);
    remixapi_InstanceInfo info = {};
    info.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
    info.pNext = &blend;
    info.mesh = mesh;
    info.transform = terrainTransform(key);
    info.doubleSided = 1;
    if (handle) check(m_updateRetained(handle, &info)); // Keeps its visibility.
    else {
      check(m_createRetained(&info, 1, &handle));
      if (!chunk.visible) {
        remixapi_SceneInstanceChangeEXT hidden = {};
        hidden.instance = handle;
        hidden.fields = REMIXAPI_SCENE_INSTANCE_VISIBLE_EXT;
        check(m_updateRetainedMany(&hidden, 1));
      }
    }
    chunk.retainedMeshes[pass] = mesh;
  }
}

void Runtime::releaseTerrain(TerrainMesh &chunk) {
  std::uint64_t handles[2];
  unsigned count = 0;
  for (auto &handle : chunk.retained)
    if (handle) handles[count++] = std::exchange(handle, 0);
  chunk.retainedMeshes = {};
  if (count) check(m_destroyRetained(handles, count));
}
#endif

void Runtime::drawTerrain() {
  for (auto& [id, light] : m_torchLights) light.seen = false;
#if MCRTX_HAS_RETAINED_INSTANCES
  // Retained chunks: frustum culling hides raster-only terrain. Traced terrain
  // must stay resident, and raster skips traced draws while tracing anyway.
  const bool cullRetained = m_useRetained && rasterBackend();
  const bool shifted = m_useRetained && m_floatingOrigin != m_retainedOrigin;
  std::vector<remixapi_SceneInstanceChangeEXT> updates;
#endif
  for (auto &[key, chunk] : m_chunks) {
    // Submit all resident lights, independent of the raster frustum. API changes
    // happen only here, after terrainPublish has accepted a complete section.
    for (const auto& torch : chunk.torches) {
      auto& light = m_torchLights[torch.id];
      const std::array<float, 3> position = {
        float(double(key.originX) + torch.source.position[0] - m_floatingOrigin[0]),
        float(double(key.originY) + torch.source.position[1] - m_floatingOrigin[1]),
        float(double(key.originZ) + torch.source.position[2] - m_floatingOrigin[2])};
      if (!light.handle || light.position != position || light.radiance != torch.source.radiance || light.radius != torch.source.radius) {
        remixapi_LightInfoSphereEXT sphere{};
        sphere.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
        sphere.position = {position[0], position[1], position[2]};
        sphere.radius = torch.source.radius;
        // The light sits in the flame: the torch's own head does not shadow it,
        // and a light with a reach of its own (redstone) ends there.
        remixapi_LightInfoShadowClearanceEXT clearance{};
        clearance.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SHADOW_CLEARANCE_EXT;
        clearance.distance = torch.source.clearance;
        remixapi_LightInfoRangeEXT reach{};
        reach.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_RANGE_EXT;
        reach.range = torch.source.range;
        const void *chain = nullptr;
        if (reach.range > 0) { reach.pNext = chain; chain = &reach; }
        if (clearance.distance > 0) { clearance.pNext = chain; chain = &clearance; }
        sphere.pNext = const_cast<void *>(chain);
        remixapi_LightInfo info{};
        info.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
        info.pNext = &sphere;
        info.hash = torch.id;
        info.radiance = {torch.source.radiance[0], torch.source.radiance[1], torch.source.radiance[2]};
        if (light.handle) check(m_api.UpdateLightDefinition(light.handle, &info));
        else check(m_api.CreateLight(&info, &light.handle));
        light.position = position;
        light.radiance = torch.source.radiance;
        light.radius = torch.source.radius;
      }
      check(m_api.DrawLightInstance(light.handle));
      light.seen = true;
    }
    remixapi_InstanceInfo draw = {};
    draw.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
    const double position[3] = {key.originX - m_origin[0], key.originY - m_origin[1], key.originZ - m_origin[2]};
    for (unsigned row = 0; row < 3; ++row) {
      for (unsigned col = 0; col < 3; ++col) draw.transform.matrix[row][col] = m_view[col * 4 + row];
      draw.transform.matrix[row][3] = static_cast<float>(m_view[12 + row] +
        m_view[row] * position[0] + m_view[4 + row] * position[1] + m_view[8 + row] * position[2]);
    }
    unsigned outside = 63;
    for (unsigned corner = 0; corner < 8; ++corner) {
      float view[4] = {0, 0, 0, 1}, clip[4] = {};
      for (unsigned row = 0; row < 3; ++row) {
        view[row] = draw.transform.matrix[row][3];
        for (unsigned col = 0; col < 3; ++col)
          view[row] += draw.transform.matrix[row][col] * ((corner & (1u << col)) ? 16.5f : -.5f);
      }
      for (unsigned row = 0; row < 4; ++row)
        for (unsigned col = 0; col < 4; ++col) clip[row] += m_projection[col * 4 + row] * view[col];
      outside &= unsigned(clip[0] < -clip[3]) | unsigned(clip[0] > clip[3]) << 1 |
          unsigned(clip[1] < -clip[3]) << 2 | unsigned(clip[1] > clip[3]) << 3 |
          unsigned(clip[2] < 0) << 4 | unsigned(clip[2] > clip[3]) << 5;
    }
#if MCRTX_HAS_RETAINED_INSTANCES
    if (m_useRetained) {
      const bool visible = !cullRetained || !outside;
      const auto transform = terrainTransform(key);
      for (const auto handle : chunk.retained) {
        if (!handle) continue;
        remixapi_SceneInstanceChangeEXT update = {};
        update.instance = handle;
        if (shifted) {
          update.fields |= REMIXAPI_SCENE_INSTANCE_TRANSFORM_EXT;
          update.transform = transform;
        }
        if (visible != chunk.visible) {
          update.fields |= REMIXAPI_SCENE_INSTANCE_VISIBLE_EXT;
          update.visible = visible;
        }
        if (update.fields) updates.push_back(update);
      }
      chunk.visible = visible;
      continue;
    }
#endif
    // Residency supplies all traced terrain; visibility only controls raster draws.
    remixapi_InstanceIdentityEXT identity = {};
    identity.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_IDENTITY_EXT;
    identity.classification = REMIXAPI_INSTANCE_STATIC_EXT; identity.rasterVisible = !outside;
    draw.transform = terrainTransform(key);
    draw.doubleSided = 1;
    remixapi_InstanceInfoBlendEXT blend = {};
    draw.pNext = &blend;
    for (unsigned pass = 0; pass < 2; ++pass) {
      terrainBlend(blend, pass);
      blend.pNext = &identity;
      draw.mesh = chunk.handles[pass];
      identity.instanceId = chunk.identities[pass];
      if (draw.mesh) check(m_api.DrawInstance(&draw));
    }
  }
#if MCRTX_HAS_RETAINED_INSTANCES
  if (m_useRetained) {
    if (!updates.empty()) check(m_updateRetainedMany(updates.data(), std::uint32_t(updates.size())));
    m_retainedOrigin = m_floatingOrigin;
    check(m_drawRetained(nullptr));
  }
#endif
  for (auto it = m_torchLights.begin(); it != m_torchLights.end();) {
    if (!it->second.seen) {
      check(m_api.DestroyLight(it->second.handle));
      it = m_torchLights.erase(it);
    } else ++it;
  }
  for (const auto handle : m_droppedHeldLights) check(m_api.DestroyLight(handle));
  m_droppedHeldLights.clear();
  for (auto &[entity, light] : m_heldLights) {
    if (!light.seen) {
      remixapi_LightInfoSphereEXT sphere{};
      sphere.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
      sphere.position = {light.position[0], light.position[1], light.position[2]};
      sphere.radius = .1f;
      // The hand and the player's own body around it do not shadow it.
      remixapi_LightInfoShadowClearanceEXT clearance{};
      clearance.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SHADOW_CLEARANCE_EXT;
      clearance.distance = .6f;
      sphere.pNext = &clearance;
      remixapi_LightInfo info{};
      info.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
      info.pNext = &sphere;
      info.hash = 0x6800000000000000ull | std::uint32_t(entity);
      info.radiance = {light.radiance[0], light.radiance[1], light.radiance[2]};
      if (light.handle) check(m_api.UpdateLightDefinition(light.handle, &info));
      else check(m_api.CreateLight(&info, &light.handle));
      light.seen = true;
    }
    check(m_api.DrawLightInstance(light.handle));
  }
}
}
