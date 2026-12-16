#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

/* What all of PicoPlus uses: its sizes, the menus' enumerations, which
 * presets store by index (append only), and the SIMD vectors the bank runs
 * on: eight partials at a time, one AVX register.
 */

#include <Dsp/Lfo.hpp>
#include <Dsp/Numeric.hpp>
#include <Dsp/Spectra.hpp>

#include <kfr/base.hpp>
#include <kfr/math.hpp>

#include <array>
#include <cstddef>
#include <numbers>

namespace picoplus
{
using synthimi::finite;
using synthimi::sane;
using synthimi::saneEnum;
using synthimi::Lfo;
using synthimi::LfoShape;
using synthimi::kLfoShapeCount;

inline constexpr float kPi = std::numbers::pi_v<float>;
inline constexpr double kTwoPiD = 2. * std::numbers::pi;

inline constexpr int kMaxVoices = 16;
//! Harmonics of a spectrum, as the shared banks hold them
inline constexpr int kHarmonics = synthimi::spectra::kTopHarmonic;
//! Partials processed together: one AVX register of floats
inline constexpr int kW = 8;
//! The oscillators of a voice's unison copies: 256 harmonics times 2, or 128
//! times 4. Then one block more, for the resonance's sine.
inline constexpr int kCopySlots = 512;
inline constexpr int kResoSlot = kCopySlots;
inline constexpr int kSlots = kCopySlots + kW;
inline constexpr int kBlocks = kSlots / kW;
static_assert(kSlots % kW == 0 && kCopySlots % kW == 0);
//! Samples per control period: the spectrum, the envelopes and the targets
//! of the partials are computed this often, and ramped in between
inline constexpr int kCtrl = 32;
inline constexpr int kDrawBars = 64;
inline constexpr int kLfos = 4;
inline constexpr int kMaxUnison = 4;
//! The frames of a built-in bank
inline constexpr int kBankFrames = synthimi::spectra::kBankFrames;

using vf = kfr::vec<float, kW>;

// ---- menus: stored by index in presets, append only ----------------------

//! What a source plays: the shared families of spectra, in their order, then
//! those only additive synthesis has, then a drawing and a sound file
enum class SourceId : int
{
  SineSaw,
  Shapes,
  SquareSaw,
  PulseWidth,
  Sync,
  Partials,
  HarmonicSweep,
  Organ,
  Glass,
  Comb,
  Fold,
  Digital,
  PhaseDist,
  Fm,
  Vowels,
  Brass,
  Reeds,
  Strings,
  Voices,
  Keys,
  Plucked,
  Winds,
  Mallets,
  // Additive only
  Bumps,
  Drawbars,
  Bell,
  // The user's
  Draw,
  Sample
};
inline constexpr int kSourceCount = 28;
static_assert(int(SourceId::Mallets) + 1 == synthimi::spectra::kShapeCount);
static_assert(int(SourceId::Sample) + 1 == kSourceCount);
//! The built-in banks: every source but Draw and Sample
inline constexpr int kBuiltinCount = int(SourceId::Draw);

enum class ScanLoop : int
{
  Off,
  Loop,
  BackAndForth
};
inline constexpr int kScanLoopCount = 3;

enum class PhaseMode : int
{
  Aligned,
  Spread,
  Random
};
inline constexpr int kPhaseModeCount = 3;

enum class FilterMode : int
{
  Off,
  LowPass,
  HighPass,
  BandPass,
  Notch,
  Comb,
  Phaser
};
inline constexpr int kFilterModeCount = 7;

enum class StereoMode : int
{
  OddEven,
  Random,
  Rising,
  Unison
};
inline constexpr int kStereoModeCount = 4;

//! What an LFO moves
enum class ModTarget : int
{
  Off,
  Pitch,
  Morph,
  FrameA,
  FrameB,
  Cutoff,
  Resonance,
  Warp,
  Vowel,
  Tilt,
  Width,
  Level,
  Harmonize
};
inline constexpr int kModTargetCount = 13;

//! What channel pressure, or CC 74, moves
enum class ExprTarget : int
{
  Off,
  Morph,
  Cutoff,
  Vowel,
  FrameA,
  Noise,
  Shimmer,
  Harmonize
};
inline constexpr int kExprTargetCount = 8;

//! What Harmonize draws the partials to: notes above the played one
enum class Chord : int
{
  Octaves,
  Fifths,
  Major,
  Minor,
  Sus4,
  Major7,
  Minor7,
  Dominant7,
  Pentatonic,
  WholeTone,
  Diminished
};
inline constexpr int kChordCount = 11;

//! Each chord's notes, in semitones above the played one within an octave,
//! the first 0; then -1
inline constexpr std::array<std::array<int, 7>, kChordCount> kChordNotes{{
    {0, -1, -1, -1, -1, -1, -1},
    {0, 7, -1, -1, -1, -1, -1},
    {0, 4, 7, -1, -1, -1, -1},
    {0, 3, 7, -1, -1, -1, -1},
    {0, 5, 7, -1, -1, -1, -1},
    {0, 4, 7, 11, -1, -1, -1},
    {0, 3, 7, 10, -1, -1, -1},
    {0, 4, 7, 10, -1, -1, -1},
    {0, 2, 4, 7, 9, -1, -1},
    {0, 2, 4, 6, 8, 10, -1},
    {0, 3, 6, 9, -1, -1, -1},
}};

enum class PlayMode : int
{
  Poly,
  Mono,
  Legato
};
inline constexpr int kPlayModeCount = 3;

// ---- depths -----------------------------------------------------------
inline constexpr float kModPitch = 12.f;  // semitones at depth 1, squared
inline constexpr float kModCutoff = 48.f; // semitones at depth 1
inline constexpr float kModTilt = 12.f;   // dB per octave at depth 1

//! The level of every frame of a spectrum: its partials' squared amplitudes
//! sum to this, the power of a sine of amplitude 1, so that frames, morphs
//! and banks change the timbre and not the loudness
inline constexpr float kSpectrumPower = 0.5f;

//! MIDI note to Hz
[[nodiscard]] inline double mtof(double note) noexcept
{
  return 440. * std::exp2((note - 69.) / 12.);
}
}
