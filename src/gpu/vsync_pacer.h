/**
 * @file    gpu/vsync_pacer.h
 * @brief   Frames paced to the display's refreshes (browser builds, gpu/present.cpp): one frame every
 *          so many refreshes, the fewest the frames' cost fits, so the picture changes at a steady rate.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace bd::gpu {

// A browser shows the canvas once per refresh, whenever its page updates the rendering. A frame
// presented on a clock of its own, even one at the display's rate, lands now in one refresh, now in
// the next: one refresh shows two frames' worth of change and the next none (a judder), and a frame
// that takes a refresh and a half shows for one refresh, then two. Paced to the refreshes instead
// (the page counts them, web_page.h), a frame is let go once a refresh has passed since the last:
// every refresh when frames take less than one, every second refresh when they take one to two, and
// so on, so frames always show for the same time.
class VsyncPacer {
public:
  // Frames the cost is judged over.
  static constexpr size_t kWindow = 60;
  // The most refreshes a frame waits for: below a quarter of the refresh rate (30 at 120 Hz), frames
  // simply go as soon as they're ready.
  static constexpr int kMaxInterval = 4;
  // A frame fits an interval when it takes at most this share of it: a margin for the time between
  // the frame's release and the refresh that shows it.
  static constexpr double kFit = 0.95;
  // The interval goes up when more than this share of recent frames miss it: the picture would judder
  // all the time. A slow frame now and then (a load, a new shader) shows one refresh late instead.
  static constexpr double kUpMisses = 0.2;
  // Frames seen before the interval may change: just after a start, one slow frame is all there is,
  // and in a short window a slow frame in six can look like one in five.
  static constexpr size_t kMinFrames = 30;
  // And comes back down once, for kDownFrames frames in a row, no more than kDownMisses of recent
  // frames would miss the shorter interval with this margin: a moment's ease doesn't flip it back.
  static constexpr double kDownFit = 0.85;
  static constexpr double kDownMisses = 0.05;
  static constexpr int kDownFrames = 120;

  // On a display this fast or faster, a frame shown one refresh longer than the next is a step of
  // 11 ms or less, while a steady pace of one frame every third refresh (48 a second at 144 Hz)
  // throws away half the frames the game could draw: there the interval goes no higher than
  // kMaxHighRefreshInterval, and frames that don't fit it go as soon as they're ready (still on a
  // refresh of their own: none can show before the next). A slower display keeps the steady pace (30
  // at 60 Hz), where a frame shown twice as long as the next is a 17 ms step.
  static constexpr double kHighRefreshHz = 90.0;
  static constexpr int kMaxHighRefreshInterval = 2;
  // There, too, frames go as they're ready rather than every second refresh when that shows this
  // many times as many: at 120 Hz frames of 1.1 refreshes on average show about 109 a second as
  // they come against 60 held to every second refresh, while at 144 Hz frames averaging 1.8 show 79
  // against 72, not worth a picture that changes unevenly (measured on a real display, 2026-12-03).
  static constexpr double kUnpacedGain = 1.25;

  // After coming down, frames that miss straight away (within kBounceFrames) send it back up, and the
  // next time it waits twice as long before coming down, up to kMaxDownFrames: in a browser whose
  // page can't show every refresh's frame however quickly the game makes it, it settles.
  static constexpr int kBounceFrames = 600;
  static constexpr int kMaxDownFrames = 3600;

  // A frame is ready to present at refresh count now, having taken cost refreshes since its release
  // (rendering it, and waiting for the frames before it). fresh is the page's count of refreshes that
  // showed a new frame so far, or a negative number where there is none: over the window, fewer of
  // them than frames let go means frames shared a refresh and some were never seen, the judder the
  // cost can't show when the time goes on after the render thread is done with a frame (the page
  // replaying it). It doesn't mind latency: a frame that shows a refresh or two after its release, as
  // every frame does at a high refresh rate, still shows on a refresh of its own. Returns the refresh
  // count to wait for before letting the frame go: now or less means at once.
  uint64_t Release(uint64_t now, double cost, int64_t fresh = -1);

  // The display's refresh rate (gpu/present.cpp tells it the page's measure), which decides how
  // long an interval may get. 60 until told.
  void SetRefreshRate(double hz);

  // Refreshes per frame now, 1 when frames go as they're ready (Unpaced()).
  int Interval() const { return interval_; }
  // Frames go as soon as they're ready: a high refresh rate, and frames that fit no interval it pays
  // to hold them to.
  bool Unpaced() const { return unpaced_; }

  // Starts over: after a stall (a hidden page, a load) the costs say nothing about the frames next.
  void Reset();

private:
  int MaxInterval() const;
  // Whether frames as they're ready would show kUnpacedGain times as many as every interval
  // refreshes: a high refresh rate only.
  bool UnpacedPays(int interval) const;
  // The share of recent frames costing more than limit refreshes, and (countUnseen) the share the
  // page never showed on a refresh of their own.
  double Misses(double limit, bool countUnseen) const;
  double Unseen() const;

  std::array<double, kWindow> costs_{};
  std::array<int64_t, kWindow> fresh_{};  // the page's fresh count at each frame's release
  size_t count_ = 0;
  size_t head_ = 0;
  int interval_ = 1;
  bool unpaced_ = false;
  double refreshHz_ = 60.0;
  int downRun_ = 0;
  int downFrames_ = kDownFrames;
  int sinceDown_ = kBounceFrames;  // frames since the interval last came down
  uint64_t anchor_ = 0;  // the refresh count the last frame was let go at, 0 for none yet
};

}  // namespace bd::gpu
