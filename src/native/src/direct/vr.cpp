#include "mcrtx/direct/vr.hpp"

#if MCRTX_HAS_XR
#include <remix/remix_xr_ext.h>
#include <openxr/openxr.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

// OpenXR structs are initialized by type, their other fields zeroed.
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace mcrtx::direct {
namespace {
using Quat = std::array<float, 4>; // x y z w
using Vec3 = std::array<float, 3>;

Quat conjugate(const Quat &q) { return {-q[0], -q[1], -q[2], q[3]}; }
Quat multiply(const Quat &a, const Quat &b) {
  return {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
          a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}
Quat normalized(Quat q) {
  const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  if (!(n > 1e-6f)) return {0, 0, 0, 1};
  for (float &v : q) v /= n;
  return q;
}
Vec3 rotate(const Quat &q, const Vec3 &v) {
  const Quat r = multiply(multiply(q, {v[0], v[1], v[2], 0}), conjugate(q));
  return {r[0], r[1], r[2]};
}
// A rotation of `angle` radians about +Y (OpenGL and OpenXR: up).
Quat yawQuat(float angle) { return {0, std::sin(angle / 2), 0, std::cos(angle / 2)}; }
float yawOf(const Quat &q) {
  const Vec3 forward = rotate(q, {0, 0, -1});
  return std::atan2(-forward[0], -forward[2]);
}

// Messages to stderr and, on Windows, to the process's standard error handle,
// which MCRTX_NATIVE_LOG points at a file (this library's C runtime keeps the console's).
void vrLog(const char *format, ...) {
  char text[512];
  va_list arguments;
  va_start(arguments, format);
  std::vsnprintf(text, sizeof(text), format, arguments);
  va_end(arguments);
  std::fprintf(stderr, "[mcrtx] VR: %s\n", text);
#if defined(_WIN32)
  if (HANDLE handle = GetStdHandle(STD_ERROR_HANDLE); handle && handle != INVALID_HANDLE_VALUE) {
    char line[560];
    const int length = std::snprintf(line, sizeof(line), "[mcrtx] VR: %s\r\n", text);
    DWORD written = 0;
    if (length > 0) WriteFile(handle, line, DWORD(std::min<int>(length, sizeof(line) - 1)), &written, nullptr);
  }
#endif
}

template<class T> T symbol(remixapi_HMODULE library, const char *name) {
#if defined(_WIN32)
  return reinterpret_cast<T>(reinterpret_cast<void *>(GetProcAddress(library, name)));
#else
  return reinterpret_cast<T>(dlsym(library, name));
#endif
}

typedef uint32_t(REMIXAPI_CALL *IsActive)(void);
typedef remixapi_ErrorCode(REMIXAPI_CALL *GetHandles)(remixapi_XrHandlesEXT *);
typedef remixapi_ErrorCode(REMIXAPI_CALL *ClaimSession)(uint32_t *);
typedef remixapi_ErrorCode(REMIXAPI_CALL *BeginFrame)(remixapi_XrFrameEXT *);
typedef remixapi_ErrorCode(REMIXAPI_CALL *SetUnits)(float);
typedef remixapi_ErrorCode(REMIXAPI_CALL *SetUiLayer)(const remixapi_XrUiLayerEXT *);
// A rotation of `angle` radians about +X.
Quat pitchQuat(float angle) { return {std::sin(angle / 2), 0, 0, std::cos(angle / 2)}; }
} // namespace

struct Vr::Impl {
  BeginFrame beginFrame = nullptr;
  SetUiLayer setUiLayer = nullptr;
  // The UI panel: mode, the screen, the canvas, and in front its place
  // (fixed when a screen opens).
  bool menuInFront = false, screenOpen = false, frontPlaced = false;
  int frontAway = 0; // frames the head has faced away from the placed panel
  float canvasAspect = 9.f / 16; // height / width
  Vec3 frontPosition{};
  Quat frontOrientation{0, 0, 0, 1};
  bool panelValid = false;
  Vec3 panelPosition{};
  Quat panelOrientation{0, 0, 0, 1};
  float panelWidth = 1;
  bool pointerValid = false;
  float pointerU = 0, pointerV = 0;
  remixapi_XrHandlesEXT handles{};
  XrInstance instance = XR_NULL_HANDLE;
  XrSession session = XR_NULL_HANDLE;
  XrSpace space = XR_NULL_HANDLE;
  PFN_xrGetInstanceProcAddr getProcAddr = nullptr;
#define XR_FUNCTIONS(X)                                                                                                \
  X(xrStringToPath)                                                                                                    \
  X(xrCreateActionSet)                                                                                                 \
  X(xrDestroyActionSet)                                                                                                \
  X(xrCreateAction)                                                                                                    \
  X(xrSuggestInteractionProfileBindings)                                                                               \
  X(xrAttachSessionActionSets)                                                                                         \
  X(xrCreateActionSpace)                                                                                               \
  X(xrDestroySpace)                                                                                                    \
  X(xrSyncActions)                                                                                                     \
  X(xrGetActionStateFloat)                                                                                             \
  X(xrGetActionStateBoolean)                                                                                           \
  X(xrGetActionStateVector2f)                                                                                          \
  X(xrLocateSpace)                                                                                                     \
  X(xrApplyHapticFeedback)
#define DECLARE(name) PFN_##name name = nullptr;
  XR_FUNCTIONS(DECLARE)
#undef DECLARE

  XrActionSet set = XR_NULL_HANDLE;
  XrAction aim = XR_NULL_HANDLE, stick = XR_NULL_HANDLE, trigger = XR_NULL_HANDLE, grip = XR_NULL_HANDLE;
  XrAction primary = XR_NULL_HANDLE, secondary = XR_NULL_HANDLE, stickClick = XR_NULL_HANDLE, menu = XR_NULL_HANDLE;
  std::array<XrPath, 2> hands{};       // /user/hand/left, right
  std::array<XrSpace, 2> aimSpaces{};  // in `space`
  XrAction gripPose = XR_NULL_HANDLE, haptic = XR_NULL_HANDLE;
  std::array<float, 2> hapticAmplitude{}, hapticSeconds{}; // pending (Vr::haptic), under Vr::m_mutex
  std::array<XrSpace, 2> gripSpaces{};
  // The hands' grips this frame (in `space`), and the eye of the last world camera.
  std::array<bool, 2> gripValid{};
  std::array<Vec3, 2> gripPosition{};
  std::array<Quat, 2> gripOrientation{};
  Vec3 eye{};

  bool active = false;
  // The head this frame (in `space`), and the yaw-only reference it is relative to.
  bool haveHead = false, haveReference = false;
  Vec3 headPosition{}, referencePosition{};
  Quat headOrientation{0, 0, 0, 1}, referenceOrientation{0, 0, 0, 1};
  // The body's yaw in the world (camera-to-world, about +Y, radians), taken
  // from Java's camera on the first frame, then turned by the right stick.
  bool haveBody = false;
  float bodyYaw = 0;
  bool turnArmed = true;
  bool smoothTurn = false;
  float snapAngle = 3.14159265f / 6, smoothSpeed = 2.0943951f; // radians, radians per second
  int64_t lastDisplayTime = 0;
  VrInput input;

  template<class F> bool load(const char *name, F &out) {
    out = nullptr;
    return getProcAddr(instance, name, reinterpret_cast<PFN_xrVoidFunction *>(&out)) == XR_SUCCESS && out;
  }
  XrPath path(const char *text) {
    XrPath result = XR_NULL_PATH;
    xrStringToPath(instance, text, &result);
    return result;
  }
  XrAction action(const char *name, const char *localized, XrActionType type) {
    XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO, nullptr};
    std::snprintf(info.actionName, sizeof(info.actionName), "%s", name);
    std::snprintf(info.localizedActionName, sizeof(info.localizedActionName), "%s", localized);
    info.actionType = type;
    info.countSubactionPaths = 2;
    info.subactionPaths = hands.data();
    XrAction result = XR_NULL_HANDLE;
    if (XR_FAILED(xrCreateAction(set, &info, &result)))
      vrLog("action %s could not be created", name);
    return result;
  }
  // Suggests one controller's bindings; a runtime without the profile refuses it alone.
  void suggest(const char *profile, const std::vector<std::pair<XrAction, const char *>> &bindings) {
    std::vector<XrActionSuggestedBinding> list;
    for (const auto &[a, binding] : bindings) {
      const XrPath p = path(binding);
      if (a && p != XR_NULL_PATH) list.push_back({a, p});
    }
    XrInteractionProfileSuggestedBinding info{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr};
    info.interactionProfile = path(profile);
    info.countSuggestedBindings = uint32_t(list.size());
    info.suggestedBindings = list.data();
    if (XR_FAILED(xrSuggestInteractionProfileBindings(instance, &info)))
      vrLog("bindings for %s refused", profile);
  }
  float floatState(XrAction a, int hand) {
    XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO, nullptr};
    get.action = a;
    get.subactionPath = hands[hand];
    XrActionStateFloat state{XR_TYPE_ACTION_STATE_FLOAT, nullptr};
    return a && XR_SUCCEEDED(xrGetActionStateFloat(session, &get, &state)) && state.isActive ? state.currentState : 0;
  }
  bool booleanState(XrAction a, int hand) {
    XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO, nullptr};
    get.action = a;
    get.subactionPath = hands[hand];
    XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN, nullptr};
    return a && XR_SUCCEEDED(xrGetActionStateBoolean(session, &get, &state)) && state.isActive && state.currentState;
  }
  std::array<float, 2> vectorState(XrAction a, int hand) {
    XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO, nullptr};
    get.action = a;
    get.subactionPath = hands[hand];
    XrActionStateVector2f state{XR_TYPE_ACTION_STATE_VECTOR2F, nullptr};
    if (!a || XR_FAILED(xrGetActionStateVector2f(session, &get, &state)) || !state.isActive) return {0, 0};
    return {state.currentState.x, state.currentState.y};
  }

  bool create() {
    getProcAddr = reinterpret_cast<PFN_xrGetInstanceProcAddr>(handles.getInstanceProcAddr);
    instance = reinterpret_cast<XrInstance>(handles.instance);
    session = reinterpret_cast<XrSession>(handles.session);
    space = reinterpret_cast<XrSpace>(handles.space);
    if (!getProcAddr || !instance || !session || !space) return false;
#define LOAD(name)                                                                                                     \
  if (!load(#name, name)) {                                                                                            \
    vrLog("%s missing", #name);                                                                                         \
    return false;                                                                                                      \
  }
    XR_FUNCTIONS(LOAD)
#undef LOAD
    hands = {path("/user/hand/left"), path("/user/hand/right")};
    XrActionSetCreateInfo setInfo{XR_TYPE_ACTION_SET_CREATE_INFO, nullptr};
    std::snprintf(setInfo.actionSetName, sizeof(setInfo.actionSetName), "betart");
    std::snprintf(setInfo.localizedActionSetName, sizeof(setInfo.localizedActionSetName), "BetaRT");
    if (XR_FAILED(xrCreateActionSet(instance, &setInfo, &set))) return false;
    aim = action("aim", "Aim", XR_ACTION_TYPE_POSE_INPUT);
    gripPose = action("grip_pose", "Hand", XR_ACTION_TYPE_POSE_INPUT);
    stick = action("stick", "Move and turn", XR_ACTION_TYPE_VECTOR2F_INPUT);
    trigger = action("trigger", "Attack and use", XR_ACTION_TYPE_FLOAT_INPUT);
    grip = action("grip", "Grip", XR_ACTION_TYPE_FLOAT_INPUT);
    primary = action("primary", "Jump and inventory", XR_ACTION_TYPE_BOOLEAN_INPUT);
    secondary = action("secondary", "Sneak and drop", XR_ACTION_TYPE_BOOLEAN_INPUT);
    stickClick = action("stick_click", "Stick click", XR_ACTION_TYPE_BOOLEAN_INPUT);
    menu = action("menu", "Menu", XR_ACTION_TYPE_BOOLEAN_INPUT);
    haptic = action("haptic", "Haptics", XR_ACTION_TYPE_VIBRATION_OUTPUT);
    const auto both = [&](XrAction a, const char *component) {
      return std::vector<std::pair<XrAction, std::string>>{
          {a, std::string("/user/hand/left/") + component}, {a, std::string("/user/hand/right/") + component}};
    };
    const auto profile = [&](const char *name, std::vector<std::pair<XrAction, std::string>> bindings) {
      bindings.push_back({haptic, "/user/hand/left/output/haptic"});
      bindings.push_back({haptic, "/user/hand/right/output/haptic"});
      std::vector<std::pair<XrAction, const char *>> raw;
      for (const auto &[a, p] : bindings) raw.push_back({a, p.c_str()});
      suggest(name, raw);
    };
    const auto join = [](std::initializer_list<std::vector<std::pair<XrAction, std::string>>> parts) {
      std::vector<std::pair<XrAction, std::string>> all;
      for (const auto &part : parts) all.insert(all.end(), part.begin(), part.end());
      return all;
    };
    profile("/interaction_profiles/oculus/touch_controller",
            join({both(aim, "input/aim/pose"), both(gripPose, "input/grip/pose"), both(stick, "input/thumbstick"), both(trigger, "input/trigger/value"),
                  both(grip, "input/squeeze/value"), both(stickClick, "input/thumbstick/click"),
                  {{primary, "/user/hand/right/input/a/click"}, {primary, "/user/hand/left/input/x/click"},
                   {secondary, "/user/hand/right/input/b/click"}, {secondary, "/user/hand/left/input/y/click"},
                   {menu, "/user/hand/left/input/menu/click"}}}));
    profile("/interaction_profiles/valve/index_controller",
            join({both(aim, "input/aim/pose"), both(gripPose, "input/grip/pose"), both(stick, "input/thumbstick"), both(trigger, "input/trigger/value"),
                  both(grip, "input/squeeze/value"), both(stickClick, "input/thumbstick/click"),
                  both(primary, "input/a/click"), both(secondary, "input/b/click")}));
    profile("/interaction_profiles/htc/vive_controller",
            join({both(aim, "input/aim/pose"), both(gripPose, "input/grip/pose"), both(stick, "input/trackpad"), both(trigger, "input/trigger/value"),
                  both(grip, "input/squeeze/click"), both(stickClick, "input/trackpad/click"),
                  {{menu, "/user/hand/left/input/menu/click"}, {primary, "/user/hand/right/input/menu/click"}}}));
    profile("/interaction_profiles/microsoft/motion_controller",
            join({both(aim, "input/aim/pose"), both(gripPose, "input/grip/pose"), both(stick, "input/thumbstick"), both(trigger, "input/trigger/value"),
                  both(grip, "input/squeeze/click"), both(stickClick, "input/thumbstick/click"),
                  {{menu, "/user/hand/left/input/menu/click"}, {primary, "/user/hand/right/input/menu/click"}}}));
    profile("/interaction_profiles/khr/simple_controller",
            join({both(aim, "input/aim/pose"), both(gripPose, "input/grip/pose"), both(trigger, "input/select/click"),
                  {{menu, "/user/hand/left/input/menu/click"}, {primary, "/user/hand/right/input/menu/click"}}}));
    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr};
    attach.countActionSets = 1;
    attach.actionSets = &set;
    const XrResult attached = xrAttachSessionActionSets(session, &attach);
    if (XR_FAILED(attached)) {
      vrLog("action set not attached (XrResult %d)", int(attached));
      return false;
    }
    for (int hand = 0; hand < 2; ++hand) {
      XrActionSpaceCreateInfo info{XR_TYPE_ACTION_SPACE_CREATE_INFO, nullptr};
      info.action = aim;
      info.subactionPath = hands[hand];
      info.poseInActionSpace.orientation.w = 1;
      xrCreateActionSpace(session, &info, &aimSpaces[hand]);
      info.action = gripPose;
      xrCreateActionSpace(session, &info, &gripSpaces[hand]);
    }
    return true;
  }

  void destroy() {
    for (auto &s : gripSpaces) {
      if (s && xrDestroySpace) xrDestroySpace(s);
      s = XR_NULL_HANDLE;
    }
    for (auto &s : aimSpaces) {
      if (s && xrDestroySpace) xrDestroySpace(s);
      s = XR_NULL_HANDLE;
    }
    // Its actions go with it.
    if (set && xrDestroyActionSet) xrDestroyActionSet(set);
    set = XR_NULL_HANDLE;
    active = false;
  }

  // The yaw-only head reference: where "forward" and the eye are.
  void recenter() {
    referencePosition = headPosition;
    referenceOrientation = yawQuat(yawOf(headOrientation));
    haveReference = true;
  }
  // A pose (in `space`) relative to the reference, turned by the body: its
  // world rotation and its offset from the eye (Java's camera position).
  void toWorld(const Vec3 &position, const Quat &orientation, Vec3 &offset, Quat &rotation) const {
    const Quat inverse = conjugate(referenceOrientation), body = yawQuat(bodyYaw);
    const Vec3 local = rotate(inverse, {position[0] - referencePosition[0], position[1] - referencePosition[1],
                                        position[2] - referencePosition[2]});
    offset = rotate(body, local); // OpenRemix renders 1 unit per meter: a block.
    rotation = normalized(multiply(body, multiply(inverse, orientation)));
  }
};

