/**
 * @file    engine/mouse_heading.h
 * @brief   Mouse look without the field camera's swing: the heading held between mouse turns.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * The decisions alone, free of the engine, so they test natively (tests/reblue-web in the re:Blue Web
 * repository); field_camera.cpp reads the camera and turns its eye.
 */
#pragma once

#include <cmath>

namespace bd::engine::camera {

// The original field camera keeps no heading of its own: each tick it takes its heading from where
// its eye trails behind the player, so while the player runs the view swings round behind them
// (measured: 0.1 to 0.17 rad every 12 ticks, one way, at a run). A controller's stick only nudges the
// eye, so the swing is always under it. A mouse turn with the swing then goes further than the mouse
// moved, and one against it falls short: mouse look feels slower in some directions while running.
//
// The camera also glides its eye to set places as the player runs (an area's framing: in Talta's
// stretch to the exit the camera parks and turns to track the player), and while it glides the
// original takes no turns at all: a mouse turn then is simply lost.
//
// HeadingHold takes the swing back out while the mouse turns. After the mouse turns the eye, Settle
// notes the heading; next tick, before the mouse turns it again, Correction is how far the camera
// swung on its own since (negated), for the caller to turn the eye back by. Distance, height and wall
// collision stay the camera's own. Once the mouse rests (CameraTurner), the camera is its own again:
// held for good, a parked camera would let the player run out of the picture.
inline float WrapAngle(float a) {
  constexpr float kPi = 3.14159265358979f;
  constexpr float kTau = 2.0f * kPi;
  if (!std::isfinite(a))
    return 0.0f;
  a = std::fmod(a + kPi, kTau);
  if (a < 0.0f)
    a += kTau;
  return a - kPi;
}

class HeadingHold {
 public:
  // More than this in one tick is not a swing but a cut (a new area, a script placing the camera,
  // the eye pushed past the player): the camera keeps it.
  static constexpr float kMaxSwing = 0.35f;

  // The turn that undoes the swing since the last Settle, for the heading view now; 0 when nothing
  // was settled (the hold just began) or the change is a cut. Either way the hold waits for Settle.
  float Correction(float view) {
    if (!settled_ || !std::isfinite(view)) {
      Drop();
      return 0.0f;
    }
    const float swing = WrapAngle(view - heading_);
    settled_ = false;
    if (std::fabs(swing) > kMaxSwing)
      return 0.0f;
    return -swing;
  }

  // The heading to hold until the next tick: the view after this tick's turns.
  void Settle(float view) {
    settled_ = std::isfinite(view);
    heading_ = view;
  }

  // Nothing held: the camera is the game's again (a script, recentring, the stick, the setting).
  void Drop() { settled_ = false; }

  bool Holding() const { return settled_; }

 private:
  float heading_ = 0.0f;
  bool settled_ = false;
};

// Whether the mouse is turning the camera, a tick at a time: from a tick the mouse moved until it has
// rested kRestTicks (mouse motion comes in bursts, a tick or two apart, so a turn isn't cut into
// pieces). The right stick turning (a pad's, or the keys bound to it) ends it at once: the stick
// turns through the camera's own speeds, which holding the heading would undo.
class CameraTurner {
 public:
  static constexpr int kRestTicks = 8;  // about a quarter of a second at the game's 30 ticks

  void Tick(bool mouseMoved, bool stickTurning) {
    if (stickTurning)
      left_ = 0;
    else if (mouseMoved)
      left_ = kRestTicks;
    else if (left_ > 0)
      --left_;
  }
  bool Mouse() const { return left_ > 0; }

 private:
  int left_ = 0;
};

}  // namespace bd::engine::camera
