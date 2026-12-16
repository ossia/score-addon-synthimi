/* SPDX-License-Identifier: GPL-3.0-or-later */

#include <PicoPlus/Dsp/Analysis.hpp>

#include <ossia/audio/fft.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace picoplus
{
namespace
{
//! How much a frame's levels may be raised to the power at its centre: where
//! its window was half silent, before an attack
constexpr double kMaxEnvelopeGain = 4.;

//! YIN's cumulative mean normalised difference over [1, tauMax] of a window
//! of w samples from x (which holds w + tauMax of them), into d
void cmnd(const float* x, int w, int tauMax, std::vector<double>& d)
{
  d.assign(std::size_t(tauMax + 1), 1.);
  double running = 0.;
  for(int tau = 1; tau <= tauMax; tau++)
  {
    double acc = 0.;
    for(int j = 0; j < w; j++)
    {
      const double e = double(x[j]) - double(x[j + tau]);
      acc += e * e;
    }
    running += acc;
    d[std::size_t(tau)] = running > 0. ? acc * tau / running : 1.;
  }
}

//! The minimum of d around `i`, by a parabola through it and its neighbours
double refine(const std::vector<double>& d, int i) noexcept
{
  if(i <= 0 || i + 1 >= int(d.size()))
    return i;
  const double a = d[std::size_t(i - 1)], b = d[std::size_t(i)], c = d[std::size_t(i + 1)];
  const double den = a - 2. * b + c;
  return den > 0. ? i + 0.5 * (a - c) / den : double(i);
}

//! The fundamental of x near `f`, within a semitone: the minimum of the plain
//! difference function there; 0 if x is silent
double track(std::span<const float> x, double rate, double f) noexcept
{
  const int lo = std::max(2, int(std::floor(rate / (f * 1.06))));
  const int hi = int(std::ceil(rate / (f / 1.06)));
  const int w = std::max(512, 2 * hi);
  if(int(x.size()) < w + hi + 1)
    return 0.;
  double energy = 0.;
  for(int j = 0; j < w; j++)
    energy += double(x[std::size_t(j)]) * x[std::size_t(j)];
  if(energy < 1e-9 * w)
    return 0.;
  std::vector<double> d(std::size_t(hi + 2), 0.);
  int best = -1;
  for(int tau = lo - 1; tau <= hi + 1; tau++)
  {
    double acc = 0.;
    for(int j = 0; j < w; j++)
    {
      const double e = double(x[std::size_t(j)]) - double(x[std::size_t(j + tau)]);
      acc += e * e;
    }
    d[std::size_t(tau)] = acc;
  }
  for(int tau = lo; tau <= hi; tau++)
    if(best < 0 || d[std::size_t(tau)] < d[std::size_t(best)])
      best = tau;
  // Not a clear dip: no periodicity there
  if(best < 0 || d[std::size_t(best)] > 0.5 * energy)
    return 0.;
  return rate / refine(d, best);
}
}

double yin(std::span<const float> x, double rate, double fmin, double fmax) noexcept
{
  const int tauMin = std::max(2, int(std::floor(rate / fmax)));
  const int tauMax = int(std::ceil(rate / fmin));
  const int w = int(x.size()) - tauMax - 1;
  if(w < tauMax)
    return 0.;
  double energy = 0.;
  for(int j = 0; j < w; j++)
    energy += double(x[std::size_t(j)]) * x[std::size_t(j)];
  if(energy < 1e-9 * w)
    return 0.;
  std::vector<double> d;
  cmnd(x.data(), w, tauMax, d);
  // The first dip under the threshold, down to its bottom
  int found = -1;
  for(int tau = tauMin; tau <= tauMax; tau++)
    if(d[std::size_t(tau)] < 0.15)
    {
      while(tau + 1 <= tauMax && d[std::size_t(tau + 1)] < d[std::size_t(tau)])
        tau++;
      found = tau;
      break;
    }
  if(found < 0)
  {
    // Else the deepest, if it is deep enough
    int best = tauMin;
    for(int tau = tauMin; tau <= tauMax; tau++)
      if(d[std::size_t(tau)] < d[std::size_t(best)])
        best = tau;
    if(d[std::size_t(best)] > 0.35)
      return 0.;
    found = best;
  }
  return rate / refine(d, found);
}

std::shared_ptr<const Analysis>
analyse(std::span<const float> mono, double rate, int root)
{
  auto an = std::make_shared<Analysis>();
  if(!(rate > 0.) || !finite(rate))
    rate = 48000.;
  const std::size_t len = std::min(
      mono.size(), std::size_t(kMaxAnalysisSeconds * rate));
  const std::span<const float> x = mono.first(len);
  const double hop = std::max(1., std::round(kAnalysisHop * rate));
  an->hop = hop / rate;

  // 1. The fundamental, from the loudest second
  double f0 = 0.;
  if(root >= 0 && root <= 127)
  {
    an->root = root;
    an->pitched = true;
    f0 = mtof(root);
  }
  else if(len > 0)
  {
    const std::size_t block = 1024;
    const std::size_t blocks = (len + block - 1) / block;
    std::vector<double> e(blocks, 0.);
    for(std::size_t i = 0; i < len; i++)
      e[i / block] += double(x[i]) * x[i];
    const std::size_t span = std::max<std::size_t>(1, std::size_t(rate / block));
    std::size_t start = 0;
    double best = -1., acc = 0.;
    for(std::size_t i = 0; i < blocks; i++)
    {
      acc += e[i];
      if(i >= span)
        acc -= e[i - span];
      if(acc > best)
      {
        best = acc;
        start = i + 1 >= span ? i + 1 - span : 0;
      }
    }
    const std::size_t from = start * block;
    const std::size_t to = std::min(len, from + std::size_t(rate));
    const std::size_t need = std::size_t(3. * rate / 40.) + 2;
    std::vector<double> found;
    const std::size_t step = std::max<std::size_t>(1, (to - from) / 20);
    int tries = 0;
    for(std::size_t at = from; tries < 20 && at + need <= len; at += step, tries++)
      if(const double f = yin(x.subspan(at, need), rate, 40., 2000.); f > 0.)
        found.push_back(f);
    if(!found.empty() && found.size() * 10 >= std::size_t(tries) * 3)
    {
      std::nth_element(found.begin(), found.begin() + found.size() / 2, found.end());
      f0 = found[found.size() / 2];
      an->pitched = true;
      an->root = std::clamp(int(std::lround(69. + 12. * std::log2(f0 / 440.))), 0, 127);
    }
  }
  if(!(f0 > 0.))
  {
    an->root = 60;
    f0 = mtof(60);
  }
  an->f0 = f0;
  const double ref = mtof(an->root);

  // 2-3. Frame by frame
  const int frames = len > 0 ? int(std::min<double>(double(len - 1) / hop + 1., kMaxAnalysisSeconds / kAnalysisHop)) : 0;
  an->frames = frames;
  an->amp.assign(std::size_t(frames) * kHarmonics, 0.f);
  an->tenths.assign(std::size_t(frames) * kHarmonics, 0);
  an->noise.assign(std::size_t(frames) * kHarmonics, 0);
  if(frames == 0)
    return an;

  std::size_t n = 2048;
  while(double(n) < 8. * rate / f0 && n < 32768)
    n *= 2;
  const std::size_t m = 2 * n;
  ossia::fft fft{m};
  std::vector<double> win(n);
  double winSum = 0., winPower = 0.;
  for(std::size_t i = 0; i < n; i++)
  {
    win[i] = 0.5 - 0.5 * std::cos(kTwoPiD * double(i) / double(n));
    winSum += win[i];
    winPower += win[i] * win[i];
  }
  std::vector<double> power(m / 2 + 1);
  const std::size_t trackLen = std::size_t(3. * rate / f0 * 1.06) + 1024;

  double local = f0;
  std::vector<double> followed;
  followed.reserve(std::size_t(frames));
  for(int fr = 0; fr < frames; fr++)
  {
    const double centre = fr * hop;
    if(an->pitched)
    {
      const auto at = std::size_t(std::max(0., centre - 0.5 * double(trackLen)));
      if(at + trackLen <= len)
        if(const double f = track(x.subspan(at, trackLen), rate, local); f > 0.)
          if(std::abs(std::log2(f / local)) < 1. / 12.)
          {
            local = f;
            followed.push_back(f);
          }
    }

    auto* in = fft.input();
    for(std::size_t i = 0; i < m; i++)
      in[i] = 0;
    // The window's power, outside the file silent
    double seen = 0.;
    for(std::size_t i = 0; i < n; i++)
    {
      const double t = centre - 0.5 * double(n) + double(i);
      if(t >= 0. && t < double(len))
      {
        const double s = win[i] * x[std::size_t(t)];
        in[i] = ossia::fft_real(s);
        seen += s * s;
      }
    }
    seen /= winPower;

    // What the file's power is right there: over whole periods, at least a
    // hop's worth, or a hop if it is not pitched. The window, eight periods
    // long or more, smears an attack over tens of milliseconds, before it as
    // much as after; the frame's levels are scaled to the power here, so that
    // a pluck starts when it does, at once.
    double here = 0.;
    {
      const double period = an->pitched ? rate / local : hop;
      const double span = period * std::max(1., std::round(hop / period));
      const double from = centre - 0.5 * span;
      const auto a = std::size_t(std::clamp(from, 0., double(len)));
      const auto b = std::size_t(std::clamp(from + span, 0., double(len)));
      for(std::size_t i = a; i < b; i++)
        here += double(x[i]) * x[i];
      here /= span;
    }
    const double envelope
        = seen > 1e-20 ? std::min(std::sqrt(here / seen), kMaxEnvelopeGain) : 1.;
    const auto* out = fft.execute();
    for(std::size_t k = 0; k <= m / 2; k++)
      power[k] = double(out[k][0]) * out[k][0] + double(out[k][1]) * out[k][1];

    const double binHz = rate / double(m);
    const std::size_t base = std::size_t(fr) * kHarmonics;
    for(int h = 1; h <= kHarmonics; h++)
    {
      const double fh = h * local;
      if(fh > 0.45 * rate)
        break;
      const double kc = fh / binHz;
      const double half = std::max(2., 0.33 * local / binHz);
      const int lo = std::max(1, int(std::floor(kc - half)));
      const int hi = std::min(int(m / 2) - 1, int(std::ceil(kc + half)));
      if(lo > hi)
        break;
      int peak = lo;
      for(int k = lo; k <= hi; k++)
        if(power[std::size_t(k)] > power[std::size_t(peak)])
          peak = k;
      if(power[std::size_t(peak)] <= 1e-30)
        continue;
      const double a = 0.5 * std::log(std::max(power[std::size_t(peak - 1)], 1e-300));
      const double b = 0.5 * std::log(power[std::size_t(peak)]);
      const double c = 0.5 * std::log(std::max(power[std::size_t(peak + 1)], 1e-300));
      const double den = a - 2. * b + c;
      const double p = den < 0. ? std::clamp(0.5 * (a - c) / den, -0.5, 0.5) : 0.;
      const double mag = std::exp(b - 0.25 * (a - c) * p);
      const double amp = 2. * mag / winSum;
      const double freq = (peak + p) * binHz;
      const std::size_t i = base + std::size_t(h - 1);
      an->amp[i] = float(amp);
      an->tenths[i] = std::int16_t(std::clamp(
          std::lround(12000. * std::log2(freq / (h * ref))), -12000L, 12000L));

      // The share of the band around the harmonic outside its main lobe:
      // the Hann window's is two bins either side, four once zero-padded
      const int bandLo = std::max(1, int(std::ceil((h - 0.5) * local / binHz)));
      const int bandHi = std::min(int(m / 2), int(std::floor((h + 0.5) * local / binHz)));
      double band = 0., lobe = 0.;
      for(int k = bandLo; k <= bandHi; k++)
      {
        band += power[std::size_t(k)];
        if(std::abs(k - peak) <= 4)
          lobe += power[std::size_t(k)];
      }
      const double kappa = band > 0. ? std::clamp(1. - lobe / band, 0., 1.) : 0.;
      an->noise[i] = std::uint8_t(std::lround(255. * kappa));
    }
    for(int h = 0; h < kHarmonics; h++)
      an->amp[base + std::size_t(h)] *= float(envelope);
  }

  // The fundamental, from all the frames that had one: steadier than the
  // windows of the loudest second, a vibrato's middle
  if(root < 0 && followed.size() > 8)
  {
    std::nth_element(followed.begin(), followed.begin() + followed.size() / 2, followed.end());
    an->f0 = followed[followed.size() / 2];
  }

  // 5. The loudest frame at kSpectrumPower
  double loudest = 0.;
  for(int fr = 0; fr < frames; fr++)
  {
    double e = 0.;
    for(int h = 0; h < kHarmonics; h++)
    {
      const double v = an->amp[std::size_t(fr) * kHarmonics + std::size_t(h)];
      e += v * v;
    }
    loudest = std::max(loudest, e);
  }
  if(loudest > 0.)
  {
    const float g = float(std::sqrt(kSpectrumPower / loudest));
    for(float& v : an->amp)
      v *= g;
  }
  return an;
}
}