Vr::Vr() : m(std::make_unique<Impl>()) {}
Vr::~Vr() { stop(); }

bool Vr::start(remixapi_HMODULE library) {
  stop();
  const auto isActive = symbol<IsActive>(library, "remixapi_XrIsActiveEXT");
  const auto getHandles = symbol<GetHandles>(library, "remixapi_XrGetHandlesEXT");
  const auto claim = symbol<ClaimSession>(library, "remixapi_XrClaimSessionEXT");
  const auto setUnits = symbol<SetUnits>(library, "remixapi_XrSetUnitsPerMeterEXT");
  m->beginFrame = symbol<BeginFrame>(library, "remixapi_XrBeginFrameEXT");
  m->setUiLayer = symbol<SetUiLayer>(library, "remixapi_XrSetUiLayerEXT"); // older runtimes: none
  if (!isActive || !getHandles || !m->beginFrame) {
    vrLog("this OpenRemix has no XR extension");
    return false;
  }
  if (!isActive()) {
    vrLog("OpenRemix has no XR session (see its 'OpenRemix XR' messages)");
    return false;
  }
  // Action sets attach once per session: a fresh one if another claimed it.
  if (claim) {
    uint32_t renewed = 0;
    if (claim(&renewed) != REMIXAPI_ERROR_CODE_SUCCESS) {
      vrLog("the session could not be claimed");
      return false;
    }
  }
  m->handles = {};
  m->handles.structSize = sizeof(m->handles);
  if (getHandles(&m->handles) != REMIXAPI_ERROR_CODE_SUCCESS) return false;
  if (!m->create()) {
    m->destroy();
    return false;
  }
  if (setUnits) setUnits(1.0f); // a block is a meter
  m->active = true;
  vrLog("active (eyes %ux%u)", m->handles.eyeWidth, m->handles.eyeHeight);
  return true;
}

