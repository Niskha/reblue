/**
 * @file    gpu/vsync_pacer.cpp
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "gpu/vsync_pacer.h"

#include <algorithm>
#include <cmath>

namespace bd::gpu {

void VsyncPacer::Reset() {
  count_ = 0;
  head_ = 0;
  interval_ = 1;
  unpaced_ = false;
  downRun_ = 0;
  downFrames_ = kDownFrames;
  sinceDown_ = kBounceFrames;
  anchor_ = 0;
}

void VsyncPacer::SetRefreshRate(double hz) {
  if (std::isfinite(hz) && hz >= 24.0 && hz <= 500.0)
    refreshHz_ = hz;
  if (interval_ > MaxInterval()) {
    interval_ = 1;
    unpaced_ = true;
  }
}

int VsyncPacer::MaxInterval() const {
  return refreshHz_ >= kHighRefreshHz ? kMaxHighRefreshInterval : kMaxInterval;
}

bool VsyncPacer::UnpacedPays(int interval) const {
  if (refreshHz_ < kHighRefreshHz || interval <= 1 || count_ == 0)
    return false;
  double total = 0.0;
  for (size_t i = 0; i < count_; ++i)
    total += costs_[i];
  // Frames per refresh: as they come, one per frame's cost (none sooner than a refresh), against one
  // per interval.
  const double asReady = 1.0 / std::max(1.0, total / static_cast<double>(count_));
  return asReady >= kUnpacedGain / static_cast<double>(interval);
}

double VsyncPacer::Unseen() const {
  if (count_ < 2)
    return 0.0;
  // The oldest and newest entries of the window: frames let go between them, against refreshes that
  // showed a new frame between them.
  const size_t newest = (head_ + kWindow - 1) % kWindow;
  const size_t oldest = (head_ + kWindow - count_) % kWindow;
  if (fresh_[newest] < 0 || fresh_[oldest] < 0)
    return 0.0;
  const int64_t frames = static_cast<int64_t>(count_) - 1;
  const int64_t shown = fresh_[newest] - fresh_[oldest];
  return shown >= frames ? 0.0 : static_cast<double>(frames - shown) / static_cast<double>(frames);
}

double VsyncPacer::Misses(double limit, bool countUnseen) const {
  size_t missed = 0;
  for (size_t i = 0; i < count_; ++i)
    missed += costs_[i] > limit ? 1 : 0;
  const double slow = count_ ? static_cast<double>(missed) / static_cast<double>(count_) : 0.0;
  return countUnseen ? slow + Unseen() : slow;
}

uint64_t VsyncPacer::Release(uint64_t now, double cost, int64_t fresh) {
  // A cost that isn't a number counts as none, and one past any interval as just past the longest.
  if (!std::isfinite(cost) || cost < 0.0)
    cost = 0.0;
  cost = std::min(cost, static_cast<double>(kMaxInterval + 1));
  costs_[head_] = cost;
  fresh_[head_] = fresh;
  head_ = (head_ + 1) % kWindow;
  count_ = std::min(count_ + 1, kWindow);
  sinceDown_ = std::min(sinceDown_ + 1, kBounceFrames);

  const auto restartWindow = [this] {
    count_ = 0;
    head_ = 0;
    downRun_ = 0;
  };
  if (unpaced_) {
    // Back to a steady pace once frames fit one the display allows, with room to spare.
    const int fits = [this] {
      for (int interval = 1; interval <= MaxInterval(); ++interval) {
        if (Misses(kDownFit * interval, false) <= kDownMisses)
          return UnpacedPays(interval) ? 0 : interval;
      }
      return 0;
    }();
    if (count_ >= kMinFrames && fits > 0) {
      if (++downRun_ >= downFrames_) {
        unpaced_ = false;
        interval_ = fits;
        sinceDown_ = 0;
        restartWindow();
      }
    } else {
      downRun_ = 0;
    }
  } else if (count_ >= kMinFrames && Misses(kFit * interval_, true) > kUpMisses) {
    // Frames never seen count against this interval, not a longer one: at a longer one they had more
    // time.
    ++interval_;
    while (interval_ <= MaxInterval() && Misses(kFit * interval_, false) > kUpMisses)
      ++interval_;
    if (interval_ > MaxInterval()) {
      // Nothing the display allows fits: the most, or as frames come where that's a high refresh rate.
      if (MaxInterval() == kMaxHighRefreshInterval) {
        interval_ = 1;
        unpaced_ = true;
      } else {
        interval_ = MaxInterval();
      }
    }
    if (sinceDown_ < kBounceFrames)
      downFrames_ = std::min(downFrames_ * 2, kMaxDownFrames);
    restartWindow();
  } else if (interval_ > 1 && count_ >= kMinFrames && Misses(kDownFit * (interval_ - 1), false) <= kDownMisses) {
    if (++downRun_ >= downFrames_) {
      // Straight to the shortest interval the frames fit with room to spare: after a slow spell
      // (every fourth refresh), frames that fit one again don't wait out three steps of their own.
      int fits = interval_ - 1;
      while (fits > 1 && Misses(kDownFit * (fits - 1), false) <= kDownMisses)
        --fits;
      interval_ = fits;
      sinceDown_ = 0;
      restartWindow();
    }
  } else if (count_ >= kMinFrames && UnpacedPays(interval_)) {
    if (++downRun_ >= downFrames_) {
      interval_ = 1;
      unpaced_ = true;
      sinceDown_ = 0;
      restartWindow();
    }
  } else {
    downRun_ = 0;
  }

  if (unpaced_) {
    anchor_ = now;
    return now;
  }

  // Let go one interval after the last frame; a frame already late goes now and sets the beat again.
  if (anchor_ == 0 || now >= anchor_ + static_cast<uint64_t>(interval_)) {
    anchor_ = now;
    return now;
  }
  anchor_ += static_cast<uint64_t>(interval_);
  return anchor_;
}

}  // namespace bd::gpu
