#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

/* What shapes PicoPlus's spectrum, as gains on its partials, eight at a time:
 * the spectral filter and the formant, in Hz, after the partials'
 * frequencies, so that they stay where they are when the pitch moves; the
 * band limit; the tilt.
 *
 * Everything is a function of the partial's frequency in octaves (log2 Hz):
 * a filter's slope is a straight line there. None of it has a phase: a sweep
 * moves levels, never folds anything over, and cannot alias.
 */

#include <PicoPlus/Dsp/Base.hpp>

#include <algorithm>
#include <cmath>

namespace picoplus::shaping
{
//! 20 log10(2): dB per octave to a power of two
inline constexpr float kDbPerOct = 6.0206f;

//! 2^x, its argument bounded so that it never overflows
inline vf exp2c(vf x) noexcept
{
  return kfr::exp2(kfr::min(kfr::max(x, vf(-60.f)), vf(60.f)));
}

//! 2^x for |x| up to half an octave, by its series to the fourth order:
//! within 4e-5 there, 1e-8 under a tenth of an octave
inline vf exp2Small(vf x) noexcept
{
  const vf y = x * 0.69314718f;
  return 1.f + y * (1.f + y * (0.5f + y * (1.f / 6.f + y * (1.f / 24.f))));
}

//! The spectral filter's settings for one control period
struct Filter
{
  FilterMode mode{FilterMode::Off};
  float lfc{13.f};        // log2 of the cutoff, Hz
  float order{4.f};       // the slope in dB per octave, over 6
  float peak{1.f};        // the resonance's gain at the cutoff
  float sigma2{0.18f};    // twice the squared width of the resonance, octaves
  float sharp{2.f};       // a comb's or a phaser's teeth

  [[nodiscard]] static Filter
  make(FilterMode mode, float cutoffHz, float resonance, float slope) noexcept
  {
    Filter f;
    f.mode = mode;
    f.lfc = std::log2(std::max(cutoffHz, 1.f));
    f.order = slope / 6.f;
    // Up to +24 dB at the cutoff, narrower as it rises
    f.peak = std::pow(10.f, 24.f * resonance / 20.f);
    const float width = 0.5f - 0.4f * resonance;
    f.sigma2 = 2.f * width * width;
    f.sharp = slope / 12.f;
    return f;
  }

  [[nodiscard]] vf resonanceAt(vf x) const noexcept
  {
    return 1.f + (peak - 1.f) * kfr::exp(-(x * x) / sigma2);
  }

  [[nodiscard]] vf lowPass(vf x) const noexcept
  {
    return 1.f / kfr::sqrt(1.f + exp2c(2.f * order * x));
  }
  [[nodiscard]] vf highPass(vf x) const noexcept
  {
    return 1.f / kfr::sqrt(1.f + exp2c(-2.f * order * x));
  }

  //! The gain at `lf`, log2 Hz
  [[nodiscard]] vf gain(vf lf) const noexcept
  {
    const vf x = lf - lfc;
    switch(mode)
    {
      default:
      case FilterMode::Off:
        return vf(1.f);
      case FilterMode::LowPass:
        return lowPass(x) * resonanceAt(x);
      case FilterMode::HighPass:
        return highPass(x) * resonanceAt(x);
      case FilterMode::BandPass:
        // Both halves are -3 dB at the cutoff: twice them peaks at 1
        return 2.f * lowPass(x) * highPass(x) * resonanceAt(x);
      case FilterMode::Notch:
        return kfr::max(vf(0.f), 1.f - 2.f * lowPass(x) * highPass(x));
      case FilterMode::Comb: {
        // Teeth at every multiple of the cutoff; the slope sharpens them
        const vf c = 0.5f + 0.5f * kfr::cos(2.f * kPi * exp2c(x));
        const vf safe = kfr::max(c, vf(1e-12f));
        return kfr::select(c > 1e-9f, kfr::exp2(sharp * kfr::log2(safe)), vf(0.f));
      }
      case FilterMode::Phaser: {
        // Four notches an octave apart from the cutoff, narrower as the
        // slope rises
        const float s = 0.25f * std::sqrt(24.f / std::max(order * 6.f, 6.f));
        const float s2 = 2.f * s * s;
        vf g = vf(1.f);
        for(int k = 0; k < 4; k++)
        {
          const vf d = x - float(k);
          g *= 1.f - kfr::exp(-(d * d) / s2);
        }
        return g;
      }
    }
  }
};

//! The vowel formant, in Hz: ViceVersa's five vowels' three formants
//! (spectra::kVowelFormants)
struct Formant
{
  float depth{0.f};
  float shiftOct{0.f};
  float fk[3]{800.f, 1150.f, 2900.f};
  float wk2[3]{};
  static constexpr float gk[3] = {
      float(synthimi::spectra::kVowelLevels[0]), float(synthimi::spectra::kVowelLevels[1]),
      float(synthimi::spectra::kVowelLevels[2])};