void Vr::stop() {
  if (m) m->destroy();
  std::lock_guard lock(m_mutex);
  if (m) m->input = {};
}

bool Vr::active() const { return m && m->active; }

void Vr::beginFrame() {
  auto &v = *m;
  if (!v.active) return;
  remixapi_XrFrameEXT frame{};
  frame.structSize = sizeof(frame);
  if (v.beginFrame(&frame) != REMIXAPI_ERROR_CODE_SUCCESS) return;
  const Quat head = {frame.head[3], frame.head[4], frame.head[5], frame.head[6]};
  v.haveHead = head[0] * head[0] + head[1] * head[1] + head[2] * head[2] + head[3] * head[3] > .5f;
  if (v.haveHead) {
    v.headPosition = {frame.head[0], frame.head[1], frame.head[2]};
    v.headOrientation = normalized(head);
    if (!v.haveReference) v.recenter();
  }

  XrActiveActionSet activeSet{v.set, XR_NULL_PATH};
  XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO, nullptr};
  sync.countActiveActionSets = 1;
  sync.activeActionSets = &activeSet;
  v.xrSyncActions(v.session, &sync);

  VrInput input;
  input.active = true;
  input.move = v.vectorState(v.stick, 0);
  input.turn = v.vectorState(v.stick, 1);
  for (int hand = 0; hand < 2; ++hand) {
    input.trigger[hand] = v.floatState(v.trigger, hand);
    input.grip[hand] = v.floatState(v.grip, hand);
  }
  if (v.booleanState(v.primary, 1)) input.buttons |= VrButtonA;
  if (v.booleanState(v.secondary, 1)) input.buttons |= VrButtonB;
  if (v.booleanState(v.primary, 0)) input.buttons |= VrButtonX;
  if (v.booleanState(v.secondary, 0)) input.buttons |= VrButtonY;
  if (v.booleanState(v.stickClick, 0)) input.buttons |= VrButtonLeftStick;
  if (v.booleanState(v.stickClick, 1)) input.buttons |= VrButtonRightStick;
  if (v.booleanState(v.menu, 0) || v.booleanState(v.menu, 1)) input.buttons |= VrButtonMenu;

  // Turning with the right stick: a step per push, or smoothly while held.
  const float x = input.turn[0];
  const float seconds = v.lastDisplayTime ? std::fmin(float(frame.displayTime - v.lastDisplayTime) * 1e-9f, .1f) : 0;
  v.lastDisplayTime = frame.displayTime;
  if (v.smoothTurn) {
    if (std::fabs(x) > .2f) v.bodyYaw -= x * v.smoothSpeed * std::fmax(seconds, 0.f);
  } else if (v.turnArmed && std::fabs(x) > .7f) {
    v.bodyYaw -= (x > 0 ? 1.f : -1.f) * v.snapAngle;
    v.turnArmed = false;
  } else if (std::fabs(x) < .3f) {
    v.turnArmed = true;
  }
  // Where the head faces in the world (walking that way, VrController).
  if (v.haveHead && v.haveReference) {
    Vec3 offset;
    Quat rotation;
    v.toWorld(v.headPosition, v.headOrientation, offset, rotation);
    const Vec3 d = rotate(rotation, {0, 0, -1});
    input.headYaw = std::atan2(-d[0], d[2]) * 57.2957795f;
  }

  // The right controller's aim in the world, as Minecraft's yaw and pitch
  // (its look vector is -sin(yaw)cos(pitch), -sin(pitch), cos(yaw)cos(pitch)).
  // Both grips: where the hands (the view model) are drawn.
  for (int hand = 0; hand < 2; ++hand) {
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION, nullptr};
    const bool located = v.gripSpaces[hand] &&
                         XR_SUCCEEDED(v.xrLocateSpace(v.gripSpaces[hand], v.space, frame.displayTime, &location));
    const XrSpaceLocationFlags valid = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    v.gripValid[hand] = located && (location.locationFlags & valid) == valid;
    if (v.gripValid[hand]) {
      const auto &o = location.pose.orientation;
      v.gripPosition[hand] = {location.pose.position.x, location.pose.position.y, location.pose.position.z};
      v.gripOrientation[hand] = normalized({o.x, o.y, o.z, o.w});
    }
  }
  // The right hand for motion controls, from the game camera (the reference).
  if (v.haveReference && v.haveBody && v.gripValid[1]) {
    Vec3 offset;
    Quat rotation;
    v.toWorld(v.gripPosition[1], v.gripOrientation[1], offset, rotation);
    const Vec3 forward = rotate(rotation, {0, 0, -1});
    input.handValid = true;
    for (int i = 0; i < 3; ++i) input.handOffset[i] = offset[i], input.handForward[i] = forward[i];
  }
  if (v.haveHead && v.haveReference && v.haveBody) {
    Vec3 offset;
    Quat rotation;
    v.toWorld(v.headPosition, v.headOrientation, offset, rotation);
    input.headValid = true;
    for (int i = 0; i < 3; ++i) input.headOffset[i] = offset[i];
  }
  // Buzzes asked for since the last frame.
  {
    std::array<float, 2> amplitude{}, seconds{};
    {
      std::lock_guard lock(m_mutex);
      amplitude = v.hapticAmplitude, seconds = v.hapticSeconds;
      v.hapticAmplitude = v.hapticSeconds = {};
    }
    for (int hand = 0; hand < 2; ++hand) {
      if (!(amplitude[hand] > 0) || !v.haptic) continue;
      XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO, nullptr};
      info.action = v.haptic;
      info.subactionPath = v.hands[hand];
      XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION, nullptr};
      vibration.amplitude = std::fmin(1.f, amplitude[hand]);
      vibration.duration = XrDuration(double(seconds[hand]) * 1e9);
      vibration.frequency = XR_FREQUENCY_UNSPECIFIED;
      v.xrApplyHapticFeedback(v.session, &info, reinterpret_cast<const XrHapticBaseHeader *>(&vibration));
    }
  }
  bool aimLocated = false;
  Vec3 aimPosition{};
  Quat aimOrientation{0, 0, 0, 1};
  if (v.haveReference && v.aimSpaces[1]) {
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION, nullptr};
    if (XR_SUCCEEDED(v.xrLocateSpace(v.aimSpaces[1], v.space, frame.displayTime, &location)) &&
        (location.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
      const auto &o = location.pose.orientation;
      aimLocated = (location.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
      aimPosition = {location.pose.position.x, location.pose.position.y, location.pose.position.z};
      aimOrientation = normalized({o.x, o.y, o.z, o.w});
      Vec3 offset;
      Quat rotation;
      v.toWorld({location.pose.position.x, location.pose.position.y, location.pose.position.z},
                normalized({o.x, o.y, o.z, o.w}), offset, rotation);
      const Vec3 d = rotate(rotation, {0, 0, -1});
      input.aimValid = true;
      input.aimYaw = std::atan2(-d[0], d[2]) * 57.2957795f;
      input.aimPitch = std::asin(std::fmax(-1.f, std::fmin(1.f, -d[1]))) * 57.2957795f;
    }
  }
  // The UI panel, in the session's space (all poses here are in it):
  // - on the left hand: over the back of the hand and wrist, tilted to the eyes;
  // - in front: while a screen is open, 1.2 m ahead where the head faced when it
  //   opened (fixed); otherwise (the HUD) low in the view, following the head.
  v.panelValid = false;
  if (v.haveHead) {
    if (!v.menuInFront) {
      if (v.gripValid[0]) {
        const Quat &g = v.gripOrientation[0];
        const Vec3 o = rotate(g, {0, .06f, .1f});
        v.panelPosition = {v.gripPosition[0][0] + o[0], v.gripPosition[0][1] + o[1], v.gripPosition[0][2] + o[2]};
        v.panelOrientation = normalized(multiply(g, pitchQuat(-1.0472f))); // facing up and back
        v.panelWidth = .35f;
        v.panelValid = true;
      }
    } else if (v.screenOpen) {
      // Placed out of view (a screen open before the headset was on, or the user
      // turned): placed again ahead after half a second.
      if (v.frontPlaced) {
        const float away = std::remainder(yawOf(v.headOrientation) - yawOf(v.frontOrientation), 6.2831853f);
        v.frontAway = std::fabs(away) > 1.22f ? v.frontAway + 1 : 0;
        if (v.frontAway > 45) v.frontPlaced = false;
      }
      if (!v.frontPlaced) {
        v.frontAway = 0;
        const Quat yaw = yawQuat(yawOf(v.headOrientation));
        const Vec3 ahead = rotate(yaw, {0, -.1f, -1.2f});
        v.frontPosition = {v.headPosition[0] + ahead[0], v.headPosition[1] + ahead[1], v.headPosition[2] + ahead[2]};
        v.frontOrientation = yaw; // its +z, the side shown, toward the head
        v.frontPlaced = true;
      }
      v.panelPosition = v.frontPosition;
      v.panelOrientation = v.frontOrientation;
      v.panelWidth = 1.4f;
      v.panelValid = true;
    } else {
      const Vec3 low = rotate(v.headOrientation, {0, -.3f, -1.f});
      v.panelPosition = {v.headPosition[0] + low[0], v.headPosition[1] + low[1], v.headPosition[2] + low[2]};
      v.panelOrientation = normalized(multiply(v.headOrientation, pitchQuat(.26f)));
      v.panelWidth = 1.2f;
      v.panelValid = true;
    }
    if (!v.screenOpen) v.frontPlaced = false;
  }
  if (v.setUiLayer) {
    remixapi_XrUiLayerEXT layer{};
    layer.structSize = sizeof(layer);
    layer.enabled = v.panelValid ? 1u : 0u;
    layer.pose[0] = v.panelPosition[0], layer.pose[1] = v.panelPosition[1], layer.pose[2] = v.panelPosition[2];
    for (int i = 0; i < 4; ++i) layer.pose[3 + i] = v.panelOrientation[i];
    layer.width = v.panelWidth;
    v.setUiLayer(&layer);
  }
  // The pointer: where the right controller's ray meets the panel (its front, +z).
  v.pointerValid = false;
  if (v.panelValid && v.screenOpen && aimLocated) {
    const Vec3 normal = rotate(v.panelOrientation, {0, 0, 1}), direction = rotate(aimOrientation, {0, 0, -1});
    const float facing = normal[0] * direction[0] + normal[1] * direction[1] + normal[2] * direction[2];
    if (facing < -1e-4f) {
      const Vec3 toPanel = {v.panelPosition[0] - aimPosition[0], v.panelPosition[1] - aimPosition[1],
                            v.panelPosition[2] - aimPosition[2]};
      const float t = (normal[0] * toPanel[0] + normal[1] * toPanel[1] + normal[2] * toPanel[2]) / facing;
      if (t > 0) {
        const Vec3 hit = {aimPosition[0] + direction[0] * t - v.panelPosition[0],
                          aimPosition[1] + direction[1] * t - v.panelPosition[1],
                          aimPosition[2] + direction[2] * t - v.panelPosition[2]};
        const Vec3 local = rotate(conjugate(v.panelOrientation), hit);
        const float height = v.panelWidth * v.canvasAspect;
        v.pointerU = local[0] / v.panelWidth + .5f;
        v.pointerV = .5f - local[1] / height;
        v.pointerValid = v.pointerU >= 0 && v.pointerU <= 1 && v.pointerV >= 0 && v.pointerV <= 1;
      }
    }
  }
  input.pointerValid = v.pointerValid;
  input.pointerU = v.pointerU;
  input.pointerV = v.pointerV;
  // Every ~3 s (MCRTX_NATIVE_LOG): what the controllers report.
  static unsigned frames = 0;
  if (++frames % 270 == 1)
    vrLog("frame %u: head %d aim %d (yaw %.0f pitch %.0f) grips %d %d move %.2f %.2f turn %.2f %.2f "
          "triggers %.2f %.2f buttons %u", frames, int(v.haveHead), int(input.aimValid), input.aimYaw, input.aimPitch,
          int(v.gripValid[0]), int(v.gripValid[1]), input.move[0], input.move[1], input.turn[0], input.turn[1],
          input.trigger[0], input.trigger[1], unsigned(input.buttons));
  std::lock_guard lock(m_mutex);
  v.input = input;
}

