#pragma once

#include <atomic>
#include <mutex>
#include <vector>

#include <rex/input_keys.h>
#include <rex/types.h>

#include "engine/input/binding_registry.h"

namespace bd::engine {

class InputSources {
public:
  static InputSources &Get();

  void Sample(u32 padBlock);

  void OnInputEvent(const rex::InputEvent &event);

  bool Active(const Source &source) const;

  f32 Axis(const Source &source, int component) const;

  bool KeyboardEnabled() const;
  bool MouseEnabled() const;

  bool DeviceEnabled(const Source &source) const;

  f32 PadAnalog(int slot) const;

  u32 PadHeld() const { return padHeld_; }

  // Records that the engine pad reported a press this frame, and reads that
  // back draining. The pad block carries the keyboard's and mouse's presses
  // too (pad_writer.cpp writes every action's sources into it), so a press in
  // a tick a key or mouse button drove is theirs and isn't marked: a tap
  // released before the next tick otherwise turned every prompt to the pad's
  // art (a tester's reports, 2026-12-05).
  void MarkPadInputSeen();
  bool TakePadInputSeen();

  // Whether a key or mouse button drove the last sampled tick: held at the
  // sample, or tapped (pressed, perhaps released) since the one before.
  bool KeyOrMouseThisTick() const {
    return keyOrMouse_.load(std::memory_order_relaxed);
  }

private:
  InputSources() = default;

  bool Tapped(const Source &source) const;

  u32 padHeld_ = 0;
  f32 padAnalog_[4] = {};
  int wheel_ = 0;
  std::mutex tapMutex_;
  std::vector<Source> pendingTaps_;
  std::vector<Source> taps_;
  u64 sampledTick_ = 0;
  std::atomic<bool> padInputSeen_{false};
  std::atomic<bool> keyOrMouse_{false};
};

} // namespace bd::engine
