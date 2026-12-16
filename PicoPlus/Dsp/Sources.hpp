#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

/* What a source of PicoPlus plays: for each of its 256 harmonics, a level,
 * how far its frequency is from n f0 (in octaves), and how noisy it is.
 *
 * Only magnitudes are kept. The phases are the bank's own (PicoPlusDsp.hpp),
 * the same whatever the source: a morph between two sources, or a frame
 * sweep, never cancels a partial.
 *
 * - The built-in banks: sixteen frames each, every frame at the same power.
 *   Most are the shared families of spectra (Dsp/Spectra.hpp), ViceVersa's
 *   banks; three only make sense additively: Bumps, Drawbars and Bell.
 * - Draw: 64 bars, then the slope of the last eight, continued.
 * - Sample: a sound file's analysis (Analysis.hpp), frame by frame.
 */

#include <PicoPlus/Dsp/Base.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace picoplus
{
//! A sound file's harmonics, frame by frame: what Sample plays
struct Analysis
{
  int frames{0};
  double hop{0.01};     // seconds between frames
  double f0{261.63};    // the detected or forced fundamental, Hz
  int root{60};         // the MIDI note the harmonics are measured from
  bool pitched{false};  // a fundamental was found, or forced
  //! [frame * kHarmonics + n - 1]: the level, normalised so that the loudest
  //! frame has kSpectrumPower
  std::vector<float> amp;
  //! The frequency, in tenths of a cent from n times the root's
  std::vector<std::int16_t> tenths;
  //! How much of the energy around the harmonic is noise, 0..255
  std::vector<std::uint8_t> noise;

  [[nodiscard]] double duration() const noexcept { return frames * hop; }
};

//! One source, read at one position: what the voice's spectrum starts from
struct Spec
{
  std::array<float, kHarmonics> amp{};
  std::array<float, kHarmonics> loct{};  // log2 of the frequency over n f0
  std::array<float, kHarmonics> kappa{}; // noisiness, 0..1
  bool inharmonic{false};
  bool noisy{false};
};

//! A built-in bank: kBankFrames frames of kHarmonics levels; for the
//! inharmonic ones, where each partial is
struct MagBank
{
  std::array<std::array<float, kHarmonics>, kBankFrames> amp{};
  std::array<std::array<float, kHarmonics>, kBankFrames> loct{};
  bool inharmonic{false};
};

namespace banks
{
//! Every frame at kSpectrumPower; a silent one left silent
inline void normalise(std::array<float, kHarmonics>& a) noexcept
{
  double e = 0.;
  for(float x : a)
    e += double(x) * x;
  if(e <= 1e-20)
    return;
  const float g = float(std::sqrt(kSpectrumPower / e));
  for(float& x : a)
    x *= g;
}

//! A comb in log frequency: the count of bumps rising with the frame,
//! after Plaits' additive model, its levels falling as 1/sqrt(n)
inline void bumps(MagBank& b)
{
  for(int f = 0; f < kBankFrames; f++)
  {
    const double m = double(f) / (kBankFrames - 1);
    const double density = 0.5 + 7.5 * m * m;
    for(int n = 1; n <= kHarmonics; n++)
    {
      const double c = 0.5 + 0.5 * std::cos(kTwoPiD * density * std::log2(double(n)));
      b.amp[f][n - 1] = float(c * c / std::sqrt(double(n)));
    }
  }
}

/*! The nine drawbars of a tonewheel organ, at their footages from the 8'
 *  (the played note): 16', 5 1/3', 8', 4', 2 2/3', 2', 1 3/5', 1 1/3', 1'.
 *  A drawbar out by d of 8 steps is 3 dB per step below fully out. The
 *  frames go from a flute to the full organ.
 */
inline void drawbars(MagBank& b)
{
  static constexpr double ratio[9] = {0.5, 1.5, 1., 2., 3., 4., 5., 6., 8.};
  static constexpr int regs[kBankFrames][9] = {
      {0, 0, 8, 0, 0, 0, 0, 0, 0}, {0, 0, 8, 8, 0, 0, 0, 0, 0},
      {0, 0, 8, 0, 8, 0, 0, 0, 0}, {8, 0, 8, 0, 0, 0, 0, 0, 0},
      {8, 8, 8, 0, 0, 0, 0, 0, 0}, {0, 0, 8, 8, 8, 0, 0, 0, 0},
      {6, 8, 8, 6, 0, 0, 0, 0, 0}, {0, 0, 8, 0, 8, 0, 8, 0, 0},
      {8, 0, 8, 0, 0, 0, 0, 0, 8}, {0, 0, 8, 8, 8, 8, 0, 0, 0},
      {8, 8, 8, 8, 0, 0, 0, 0, 0}, {0, 0, 6, 8, 7, 6, 5, 4, 0},
      {8, 8, 8, 0, 0, 0, 0, 0, 8}, {8, 8, 8, 8, 8, 0, 0, 0, 0},
      {8, 8, 8, 8, 8, 8, 0, 0, 8}, {8, 8, 8, 8, 8, 8, 8, 8, 8}};
  b.inharmonic = true;
  for(int f = 0; f < kBankFrames; f++)
    for(int k = 0; k < 9; k++)
    {
      // Partial k + 1 at its footage: n = k + 1, ratio / n from n f0
      const int d = regs[f][k];
      b.amp[f][k] = d > 0 ? float(std::pow(10., -3. * (8 - d) / 20.)) : 0.f;
      b.loct[f][k] = float(std::log2(ratio[k] / double(k + 1)));
    }
}

/*! Risset's bell (Introductory Catalogue of Computer Synthesized Sounds,
 *  1969, #430): eleven partials, two pairs a few hertz apart, here a few
 *  cents; the frames fade it into the modes of a free bar (Fletcher and
 *  Rossing), as on a glockenspiel or a vibraphone.
 */
inline void bell(MagBank& b)
{
  static constexpr double risset[11] = {0.56, 0.563, 0.92, 0.926, 1.19, 1.7,
                                        2.,   2.74,  3.,   3.76,  4.07};
  static constexpr double rissetAmp[11] = {1., 0.67, 1., 1.8, 2.67, 1.67,
                                           1.46, 1.33, 1.33, 1., 1.33};
  // Free-free bar: (2k + 1)^2 / 9 for the k-th mode, near enough
  static constexpr double bar[8] = {1., 2.756, 5.404, 8.933, 13.344, 18.638, 24.814, 31.871};
  b.inharmonic = true;
  for(int f = 0; f < kBankFrames; f++)
  {
    const double m = double(f) / (kBankFrames - 1);
    for(int k = 0; k < 11; k++)
    {
      b.amp[f][k] = float((1. - m) * rissetAmp[k]);
      b.loct[f][k] = float(std::log2(risset[k] / double(k + 1)));
    }
    for(int k = 0; k < 8; k++)
    {
      const int n = 12 + k;
      b.amp[f][n - 1] = float(m * 2. / (k + 1.));
      b.loct[f][n - 1] = float(std::log2(2. * bar[k] / double(n)));
    }
  }
}

[[nodiscard]] inline MagBank build(SourceId id)
{
  MagBank b;
  switch(id)
  {
    case SourceId::Bumps:
      bumps(b);
      break;
    case SourceId::Drawbars:
      drawbars(b);
      break;
    case SourceId::Bell:
      bell(b);
      break;
    default:
      for(int f = 0; f < kBankFrames; f++)
      {
        const auto s = synthimi::spectra::frame(
            synthimi::spectra::Shape(int(id)), double(f) / (kBankFrames - 1));
        for(int n = 0; n < kHarmonics; n++)
          b.amp[f][n] = float(std::abs(s[std::size_t(n)]));
      }
      break;
  }
  for(auto& fr : b.amp)
    normalise(fr);
  return b;
}
}

//! Built once per process, on first use: in prepare(), never on the audio
//! thread
inline const std::array<MagBank, kBuiltinCount>& builtinBanks()
{
  static const auto banks = [] {
    auto b = std::make_unique<std::array<MagBank, kBuiltinCount>>();
    for(int i = 0; i < kBuiltinCount; i++)
      (*b)[std::size_t(i)] = banks::build(SourceId(i));
    return b;
  }();
  return *banks;
}

/*! A drawing's 64 bars, each 0..1 (0 silent, then -60 dB to 0 dB), as a
 *  spectrum. Above the 64th harmonic the slope of the last eight bars goes
 *  on, at least 3 dB per octave down, if two of them sound: a drawn
 *  spectrum is not cut off at 64 f0.
 */
inline void decodeDraw(const std::array<float, kDrawBars>& bars, std::array<float, kHarmonics>& out) noexcept
{
  out.fill(0.f);
  for(int k = 0; k < kDrawBars; k++)
  {
    const float v = std::clamp(bars[std::size_t(k)], 0.f, 1.f);
    out[std::size_t(k)] = v > 0.f ? std::pow(10.f, 3.f * (v - 1.f)) : 0.f;
  }
  // Least squares of dB against log2(n), over the last eight bars that sound
  double sx = 0., sy = 0., sxx = 0., sxy = 0.;
  int count = 0;
  for(int k = kDrawBars - 8; k < kDrawBars; k++)
  {
    const float a = out[std::size_t(k)];
    if(a <= 0.f)
      continue;
    const double x = std::log2(double(k + 1)), y = 20. * std::log10(double(a));
    sx += x;
    sy += y;
    sxx += x * x;
    sxy += x * y;
    count++;
  }
  if(count >= 2)
  {
    const double den = count * sxx - sx * sx;
    const double fit = den > 1e-12 ? (count * sxy - sx * sy) / den : 0.;
    // From where the drawing is at the 64th, on the line it draws; then down
    // at least 3 dB per octave
    const double at64 = (sy - fit * sx) / count + fit * std::log2(double(kDrawBars));
    const double slope = std::min(fit, -3.);
    for(int n = kDrawBars + 1; n <= kHarmonics; n++)
    {
      const double db = at64 + slope * std::log2(double(n) / kDrawBars);
      if(db < -120.)
        break;
      out[std::size_t(n - 1)] = float(std::pow(10., db / 20.));
    }
  }
  banks::normalise(out);
}

//! Where a position in [0, 1] is between two frames of `count`
struct FramePos
{
  int a{0}, b{0};
  float t{0.f};

  [[nodiscard]] static FramePos at(float pos, int count) noexcept
  {
    if(count <= 1)
      return {};
    const float x = std::clamp(pos, 0.f, 1.f) * float(count - 1);
    const int a = std::min(int(x), count - 2);
    return {a, a + 1, x - float(a)};
  }
};

/*! The noisiness of a partial mixed from two, `t` of the way from (a, ka)
 *  to (b, kb): each counts as much as its power does. A harmonic that is
 *  not there is all noise; mixed with one that is, it must not make it
 *  noisy.
 */
[[nodiscard]] inline float blendNoise(float a, float ka, float b, float kb, float t) noexcept
{
  const float pa = (1.f - t) * a * a, pb = t * b * b;
  const float p = pa + pb;
  return p > 0.f ? (pa * ka + pb * kb) / p : 0.f;
}

//! A built-in bank, read at `pos`
inline void read(const MagBank& b, float pos, Spec& out) noexcept
{
  const auto fp = FramePos::at(pos, kBankFrames);
  const auto& a = b.amp[std::size_t(fp.a)];
  const auto& c = b.amp[std::size_t(fp.b)];
  for(int n = 0; n < kHarmonics; n++)
    out.amp[std::size_t(n)] = a[std::size_t(n)] + fp.t * (c[std::size_t(n)] - a[std::size_t(n)]);
  out.inharmonic = b.inharmonic;
  if(b.inharmonic)
  {
    const auto& la = b.loct[std::size_t(fp.a)];
    const auto& lc = b.loct[std::size_t(fp.b)];
    for(int n = 0; n < kHarmonics; n++)
      out.loct[std::size_t(n)]
          = la[std::size_t(n)] + fp.t * (lc[std::size_t(n)] - la[std::size_t(n)]);
  }
  else
    out.loct.fill(0.f);
  out.kappa.fill(0.f);
  out.noisy = false;
}

/*! A sound file's analysis, read at `pos`. `keep` scales each harmonic's
 *  measured distance from n times the root: 0, harmonic; 1, as recorded,
 *  vibrato and inharmonicity included.
 *
 *  `formantKeep` is how much of the file's spectral envelope stays where it
 *  is in Hz when the note played, `lf0` (log2 of its fundamental), is not the
 *  file's root: at 0, harmonic n plays the file's harmonic n, and the
 *  formants move with the note; at 1, it plays the file's level at n f0,
 *  between the file's harmonics, so that a voice played an octave up keeps
 *  its vowel. The power is kept: fewer harmonics under the same envelope
 *  are each louder.
 */
inline void read(
    const Analysis& an, float pos, float keep, float formantKeep, float lf0, Spec& out) noexcept
{
  const auto fp = FramePos::at(pos, an.frames);
  const std::size_t ia = std::size_t(fp.a) * kHarmonics, ib = std::size_t(fp.b) * kHarmonics;
  const float tenthsToOct = keep / 12000.f;
  for(int n = 0; n < kHarmonics; n++)
  {
    const std::size_t i = std::size_t(n);
    out.amp[i] = an.amp[ia + i] + fp.t * (an.amp[ib + i] - an.amp[ia + i]);
    const float ca = an.tenths[ia + i], cb = an.tenths[ib + i];
    out.loct[i] = tenthsToOct * (ca + fp.t * (cb - ca));
    out.kappa[i] = blendNoise(
        an.amp[ia + i], an.noise[ia + i] * (1.f / 255.f), an.amp[ib + i],
        an.noise[ib + i] * (1.f / 255.f), fp.t);
  }
  out.inharmonic = keep > 0.f;
  out.noisy = true;

  // The played fundamental over the file's, as far as Formant Keep goes:
  // harmonic n reads the file at n r
  const float octaves = std::clamp(
      formantKeep * (lf0 - float(std::log2(mtof(an.root)))), -4.f, 4.f);
  if(!(std::abs(octaves) > 1e-4f))
    return;
  const float r = std::exp2(octaves);
  const float gain = std::sqrt(r);
  const std::array<float, kHarmonics> amp = out.amp, kappa = out.kappa;
  for(int n = 0; n < kHarmonics; n++)
  {
    const auto i = std::size_t(n);
    // Below the file's fundamental: its level; above its last harmonic:
    // nothing
    const float x = std::max(float(n + 1) * r - 1.f, 0.f);
    const int j = int(x);
    if(j >= kHarmonics - 1)
    {
      for(int k = n; k < kHarmonics; k++)
      {
        out.amp[std::size_t(k)] = 0.f;
        out.kappa[std::size_t(k)] = 0.f;
      }
      break;
    }
    const float t = x - float(j);
    const auto j0 = std::size_t(j), j1 = j0 + 1;
    out.amp[i] = gain * (amp[j0] + t * (amp[j1] - amp[j0]));
    out.kappa[i] = blendNoise(amp[j0], kappa[j0], amp[j1], kappa[j1], t);
  }
}
}
