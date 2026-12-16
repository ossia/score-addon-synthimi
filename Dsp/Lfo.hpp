#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

/* A voice's LFO, shared by ViceVersa and PicoPlus: scalar, at control rate.
 * Each synth has its own targets and depths; the shapes are the same. A note
 * starts it at its phase; Random holds a new value each cycle, its own per
 * LFO and per voice.
 */

#include <cmath>
#include <cstdint>
#include <numbers>

namespace synthimi
{
// Stored by index in presets: append only
enum class LfoShape : int
{
  Triangle,
  Sine,
  Square,
  SawUp,
  SawDown,
  Random
};
inline constexpr int kLfoShapeCount = 6;

//! One LFO of one voice
struct Lfo
{
  double phase{0.};
  float held{0.f};
  std::uint32_t rng{0x9E3779B9u};

  void start(float startPhase, std::uint32_t seed) noexcept
  {
    phase = startPhase;
    rng = seed | 1u;
    held = random();
  }

  //! Uniform in [-1, 1)
  float random() noexcept
  {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return float(rng >> 8) / 8388608.f - 1.f;
  }

  //! The value at the current phase, in [-1, 1], then the phase moves on by
  //! `advance` cycles
  float tick(LfoShape shape, double advance) noexcept
  {
    constexpr float twoPi = 2.f * std::numbers::pi_v<float>;
    const float p = float(phase);
    float v = 0.f;
    switch(shape)
    {
      default:
      case LfoShape::Triangle:
        // From the middle, rising: a quarter of a cycle behind is the
        // diamond's edge with the other axis
        v = p < 0.25f ? 4.f * p : p < 0.75f ? 2.f - 4.f * p : 4.f * p - 4.f;
        break;
      case LfoShape::Sine:
        v = std::sin(twoPi * p);
        break;
      case LfoShape::Square:
        v = p < 0.5f ? 1.f : -1.f;
        break;
      case LfoShape::SawUp:
        v = 2.f * p - 1.f;
        break;
      case LfoShape::SawDown:
        v = 1.f - 2.f * p;
        break;
      case LfoShape::Random:
        v = held;
        break;
    }
    phase += advance;
    if(phase >= 1.)
    {
      phase -= std::floor(phase);
      held = random();
    }
    return v;
  }
};
}
