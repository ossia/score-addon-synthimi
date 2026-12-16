#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace synthimi
{
//! The shortest attack, so that a 0 does not click
inline constexpr double kMinAttack = 0.001;

//! Attack linear, decay and release exponential (-40 dB in their time).
//! Advanced once per control period, the same for every voice.
struct Adsr
{
  //! What a stage does in one control period: the same for every voice
  struct Rates
  {
    float attack, decay, sustain, release; // a step, two factors, a level

    [[nodiscard]] static Rates
    make(float a, float d, float s, float r, int n, double fs) noexcept
    {
      return {
          float(n / (std::max(double(a), kMinAttack) * fs)),
          float(std::exp(-4.6 * n / std::max(d * fs, 1.))), s,
          float(std::exp(-4.6 * n / std::max(r * fs, 1.)))};
    }
  };

  enum Stage : std::uint8_t
  {
    Idle,
    Attack,
    Decay,
    Release
  } stage{Idle};
  float value{0.f};

  void on() noexcept { stage = Attack; }
  void off() noexcept
  {
    if(stage != Idle)
      stage = Release;
  }
  void reset() noexcept
  {
    stage = Idle;
    value = 0.f;
  }
  [[nodiscard]] bool idle() const noexcept { return stage == Idle; }

  void advance(const Rates& r) noexcept
  {
    switch(stage)
    {
      case Idle:
        return;
      case Attack:
        value += r.attack;
        if(value >= 1.f)
        {
          value = 1.f;
          stage = Decay;
        }
        return;
      case Decay:
        value = r.sustain + (value - r.sustain) * r.decay;
        return;
      case Release:
        value *= r.release;
        if(value < 1e-4f)
          reset();
        return;
    }
  }
};
}