void Vr::composeView(float view[4][4], bool translate) {
  auto &v = *m;
  if (!v.active || !v.haveHead || !v.haveReference) return;
  // Java's camera: world-to-camera rotation R (view[c][r] = R[r][c]) and t.
  // Its position is -R^T t; its forward (-z) in the world is -(row 2 of R).
  Vec3 eye{};
  for (int i = 0; i < 3; ++i) eye[i] = -(view[i][0] * view[3][0] + view[i][1] * view[3][1] + view[i][2] * view[3][2]);
  if (!v.haveBody) {
    v.bodyYaw = std::atan2(view[0][2], view[2][2]); // forward (-R[2][0], ., -R[2][2]): atan2(-fx, -fz)
    v.haveBody = true;
  }
  if (translate) v.eye = eye;
  Vec3 offset;
  Quat rotation;
  v.toWorld(v.headPosition, v.headOrientation, offset, rotation);
  // Camera to world: rotation, at the eye plus the head's offset.
  const Vec3 position = {eye[0] + offset[0], eye[1] + offset[1], eye[2] + offset[2]};
  const Vec3 axes[3] = {rotate(rotation, {1, 0, 0}), rotate(rotation, {0, 1, 0}), rotate(rotation, {0, 0, 1})};
  // World to camera: the transpose, and -R p.
  for (int c = 0; c < 3; ++c)
    for (int r = 0; r < 3; ++r) view[c][r] = axes[r][c];
  if (translate)
    for (int r = 0; r < 3; ++r)
      view[3][r] = -(axes[r][0] * position[0] + axes[r][1] * position[1] + axes[r][2] * position[2]);
  view[0][3] = view[1][3] = view[2][3] = 0;
  view[3][3] = 1;
}

