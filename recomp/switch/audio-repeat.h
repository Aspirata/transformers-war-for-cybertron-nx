#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

namespace wfc {

// Observe the exact 4096-sample lag found in the run 070 capture.
class AudioRepeatProbe {
 public:
  static constexpr size_t kStereoSamples = 256 * 2;

  struct Stats {
    uint32_t compared = 0;
    uint32_t repeats = 0;
    uint32_t strong = 0;
    float peak = 0;
  };

  void Add(std::span<const int16_t, kStereoSamples> samples) {
    Frame current;
    for (size_t i = 0; i < current.delta.size(); i += 2) {
      const size_t sample = i * 4;
      for (size_t channel = 0; channel < 2; ++channel) {
        const float delta = samples[sample + 8 + channel] - samples[sample + channel];
        current.delta[i + channel] = delta;
        current.energy += delta * delta;
      }
    }
    auto& previous = history_[next_];
    if (current.energy > kMinimumEnergy && previous.energy > kMinimumEnergy) {
      float dot = 0;
      for (size_t i = 0; i < current.delta.size(); ++i) {
        dot += current.delta[i] * previous.delta[i];
      }
      const float correlation = dot / std::sqrt(current.energy * previous.energy);
      ++stats_.compared;
      stats_.repeats += correlation > 0.95f;
      stats_.strong += correlation > 0.99f;
      if (correlation > stats_.peak) {
        stats_.peak = correlation;
      }
    }
    previous = current;
    next_ = (next_ + 1) % history_.size();
  }

  Stats TakeStats() { return std::exchange(stats_, {}); }

 private:
  // Four-sample differences suppress bass and fixed DC components.
  static constexpr size_t kDifferences = (256 / 4 - 1) * 2;
  static constexpr float kMinimumEnergy = 64.0f * 64.0f * kDifferences;
  struct Frame {
    std::array<float, kDifferences> delta{};
    float energy = 0;
  };

  std::array<Frame, 16> history_{};
  size_t next_ = 0;
  Stats stats_{};
};

}  // namespace wfc
