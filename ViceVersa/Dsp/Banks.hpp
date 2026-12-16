#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

/* The built-in wave banks, sixteen frames each. A frame position sweeps from
 * the first frame to the last; every frame is at the same RMS level, so a
 * sweep changes the timbre and not the loudness.
 *
 * Most are computed here. The instrument banks (Brass to Mallets) are the
 * spectra of single cycles taken through recorded notes, as the Prophet VS's
 * instrument waves were: see Dsp/Spectra.hpp, Dsp/SampledBanks.hpp and
 * tools/extract_waves.py.
 * Noise is no table: white noise, its frame position darkening it.
 */

#include <ViceVersa/Dsp/Wavetable.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

namespace viceversa
{
enum class BankId : int
{
  // Basic shapes
  SineSaw,
  Shapes,
  SquareSaw,
  PulseWidth,
  Sync,
  // Spectra
  Partials,
  HarmonicSweep,
  Organ,
  Glass,
  Comb,
  // Distortions
  Fold,
  Digital,
  PhaseDist,
  Fm,
  // Voice
  Vowels,
  // Resynthesised from recordings
  Brass,
  Reeds,
  Strings,
  Voices,
  Keys,
  Plucked,
  Winds,
  Mallets,
  // No table
  Noise
};
inline constexpr int kBankCount = 24;
static_assert(int(BankId::Noise) + 1 == kBankCount);
static_assert(int(BankId::Noise) == synthimi::spectra::kShapeCount);
static_assert(int(BankId::Mallets) == int(synthimi::spectra::Shape::Mallets));
inline constexpr int kBankFrames = synthimi::spectra::kBankFrames;

namespace banks
{
//! The spectrum of `id` at position m in [0, 1]: every bank but Noise is one
//! of the shared families, in the same order
[[nodiscard]] inline Spectrum frame(BankId id, double m)
{
  if(id == BankId::Noise)
    return Spectrum{};
  return synthimi::spectra::frame(synthimi::spectra::Shape(int(id)), m);
}

[[nodiscard]] inline Bank build(BankId id)
{
  if(id == BankId::Noise)
    return Bank::noiseBank(kBankFrames);
  std::vector<Spectrum> frames;
  frames.reserve(kBankFrames);
  for(int f = 0; f < kBankFrames; f++)
    frames.push_back(frame(id, double(f) / double(kBankFrames - 1)));
  // All at the RMS of a sine of amplitude 0.7
  return Bank(frames, 0.5);
}
}

//! Built once per process, on first use (in prepare(), not on the audio thread)
inline const std::array<Bank, kBankCount>& builtinBanks()
{
  static const std::array<Bank, kBankCount> banks = [] {
    std::array<Bank, kBankCount> b;
    for(int i = 0; i < kBankCount; i++)
      b[std::size_t(i)] = banks::build(BankId(i));
    return b;
  }();
  return banks;
}
}