bool Vr::hand(int hand, float world[4][4]) const {
  const auto &v = *m;
  if (!v.active || !v.haveReference || !v.haveBody || hand < 0 || hand > 1 || !v.gripValid[hand]) return false;
  Vec3 offset;
  Quat rotation;
  v.toWorld(v.gripPosition[hand], v.gripOrientation[hand], offset, rotation);
  const Vec3 axes[3] = {rotate(rotation, {1, 0, 0}), rotate(rotation, {0, 1, 0}), rotate(rotation, {0, 0, 1})};
  for (int c = 0; c < 3; ++c) {
    for (int r = 0; r < 3; ++r) world[c][r] = axes[c][r];
    world[c][3] = 0;
  }
  for (int r = 0; r < 3; ++r) world[3][r] = v.eye[r] + offset[r];
  world[3][3] = 1;
  return true;
}

void Vr::setMenu(bool inFront) { m->menuInFront = inFront; }
void Vr::setScreen(bool open) { m->screenOpen = open; }
void Vr::setCanvas(unsigned width, unsigned height) {
  if (width && height) m->canvasAspect = float(height) / float(width);
}
void Vr::haptic(int hand, float amplitude, float seconds) {
  if (hand < 0 || hand > 1 || !std::isfinite(amplitude) || !std::isfinite(seconds)) return;
  std::lock_guard lock(m_mutex);
  m->hapticAmplitude[hand] = std::fmax(m->hapticAmplitude[hand], amplitude);
  m->hapticSeconds[hand] = std::fmax(m->hapticSeconds[hand], std::fmin(seconds, 1.f));
}
bool Vr::pointer(float &u, float &v) const {
  if (!m->active || !m->pointerValid) return false;
  u = m->pointerU, v = m->pointerV;
  return true;
}

