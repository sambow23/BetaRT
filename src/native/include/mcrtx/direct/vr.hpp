#pragma once
// VR through OpenRemix's OpenXR session (remix/remix_xr_ext.h): the head places
// the world camera, the controllers aim and drive the player.
//
// OpenRemix traces one center view covering both eyes and resolves each eye
// from it; this module drives its frames (remixapi_XrBeginFrameEXT) from the
// render thread, so the head and the controllers are located for the frame
// being drawn, and it rewrites the camera Java sent:
// - position: the player's eye (Java's), plus the head's offset from where it
//   was at the start (a yaw-only reference), turned by the body yaw;
// - orientation: the body yaw (the right stick turns it), then the head's.
// Java's own yaw and pitch only aim: they follow the right controller (input()).
#include <remix/remix_c.h>

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>

namespace mcrtx::direct {
// Controller state for Java (DirectBridge.vrInput), latest frame's.
struct VrInput {
  bool active = false;
  bool aimValid = false;
  float aimYaw = 0, aimPitch = 0;   // the right controller's aim, Minecraft degrees
  float headYaw = 0;                // where the head faces, Minecraft degrees
  bool pointerValid = false;        // the right controller points at the UI panel
  float pointerU = 0, pointerV = 0; // where on it: 0..1 from the left, from the top
  std::array<float, 2> move{};      // left stick: x right, y forward
  std::array<float, 2> turn{};      // right stick
  std::array<float, 2> trigger{};   // left, right
  std::array<float, 2> grip{};      // left, right
  std::uint32_t buttons = 0;        // VrButton bits
  // The right hand's grip (motion controls): its position from the game camera's
  // position (world axes, blocks), and its forward (-z: along the fist) in the world.
  bool handValid = false;
  std::array<float, 3> handOffset{}, handForward{};
  // The head (eating): its position from the game camera's (world axes, blocks).
  bool headValid = false;
  std::array<float, 3> headOffset{};
};
enum VrButton : std::uint32_t {
  VrButtonA = 1,          // right primary (A)
  VrButtonB = 2,          // right secondary (B)
  VrButtonX = 4,          // left primary (X)
  VrButtonY = 8,          // left secondary (Y)
  VrButtonLeftStick = 16, // left stick click
  VrButtonRightStick = 32,
  VrButtonMenu = 64,      // left menu
};

class Vr {
public:
  Vr();
  ~Vr();
  Vr(const Vr &) = delete;
  Vr &operator=(const Vr &) = delete;

  // After the runtime's Startup, on the render thread. False: no XR session
  // (not enabled, no headset, or a runtime without the XR extension).
  bool start(remixapi_HMODULE library);
  void stop();
  bool active() const;
  // Render thread, once per presented frame, before the frame's cameras.
  void beginFrame();
  // Rewrites a world-to-camera view (column-major, OpenGL camera axes) to the
  // head; `translate` false keeps the view's position (the sky's).
  void composeView(float view[4][4], bool translate);
  VrInput input() const;
  // A hand's grip in the world (column-major, camera axes: -z forward along the
  // hand), from the last composed world camera; false when it is not tracked.
  bool hand(int hand, float world[4][4]) const;
  // The right stick's turning (the settings menu): snap by an angle, or smooth.
  void setTurning(bool smooth, float snapDegrees, float smoothDegreesPerSecond);
  // The UI panel (OpenRemix's quad layer): on the left hand or in front, whether a
  // screen (a menu) is open, and the UI canvas's size (its aspect).
  void setMenu(bool inFront);
  void setScreen(bool open);
  void setCanvas(unsigned width, unsigned height);
  // Where the pointer meets the panel (0..1, from the top left), while a screen is open.
  bool pointer(float &u, float &v) const;
  // A controller's buzz (0 left, 1 right): amplitude 0..1 for `seconds`, applied
  // with the next frame.
  void haptic(int hand, float amplitude, float seconds);

private:
  struct Impl;
  std::unique_ptr<Impl> m;
  mutable std::mutex m_mutex; // m->input
};
} // namespace mcrtx::direct