  [[nodiscard]] static Formant make(float vowel, float shiftSemitones, float depth) noexcept
  {
    const auto& f = synthimi::spectra::kVowelFormants;
    Formant fm;
    fm.depth = std::clamp(depth, 0.f, 1.f);
    fm.shiftOct = shiftSemitones / 12.f;
    const float pos = std::clamp(vowel, 0.f, 1.f) * 4.f;
    const int a = std::min(3, int(pos));
    const float w = pos - float(a);
    for(int k = 0; k < 3; k++)
    {
      fm.fk[k] = float(f[a][k] + w * (f[a + 1][k] - f[a][k]));
      const float width = 60.f + 0.08f * fm.fk[k];
      fm.wk2[k] = 2.f * width * width;
    }
    return fm;
  }

  [[nodiscard]] vf gain(vf lf) const noexcept
  {
    if(depth <= 0.f)
      return vf(1.f);
    const vf f = exp2c(lf - shiftOct);
    vf v = vf(0.05f);
    for(int k = 0; k < 3; k++)
    {
      const vf d = f - fk[k];
      v += gk[k] * kfr::exp(-(d * d) / wk2[k]);
    }
    return (1.f - depth) + depth * v * (1.f / 1.05f);
  }
};

/*! The band limit: 1 up to 2 kHz under the top, then a raised cosine to 0 at
 *  min(0.45 fs, 20 kHz); so a preset has the same partials at any rate. And
 *  under 20 Hz, a fade to 0 at 10 Hz: nothing subsonic.
 */
struct BandLimit
{
  float lo{18000.f}, hi{20000.f};

  [[nodiscard]] static BandLimit make(double fs) noexcept
  {
    const float hi = float(std::min(0.45 * fs, 20000.));
    return {std::max(hi - 2000.f, 0.5f * hi), hi};
  }

  [[nodiscard]] vf gain(vf f) const noexcept
  {
    const vf t = kfr::min(kfr::max((f - lo) / (hi - lo), vf(0.f)), vf(1.f));
    const vf top = 0.5f + 0.5f * kfr::cos(kPi * t);
    const vf u = kfr::min(kfr::max((f - 10.f) * 0.1f, vf(0.f)), vf(1.f));
    return top * u * u * (3.f - 2.f * u);
  }
};

/*! Harmonize: each partial drawn towards the notes of a chord above the
 *  played one, in any octave. Between two of the chord's notes a partial
 *  goes to t^k / (t^k + (1 - t)^k) of the way, t where it was: k = 1 at 0
 *  leaves it there, k grows with the amount until, at 1, every partial is on
 *  the nearer note. Continuous for any amount under 1: a sweep of Warp, or
 *  of the amount, glides the partials rather than jumping them.
 */
struct Harmonizer
{
  //! For each semitone above a note: the chord's note at or under it, and
  //! how far the next one is
  std::array<float, 12> lo{}, span{};
  float k{1.f};

  [[nodiscard]] static Harmonizer make(Chord chord, float amount) noexcept
  {
    Harmonizer h;
    const auto& notes = kChordNotes[std::size_t(saneEnum(chord, kChordCount))];
    for(int j = 0; j < 12; j++)
    {
      int below = 0, above = 12;
      for(int n : notes)
      {
        if(n < 0)
          break;
        if(n <= j)
          below = std::max(below, n);
        else
          above = std::min(above, n);
      }
      h.lo[std::size_t(j)] = float(below);
      h.span[std::size_t(j)] = float(above - below);
    }
    h.k = 1.f / (1.f - 0.97f * std::clamp(amount, 0.f, 1.f));
    return h;
  }

  //! The octaves to add to partials `oct` octaves above the played note
  [[nodiscard]] vf offset(vf oct) const noexcept
  {
    const vf x = 12.f * oct;
    const vf pc = x - 12.f * kfr::floor(x * (1.f / 12.f));
    vf lov, spanv;
    for(std::size_t i = 0; i < std::size_t(kW); i++)
    {
      const auto j = std::size_t(std::clamp(int(pc[i]), 0, 11));
      lov[i] = lo[j];
      spanv[i] = span[j];
    }
    const vf t = kfr::min(kfr::max((pc - lov) / spanv, vf(1e-6f)), vf(1.f - 1e-6f));
    const vf e = kfr::min(
        kfr::max(k * (kfr::log2(1.f - t) - kfr::log2(t)), vf(-60.f)), vf(60.f));
    const vf s = 1.f / (1.f + kfr::exp2(e));
    return (lov + spanv * s - pc) * (1.f / 12.f);
  }
};
}