void Vr::setTurning(bool smooth, float snapDegrees, float smoothDegreesPerSecond) {
  m->smoothTurn = smooth;
  m->snapAngle = std::fmax(5.f, std::fmin(180.f, snapDegrees)) * 3.14159265f / 180;
  m->smoothSpeed = std::fmax(10.f, std::fmin(720.f, smoothDegreesPerSecond)) * 3.14159265f / 180;
}

VrInput Vr::input() const {
  std::lock_guard lock(m_mutex);
  return m ? m->input : VrInput{};
}
} // namespace mcrtx::direct
#else
// A runtime without the XR extension (or no OpenXR headers): VR stays off.
namespace mcrtx::direct {
struct Vr::Impl {};
Vr::Vr() : m(std::make_unique<Impl>()) {}
Vr::~Vr() = default;
bool Vr::start(remixapi_HMODULE) { return false; }
void Vr::stop() {}
bool Vr::active() const { return false; }
void Vr::beginFrame() {}
void Vr::composeView(float[4][4], bool) {}
VrInput Vr::input() const { return {}; }
bool Vr::hand(int, float[4][4]) const { return false; }
void Vr::setTurning(bool, float, float) {}
void Vr::setMenu(bool) {}
void Vr::setScreen(bool) {}
void Vr::setCanvas(unsigned, unsigned) {}
bool Vr::pointer(float &, float &) const { return false; }
void Vr::haptic(int, float, float) {}
} // namespace mcrtx::direct
#endif
