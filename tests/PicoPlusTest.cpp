// PicoPlus, the additive synthesizer, at the DSP level: where its partials
// are and how loud, against the laws its controls name; that its phases do
// not drift; that its filter, formant, tilts, blur, noise, unison and
// transient do what they say; that a sound file's analysis finds what was put
// in it and plays it back; and that nothing a host or a preset sends makes it
// explode, allocate or free on the audio thread, or keep a voice alive forever.
#include <PicoPlus/PicoPlus.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <memory>
#include <numbers>
#include <random>
#include <vector>

#include <ossia/math/safe_math.hpp>

#include "AllocationCounter.hpp"

using namespace picoplus;

namespace
{
constexpr double kPiD = std::numbers::pi;

//! The complex amplitude of f in x[from, from + n), Hann-windowed, as the
//! amplitude of a sine there
std::complex<double> probe(const std::vector<float>& x, double f, double fs, std::size_t from, std::size_t n)
{
  std::complex<double> acc{};
  double wsum = 0.;
  for(std::size_t i = 0; i < n; i++)
  {
    const double w = 0.5 - 0.5 * std::cos(2. * kPiD * double(i) / double(n));
    wsum += w;
    acc += w * double(x[from + i]) * std::polar(1., -2. * kPiD * f * double(from + i) / fs);
  }
  return acc * (2. / wsum);
}

double level(const std::vector<float>& x, double f, double fs, std::size_t from, std::size_t n)
{
  return std::abs(probe(x, f, fs, from, n));
}

double db(double a)
{
  return 20. * std::log10(std::max(a, 1e-30));
}

//! The frequency of the partial near f, from its phase's travel
double measureFrequency(const std::vector<float>& x, double f, double fs)
{
  const std::size_t n = std::size_t(std::round(16. * fs / std::min(f, 2000.)));
  const std::size_t gap = x.size() - n - 1;
  double d = std::arg(probe(x, f, fs, gap, n)) - std::arg(probe(x, f, fs, 0, n));
  d -= 2. * kPiD * std::round(d / (2. * kPiD));
  return f + d * fs / (2. * kPiD * double(gap));
}

//! Power spectrum, Blackman-Harris, of x[0, n)
std::vector<double> power(const std::vector<float>& x, std::size_t n, std::size_t from = 0)
{
  std::vector<std::complex<double>> a(n);
  for(std::size_t i = 0; i < n; i++)
  {
    const double t = 2. * kPiD * double(i) / double(n);
    const double w = 0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2. * t)
                     - 0.01168 * std::cos(3. * t);
    a[i] = w * double(x[from + i]);
  }
  synthimi::spectra::fft(a, false);
  std::vector<double> p(n / 2);
  for(std::size_t i = 0; i < n / 2; i++)
    p[i] = std::norm(a[i]);
  return p;
}

//! One source, the filter and formant off, every voice at full level and
//! the same at any velocity, mono
Params plain(SourceId bank = SourceId::SineSaw, float frame = 1.f)
{
  Params p;
  p.src[0].bank = bank;
  p.src[0].frame = frame;
  p.morph = 0.f;
  p.filter = FilterMode::Off;
  p.keyTrack = 0.f;
  p.velCutoff = 0.f;
  p.aA = 0.001f;
  p.aS = 1.f;
  p.velLevel = 0.f;
  p.width = 0.f;
  p.level = 1.f;
  p.sanitize();
  return p;
}

//! A drawing of these harmonics, at full level, the others silent
Params drawn(std::initializer_list<int> harmonics)
{
  Params p = plain(SourceId::Draw);
  p.draw[0].fill(0.f);
  for(int h : harmonics)
    p.draw[0][std::size_t(h - 1)] = 1.f;
  p.sanitize();
  return p;
}

struct Rig
{
  std::unique_ptr<Synth> s = std::make_unique<Synth>();
  double fs;
  explicit Rig(double rate = 48000.)
      : fs(rate)
  {
    s->prepare(rate);
  }
  void send(unsigned char a, unsigned char b, unsigned char c, const Params& p)
  {
    const unsigned char m[3]{a, b, c};
    s->midi(m, 3, p);
  }
  void on(int note, int vel, const Params& p) { send(0x90, (unsigned char)note, (unsigned char)vel, p); }
  void off(int note, const Params& p) { send(0x80, (unsigned char)note, 0, p); }
  std::vector<float> run(double seconds, const Params& p, int block = 256, std::vector<float>* right = nullptr)
  {
    const int n = std::max(1, int(seconds * fs));
    std::vector<float> l(static_cast<std::size_t>(n)), r(static_cast<std::size_t>(n));
    for(int i = 0; i < n; i += block)
      s->render(p, l.data() + i, r.data() + i, std::min(block, n - i));
    if(right)
      *right = r;
    return l;
  }
};

//! A mouse press, as the host gives a custom widget one
struct Click
{
  double x, y;
  int button;
  static constexpr int left = 1, right = 2;
};

//! An analysis made by hand: `frames` frames of these levels, harmonic
std::shared_ptr<Analysis> handmade(int frames, std::initializer_list<std::pair<int, float>> levels)
{
  auto a = std::make_shared<Analysis>();
  a->frames = frames;
  a->hop = 0.01;
  a->root = 57;
  a->f0 = 220.;
  a->pitched = true;
  a->amp.assign(std::size_t(frames) * kHarmonics, 0.f);
  a->tenths.assign(std::size_t(frames) * kHarmonics, 0);
  a->noise.assign(std::size_t(frames) * kHarmonics, 0);
  for(int f = 0; f < frames; f++)
    for(auto [h, v] : levels)
      a->amp[std::size_t(f) * kHarmonics + std::size_t(h - 1)] = v;
  return a;
}
}

// =========================================================================
TEST_CASE("Nothing allocates after prepare, from the first note", "[picoplus][robustness]")
{
  // First in the file, and on its own: nothing earlier has played
  auto synth = std::make_unique<Synth>();
  std::vector<float> l(256), r(256);
  Params p;
  p.unison = 4;
  p.shimmer = 0.5f;
  p.noise = 0.5f;
  p.transient = 1.f;
  p.blur = 0.2f;
  p.formant = 0.7f;
  p.lfos[0].target = ModTarget::Pitch;
  p.lfos[1].target = ModTarget::Cutoff;
  p.lfos[1].shape = LfoShape::Random;
  p.pressureTo = ExprTarget::Morph;
  p.cc74To = ExprTarget::Noise;
  p.lfos[2].target = ModTarget::Harmonize;
  p.harmonize = 0.5f;
  p.chord = Chord::Minor7;
  p.strum = 0.3f;
  p.formantKeep = 1.f;
  p.sanitize();
  const auto analysis = handmade(50, {{1, 0.5f}, {2, 0.3f}, {5, 0.1f}});

  synth->prepare(48000.);
  synth->setAnalysis(0, analysis.get());
  synth->setAnalysis(1, analysis.get());
  g_allocs = 0;
  g_frees = 0;
  g_watch = true;
  const unsigned char on[3]{0x90, 48, 100}, on2[3]{0x91, 67, 90};
  const unsigned char off[3]{0x80, 48, 0}, off2[3]{0x81, 67, 0};
  synth->midi(on, 3, p);
  synth->midi(on2, 3, p);
  for(int b = 0; b < 50; b++)
    synth->render(p, l.data(), r.data(), 256);
  // Every source, the drawing and the sample among them; every filter
  for(int src = 0; src < kSourceCount; src++)
  {
    p.src[0].bank = SourceId(src);
    p.src[1].bank = SourceId((src + 5) % kSourceCount);
    p.morph = 0.5f;
    p.filter = FilterMode(src % kFilterModeCount);
    p.stereo = StereoMode(src % kStereoModeCount);
    p.draw[0][std::size_t(src)] = 0.7f;
    for(int b = 0; b < 3; b++)
      synth->render(p, l.data(), r.data(), 256);
  }
  for(int t = 0; t < kModTargetCount; t++)
  {
    p.lfos[2].target = ModTarget(t);
    for(int b = 0; b < 2; b++)
      synth->render(p, l.data(), r.data(), 256);
  }
  for(int m = 0; m < kPlayModeCount; m++)
  {
    p.play = PlayMode(m);
    synth->midi(off, 3, p);
    synth->midi(on, 3, p);
    for(int b = 0; b < 10; b++)
      synth->render(p, l.data(), r.data(), 256);
  }
  synth->prepare(48000.);
  synth->midi(off, 3, p);
  synth->midi(off2, 3, p);
  for(int b = 0; b < 20; b++)
    synth->render(p, l.data(), r.data(), 256);
  (void)synth->liveSpectrum();
  g_watch = false;
  CHECK(g_allocs == 0);
  CHECK(g_frees == 0);
}

TEST_CASE("Every partial is at its harmonic, at any rate", "[picoplus][tuning]")
{
  for(double fs : {44100., 48000., 96000.})
  {
    Rig rig(fs);
    auto p = drawn({1, 2, 3, 5, 8, 13});
    rig.on(45, 100, p); // 110 Hz
    rig.run(0.2, p);
    const auto x = rig.run(1.0, p);
    for(int h : {1, 2, 3, 5, 8, 13})
    {
      const double want = 110. * h;
      const double got = measureFrequency(x, want, fs);
      INFO("fs " << fs << " harmonic " << h << ": " << got << " Hz");
      CHECK(std::abs(1200. * std::log2(got / want)) < 0.1);
    }
  }
}

TEST_CASE("Stiffness and Warp place the partials by their laws", "[picoplus][tuning]")
{
  const double fs = 48000.;
  const double f0 = 110.;
  SECTION("Warp")
  {
    for(float w : {-0.6f, 0.5f})
    {
      Rig rig(fs);
      auto p = drawn({8});
      p.warp = w;
      rig.on(45, 100, p);
      rig.run(0.2, p);
      const auto x = rig.run(1.0, p);
      const double want = f0 * std::pow(8., 1. + 0.5 * w);
      const double got = measureFrequency(x, want, fs);
      INFO("warp " << w << ": " << got << " Hz, want " << want);
      CHECK(std::abs(1200. * std::log2(got / want)) < 0.2);
    }
  }
  SECTION("Stiffness: Cordito's stiff string")
  {
    Rig rig(fs);
    auto p = drawn({8});
    p.stiffness = 1.f;
    rig.on(45, 100, p);
    rig.run(0.2, p);
    const auto x = rig.run(1.0, p);
    const double B = synthimi::inharmonicity(1., f0);
    const double want = 8. * f0 * std::sqrt((1. + B * 64.) / (1. + B));
    const double got = measureFrequency(x, want, fs);
    INFO(got << " Hz, want " << want);
    CHECK(std::abs(1200. * std::log2(got / want)) < 0.2);
    CHECK(want > 8. * f0 * 1.01); // it is stretched at all
  }
}

TEST_CASE("Nothing is above the band limit, held or bent across it", "[picoplus][aliasing]")
{
  const double fs = 48000.;
  Rig rig(fs);
  auto p = plain(); // a saw: every harmonic
  p.bendRange = 24.f;
  rig.on(96, 100, p); // 2093 Hz: harmonics up to 9, the 10th past 20 kHz
  rig.run(0.2, p);
  // Held: everything but the harmonics is under -100 dB
  {
    const auto x = rig.run(1.0, p);
    const auto pw = power(x, 1 << 15);
    const double bin = fs / double(1 << 15);
    double harm = 0., other = 0., above = 0.;
    for(std::size_t i = 1; i < pw.size(); i++)
    {
      const double f = double(i) * bin;
      const double k = std::round(f / 2093.);
      if(f > 20500.)
        above += pw[i];
      // The window's own skirt is within 20 bins of a harmonic; an alias of
      // this note would be 139 Hz (95 bins) from one, at least
      else if(k >= 1. && std::abs(f - k * 2093.) <= 20. * bin)
        harm += pw[i];
      else
        other += pw[i];
    }
    CHECK(10. * std::log10(other / harm) < -100.);
    CHECK(10. * std::log10((above + 1e-30) / harm) < -100.);
  }
  // Bent down two octaves and back over a second, a bend message per
  // millisecond: the partials that cross the limit fade on the way. The
  // frequencies move once per control period: a sweep this fast is a
  // staircase, whose sidebands, 1.5 kHz either side of the top partials, are
  // what is left above the limit; under Nyquist, they fold over nothing.
  {
    std::vector<float> x;
    const int steps = 1000;
    for(int k = 0; k <= steps; k++)
    {
      const double t = double(k) / steps;
      const int v = int(8192 - 8191 * std::sin(kPiD * t)); // down and back up
      rig.send(0xE0, (unsigned char)(v & 0x7F), (unsigned char)((v >> 7) & 0x7F), p);
      const auto part = rig.run(1. / steps, p);
      x.insert(x.end(), part.begin(), part.end());
    }
    const std::size_t n = 4096;
    for(std::size_t from = 0; from + n <= x.size(); from += n)
    {
      const auto pw = power(x, n, from);
      double total = 0., above = 0.;
      for(std::size_t i = 1; i < pw.size(); i++)
      {
        total += pw[i];
        if(double(i) * fs / double(n) > 20500.)
          above += pw[i];
      }
      INFO("at " << from / fs << " s");
      CHECK(10. * std::log10((above + 1e-30) / total) < -70.);
    }
  }
}

TEST_CASE("A preset has the same partials at 48 and 96 kHz", "[picoplus][aliasing]")
{
  std::array<std::vector<double>, 2> levels;
  for(int k = 0; k < 2; k++)
  {
    const double fs = k == 0 ? 48000. : 96000.;
    Rig rig(fs);
    auto p = plain();
    rig.on(84, 100, p); // 1046.5 Hz: the 19th harmonic is at 19.9 kHz
    rig.run(0.2, p);
    const auto x = rig.run(0.5, p);
    for(int h = 1; h <= 22; h++)
      levels[std::size_t(k)].push_back(level(x, 1046.502 * h, fs, 0, std::size_t(0.4 * fs)));
  }
  for(int h = 1; h <= 22; h++)
  {
    const double a = levels[0][std::size_t(h - 1)], b = levels[1][std::size_t(h - 1)];
    INFO("harmonic " << h << ": " << db(a) << " dB at 48 kHz, " << db(b) << " at 96");
    if(1046.5 * h < 20000.)
      CHECK(std::abs(db(a) - db(b)) < 0.1);
    else
      CHECK(std::max(a, b) < 1e-5);
  }
}

TEST_CASE("An Aligned saw keeps its shape however long it is held", "[picoplus][phase]")
{
  // The shape of a periodic wave is in its harmonics' phases relative to the
  // fundamental's: phi_n - n phi_1. Drifting rotators change it; resynced
  // ones do not.
  const double fs = 48000.;
  Rig rig(fs);
  auto p = plain();
  rig.on(60, 100, p);
  rig.run(0.1, p);
  const double f0 = 261.6255653;
  auto shape = [&](const std::vector<float>& x) {
    std::array<double, 12> rel{};
    std::array<double, 12> lvl{};
    const std::size_t n = std::size_t(0.2 * fs);
    const double ph1 = std::arg(probe(x, f0, fs, 0, n));
    for(int h = 1; h <= 12; h++)
    {
      const auto c = probe(x, f0 * h, fs, 0, n);
      double d = std::arg(c) - h * ph1;
      d -= 2. * kPiD * std::round(d / (2. * kPiD));
      rel[std::size_t(h - 1)] = d;
      lvl[std::size_t(h - 1)] = db(std::abs(c));
    }
    return std::pair{rel, lvl};
  };
  const auto [rel0, lvl0] = shape(rig.run(0.25, p));
  // Ten minutes
  std::vector<float> l(4096), r(4096);
  for(int b = 0; b < int(600. * fs / 4096.); b++)
    rig.s->render(p, l.data(), r.data(), 4096);
  const auto [rel1, lvl1] = shape(rig.run(0.25, p));
  for(int h = 2; h <= 12; h++)
  {
    INFO("harmonic " << h);
    double d = rel1[std::size_t(h - 1)] - rel0[std::size_t(h - 1)];
    d -= 2. * kPiD * std::round(d / (2. * kPiD));
    CHECK(std::abs(d) < 1e-3);
    CHECK(std::abs(lvl1[std::size_t(h - 1)] - lvl0[std::size_t(h - 1)]) < 0.01);
  }
}

TEST_CASE("The rotators stay on their exact phase", "[picoplus][phase]")
{
  Rig rig(48000.);
  auto p = plain();
  p.lfos[0].target = ModTarget::Pitch; // a vibrato: the frequencies move
  p.lfos[0].depth = 0.2f;
  p.lfos[0].period = 0.3f;
  p.sanitize();
  rig.on(48, 100, p);
  double worst = 0.;
  std::vector<float> l(32), r(32);
  for(int k = 0; k < 6000; k++)
  {
    // Whole periods, so that the exact phases are up to date at the end
    rig.s->render(p, l.data(), r.data(), kCtrl);
    // The next period's control: phases advanced, before any resync of it
    const auto& b = (*rig.s->banks)[0];
    for(int s = 0; s < b.blocks * kW; s++)
    {
      if(!b.live[std::size_t(s / kW)])
        continue;
      double ph = b.phase[std::size_t(s)] + double(b.pending) * b.omega[std::size_t(s)];
      const std::complex<double> z{b.zr[std::size_t(s)], b.zi[std::size_t(s)]};
      worst = std::max(worst, std::abs(std::arg(z * std::polar(1., -ph))));
      worst = std::max(worst, std::abs(std::abs(z) - 1.));
    }
  }
  INFO("worst " << worst);
  CHECK(worst < 1e-4);
}

TEST_CASE("The output does not depend on the host's buffers", "[picoplus][robustness]")
{
  auto p = plain(SourceId::Brass, 0.4f);
  p.filter = FilterMode::LowPass;
  p.cutoff = 3000.f;
  p.lfos[0].target = ModTarget::Pitch;
  p.lfos[0].depth = 0.2f;
  p.noise = 0.3f;
  p.unison = 2;
  p.sanitize();
  std::vector<float> ref;
  for(int block : {1, 7, 64, 512})
  {
    Rig rig(48000.);
    rig.on(52, 100, p);
    const auto x = rig.run(0.5, p, block);
    if(ref.empty())
      ref = x;
    else
    {
      INFO("block " << block);
      CHECK(std::memcmp(x.data(), ref.data(), x.size() * sizeof(float)) == 0);
    }
  }
}

TEST_CASE("Morph moves each partial from A to B, and cancels nothing", "[picoplus][morph]")
{
  SECTION("A source morphed with itself is itself")
  {
    auto p = plain(SourceId::Glass, 0.6f);
    p.src[1] = p.src[0];
    Rig a, b;
    a.on(50, 100, p);
    auto q = p;
    q.morph = 0.5f;
    b.on(50, 100, q);
    const auto xa = a.run(0.3, p), xb = b.run(0.3, q);
    CHECK(std::memcmp(xa.data(), xb.data(), xa.size() * sizeof(float)) == 0);
  }
  SECTION("Each partial's level goes from A's to B's")
  {
    // Partials frame 0 is the fundamental alone, frame 1/15 adds the octave
    std::vector<double> h1, h2;
    for(float m : {0.f, 0.25f, 0.5f, 0.75f, 1.f})
    {
      auto p = drawn({1});
      p.src[1].bank = SourceId::Draw;
      p.draw[1].fill(0.f);
      p.draw[1][1] = 1.f;
      p.morph = m;
      Rig rig;
      rig.on(45, 100, p);
      rig.run(0.1, p);
      const auto x = rig.run(0.3, p);
      h1.push_back(level(x, 110., 48000., 0, x.size()));
      h2.push_back(level(x, 220., 48000., 0, x.size()));
    }
    for(std::size_t k = 1; k < h1.size(); k++)
    {
      CHECK(h1[k] < h1[k - 1]);
      CHECK(h2[k] > h2[k - 1]);
    }
    CHECK(h1.back() < 1e-5);
    CHECK(h2.front() < 1e-5);
    // Linear in amplitude: half way, half of each
    CHECK(h1[2] / h1[0] == Catch::Approx(0.5).margin(0.01));
  }
}

TEST_CASE("Every frame of every bank is at the same level", "[picoplus][sources]")
{
  const auto& banks = builtinBanks();
  for(int b = 0; b < kBuiltinCount; b++)
    for(int f = 0; f < kBankFrames; f++)
    {
      double e = 0.;
      for(float a : banks[std::size_t(b)].amp[std::size_t(f)])
        e += double(a) * a;
      INFO("bank " << b << " frame " << f);
      CHECK(e == Catch::Approx(kSpectrumPower).epsilon(1e-4));
    }
  // And so a sweep of the frames keeps the level, the filter off
  auto p = plain(SourceId::SineSaw, 0.f);
  p.lfos[0] = {ModTarget::FrameA, LfoShape::SawUp, 2.f, 1.f, 0.5f, 0.f};
  Rig rig;
  rig.on(40, 100, p);
  rig.run(0.1, p);
  const auto x = rig.run(1.9, p);
  double lo = 1e9, hi = 0.;
  for(std::size_t from = 0; from + 4800 <= x.size(); from += 4800)
  {
    double e = 0.;
    for(std::size_t i = from; i < from + 4800; i++)
      e += double(x[i]) * x[i];
    lo = std::min(lo, e);
    hi = std::max(hi, e);
  }
  CHECK(10. * std::log10(hi / lo) < 0.5);
}

TEST_CASE("A drawing goes on above its 64 bars at their slope", "[picoplus][sources]")
{
  std::array<float, kDrawBars> bars{};
  std::array<float, kHarmonics> out{};
  // A saw's bars: 1/n
  for(int k = 0; k < kDrawBars; k++)
    bars[std::size_t(k)] = float(1. - std::log10(double(k + 1)) / 3.);
  decodeDraw(bars, out);
  CHECK(db(out[127] / out[63]) == Catch::Approx(-6.02).margin(0.3));
  CHECK(db(out[255] / out[63]) == Catch::Approx(-12.04).margin(0.5));
  // Flat bars go on falling, at 3 dB per octave
  bars.fill(1.f);
  decodeDraw(bars, out);
  CHECK(db(out[127] / out[63]) == Catch::Approx(-3.).margin(0.1));
  // One bar: nothing above
  bars.fill(0.f);
  bars[0] = 1.f;
  decodeDraw(bars, out);
  CHECK(std::all_of(out.begin() + 1, out.end(), [](float a) { return a == 0.f; }));
  CHECK(out[0] == Catch::Approx(std::sqrt(kSpectrumPower)));
}

TEST_CASE("The filter's gain at each partial is its curve", "[picoplus][filter]")
{
  const double fs = 48000.;
  // Flat: 32 harmonics of 110 Hz at the same level
  auto flat = plain(SourceId::Draw);
  flat.draw[0].fill(1.f);
  flat.partials = 32;
  flat.sanitize();
  Rig ref;
  ref.on(45, 100, flat);
  ref.run(0.1, flat);
  const auto x0 = ref.run(0.4, flat);
  for(int m = 1; m < kFilterModeCount; m++)
  {
    auto p = flat;
    p.filter = FilterMode(m);
    p.cutoff = 1200.f;
    p.resonance = 0.4f;
    p.slope = 30.f;
    p.sanitize();
    Rig rig;
    rig.on(45, 100, p);
    rig.run(0.1, p);
    const auto x = rig.run(0.4, p);
    const auto f = shaping::Filter::make(p.filter, 1200.f, 0.4f, 30.f);
    for(int h = 1; h <= 32; h++)
    {
      const double hz = 110. * h;
      const double want = f.gain(picoplus::vf(std::log2(float(hz))))[0];
      const double got = level(x, hz, fs, 0, x.size()) / level(x0, hz, fs, 0, x0.size());
      INFO("mode " << m << " harmonic " << h << ": " << db(got) << " dB, want " << db(want));
      if(want > 1e-3)
        CHECK(std::abs(db(got) - db(want)) < 0.2);
      else
        CHECK(got < 2e-3);
    }
  }
}

TEST_CASE("The formant stays in Hz as the pitch moves", "[picoplus][filter]")
{
  const double fs = 48000.;
  for(int note : {45, 52})
  {
    const double f0 = 440. * std::exp2((note - 69) / 12.);
    auto flat = plain(SourceId::Draw);
    flat.draw[0].fill(1.f);
    flat.partials = 30;
    flat.sanitize();
    auto p = flat;
    p.formant = 1.f;
    p.vowel = 0.25f; // E
    p.formantShift = 3.f;
    Rig a, b;
    a.on(note, 100, flat);
    b.on(note, 100, p);
    a.run(0.1, flat);
    b.run(0.1, p);
    const auto x0 = a.run(0.4, flat), x = b.run(0.4, p);
    const auto fm = shaping::Formant::make(0.25f, 3.f, 1.f);
    for(int h = 1; h <= 30; h++)
    {
      const double hz = f0 * h;
      const double want = fm.gain(picoplus::vf(std::log2(float(hz))))[0];
      const double got = level(x, hz, fs, 0, x.size()) / level(x0, hz, fs, 0, x0.size());
      INFO("note " << note << " harmonic " << h << " at " << hz << " Hz");
      CHECK(std::abs(db(got) - db(want)) < 0.2);
    }
  }
}

TEST_CASE("High resonance sings at the cutoff, lower does not", "[picoplus][filter]")
{
  const double fs = 48000.;
  for(float res : {0.7f, 0.95f})
  {
    auto p = drawn({1}); // 110 Hz alone: nothing near the cutoff
    p.filter = FilterMode::LowPass;
    p.cutoff = 3000.f;
    p.resonance = res;
    Rig rig;
    rig.on(45, 100, p);
    rig.run(0.1, p);
    const auto x = rig.run(0.5, p);
    const double sing = level(x, 3000., fs, 0, x.size());
    const double fund = level(x, 110., fs, 0, x.size());
    INFO("resonance " << res << ": " << db(sing / fund) << " dB");
    if(res > 0.75f)
      CHECK(db(sing / fund) > -30.);
    else
      CHECK(db(sing / fund) < -100.);
  }
}

TEST_CASE("Decay Tilt scales each partial's decay time with its frequency", "[picoplus][envelope]")
{
  const double fs = 48000.;
  auto t60 = [&](const std::vector<float>& x, double hz) {
    // dB against time over the decay, every 20 ms, from 0.1 s
    std::vector<double> t, d;
    const std::size_t n = std::size_t(0.02 * fs);
    for(std::size_t from = std::size_t(0.1 * fs); from + n < x.size(); from += n)
    {
      const double v = db(level(x, hz, fs, from, n));
      if(v < -90.)
        break;
      t.push_back(double(from) / fs);
      d.push_back(v);
    }
    REQUIRE(t.size() > 5);
    double st = 0., sd = 0., stt = 0., std_ = 0.;
    for(std::size_t i = 0; i < t.size(); i++)
    {
      st += t[i];
      sd += d[i];
      stt += t[i] * t[i];
      std_ += t[i] * d[i];
    }
    const double k = double(t.size());
    const double slope = (k * std_ - st * sd) / (k * stt - st * st);
    return -60. / slope;
  };
  for(float tilt : {0.f, 0.5f})
  {
    auto p = drawn({1, 4, 16});
    p.aD = 4.f;
    p.aS = 0.f;
    p.decayTilt = tilt;
    Rig rig;
    rig.on(45, 100, p);
    const auto x = rig.run(4.0, p);
    const double base = t60(x, 110.);
    for(int h : {4, 16})
    {
      const double want = std::pow(double(h), -1.5 * tilt);
      const double got = t60(x, 110. * h) / base;
      INFO("tilt " << tilt << " harmonic " << h << ": " << got << ", want " << want);
      CHECK(got == Catch::Approx(want).epsilon(0.05));
    }
  }
}

TEST_CASE("Attack Tilt makes the upper partials arrive later", "[picoplus][envelope]")
{
  const double fs = 48000.;
  auto p = drawn({1, 16});
  p.aA = 0.2f;
  p.attackTilt = 1.f / 3.f; // times (f / f0)^0.5: 4 times longer at 16 f0
  Rig rig;
  rig.on(45, 100, p);
  const auto x = rig.run(1.2, p);
  auto reach = [&](double hz) {
    const std::size_t n = 480;
    const double final_ = level(x, hz, fs, x.size() - 4800, 4800);
    for(std::size_t from = 0; from + n < x.size(); from += 48)
      if(level(x, hz, fs, from, n) >= final_ * 0.7071)
        return (double(from) + n * 0.5) / fs;
    return 1e9;
  };
  const double t1 = reach(110.), t16 = reach(1760.);
  INFO(t1 << " s and " << t16 << " s");
  CHECK(t16 / t1 == Catch::Approx(4.).epsilon(0.05));
}

TEST_CASE("Blur turns a step of the spectrum into an exponential", "[picoplus][envelope]")
{
  const double fs = 48000.;
  auto p = drawn({1});
  p.src[1].bank = SourceId::Draw;
  p.draw[1].fill(0.f);
  p.draw[1][1] = 1.f;
  p.blur = 0.3f;
  Rig rig;
  rig.on(45, 100, p);
  rig.run(0.5, p);
  p.morph = 1.f; // the octave, all at once
  const auto x = rig.run(1.5, p);
  const double final_ = level(x, 220., fs, x.size() - 9600, 9600);
  const double at = level(x, 220., fs, std::size_t(0.3 * fs) - 960, 1920);
  CHECK(at / final_ == Catch::Approx(1. - std::exp(-1.)).margin(0.03));
}

TEST_CASE("Blur smooths a partial going as one coming, far up the spectrum",
          "[picoplus][envelope]")
{
  // Partials from 256 to 8: harmonic 12, in the second block, fades out over
  // Blur, and over 2 ms at least without it
  const double fs = 48000.;
  auto level12 = [&](float blur) {
    auto p = plain();
    p.blur = blur;
    Rig rig;
    rig.on(45, 100, p);
    rig.run(0.3, p);
    const double before = level(rig.run(0.1, p), 1320., fs, 0, 4800);
    p.partials = 8;
    const auto x = rig.run(0.6, p);
    return std::pair{before, level(x, 1320., fs, std::size_t(0.3 * fs) - 960, 1920)};
  };
  const auto [full, slow] = level12(0.3f);
  CHECK(slow / full == Catch::Approx(std::exp(-1.)).margin(0.03));
  const auto [full0, fast] = level12(0.f);
  CHECK(fast / full0 < 1e-3);
  // and the 2 ms: just after the step, not yet gone
  {
    auto p = plain();
    Rig rig;
    rig.on(45, 100, p);
    rig.run(0.3, p);
    p.partials = 8;
    const auto x = rig.run(0.01, p);
    // over the first millisecond, still at more than a third of its level
    CHECK(level(x, 1320., fs, 0, 48) > 0.3 * full0);
  }
}

TEST_CASE("A sound file's NaN or infinity does not reach the analysis", "[picoplus][analysis]")
{
  const int rate = 48000;
  std::vector<float> ch(static_cast<std::size_t>(rate));
  for(std::size_t i = 0; i < ch.size(); i++)
    ch[i] = float(0.5 * std::sin(2. * kPiD * 220. * double(i) / rate));
  ch[1000] = std::numeric_limits<float>::quiet_NaN();
  ch[2000] = std::numeric_limits<float>::infinity();
  const float* chans[1]{ch.data()};
  auto proc = std::make_unique<PicoPlus>();
  std::vector<SampleJob> jobs;
  jobs.reserve(16);
  proc->worker.request = [&](SampleJob j) { jobs.push_back(std::move(j)); };
  proc->prepare({.rate = 48000., .frames = 256});
  std::vector<float> l(256), r(256);
  float* outs[2]{l.data(), r.data()};
  proc->outputs.audio.samples = outs;
  auto& sf = proc->inputs.sample_a.soundfile;
  sf.data = chans;
  sf.channels = 1;
  sf.frames = std::int64_t(ch.size());
  sf.rate = rate;
  proc->inputs.sample_a.update(*proc);
  auto made = decltype(PicoPlus::worker)::work(std::move(jobs.back()));
  made(*proc);
  while(proc->samples[0].stage == PicoPlus::Stage::Copying)
    (*proc)(halp::tick{256});
  auto analysed = decltype(PicoPlus::worker)::work(std::move(jobs.back()));
  analysed(*proc);
  const auto* an = proc->synth.currentAnalysis(0);
  REQUIRE(an);
  CHECK(an->root == 57);
  for(float a : an->amp)
    REQUIRE(ossia::safe_isfinite(a));
  // and it plays
  auto p = proc->params();
  p.src[0] = {SourceId::Sample, 0.5f};
  p.filter = FilterMode::Off;
  const unsigned char on[3]{0x90, 57, 100};
  proc->synth.midi(on, 3, p);
  std::vector<float> x(9600), y(9600);
  proc->synth.render(p, x.data(), y.data(), 9600);
  CHECK(level(x, 220., 48000., 4800, 4800) > 0.01);
  proc->outputs.audio.samples = nullptr;
}

TEST_CASE("prepare() at another rate, a note sounding: silence, then in tune",
          "[picoplus][robustness]")
{
  auto p = drawn({1});
  Rig rig(48000.);
  rig.on(57, 100, p);
  rig.run(0.2, p);
  rig.s->prepare(96000.);
  rig.fs = 96000.;
  CHECK(rig.s->activeVoices() == 0);
  const auto quiet = rig.run(0.05, p);
  CHECK(std::all_of(quiet.begin(), quiet.end(), [](float v) { return std::abs(v) < 1e-6f; }));
  rig.on(57, 100, p);
  rig.run(0.1, p);
  const auto x = rig.run(1.0, p);
  CHECK(std::abs(1200. * std::log2(measureFrequency(x, 220., 96000.) / 220.)) < 0.1);
}

TEST_CASE("Noise keeps each partial's power and widens its band", "[picoplus][noise]")
{
  const double fs = 48000.;
  std::array<double, 2> total{}, skirt{};
  for(int k = 0; k < 2; k++)
  {
    auto p = drawn({1});
    p.noise = k == 0 ? 0.f : 1.f;
    Rig rig;
    rig.on(84, 100, p); // 1046.5 Hz
    rig.run(0.2, p);
    const auto x = rig.run(2.0, p);
    const std::size_t n = 1 << 14;
    std::vector<double> acc(n / 2, 0.);
    int count = 0;
    for(std::size_t from = 0; from + n <= x.size(); from += n / 2, count++)
    {
      const auto pw = power(x, n, from);
      for(std::size_t i = 0; i < pw.size(); i++)
        acc[i] += pw[i];
    }
    const double bin = fs / double(n);
    for(std::size_t i = 1; i < acc.size(); i++)
    {
      const double f = double(i) * bin;
      if(std::abs(f - 1046.5) < 2500.)
        total[std::size_t(k)] += acc[i];
      if(std::abs(f - 1046.5) > 60. && std::abs(f - 1046.5) < 2500.)
        skirt[std::size_t(k)] += acc[i];
    }
  }
  INFO("power " << 10. * std::log10(total[1] / total[0]) << " dB, skirt "
                << 10. * std::log10(skirt[1] / skirt[0]) << " dB");
  CHECK(std::abs(10. * std::log10(total[1] / total[0])) < 0.5);
  CHECK(10. * std::log10(skirt[1] / skirt[0]) > 20.);
}

TEST_CASE("Unison copies sit at their detune", "[picoplus][unison]")
{
  const double fs = 48000.;
  for(int copies : {2, 3, 4})
  {
    auto p = drawn({1});
    p.unison = copies;
    p.detune = 60.f;
    p.sanitize();
    Rig rig;
    rig.on(69, 100, p); // 440 Hz
    rig.run(0.2, p);
    const auto x = rig.run(4.0, p);
    for(int u = 0; u < copies; u++)
    {
      const double cents = (-1. + 2. * u / (copies - 1)) * 30.;
      const double hz = 440. * std::exp2(cents / 1200.);
      const double a = level(x, hz, fs, 0, x.size());
      INFO(copies << " copies, copy " << u << " at " << hz << " Hz: " << db(a));
      // Each copy at 1/sqrt(copies) of a voice: the partial, at the centre
      const double want = std::sqrt(kSpectrumPower) * kPerVoice * std::sqrt(0.5) / std::sqrt(double(copies));
      CHECK(std::abs(db(a) - db(want)) < 0.5);
    }
    // and nothing in between
    CHECK(level(x, 440. * std::exp2(-45. / 1200.), fs, 0, x.size()) < 1e-3);
  }
}

TEST_CASE("Transient widens the onset and then leaves no trace", "[picoplus][transient]")
{
  const double fs = 48000.;
  auto flatness = [&](const std::vector<float>& x, std::size_t from) {
    const auto pw = power(x, 512, from);
    double lg = 0., ar = 0.;
    for(std::size_t i = 4; i < 200; i++)
    {
      lg += std::log(pw[i] + 1e-30);
      ar += pw[i];
    }
    return std::exp(lg / 196.) / (ar / 196.);
  };
  auto base = drawn({1, 2, 3, 4, 5, 6, 7, 8});
  auto p = base;
  p.transient = 1.f;
  p.transientTime = 0.02f;
  Rig a, b;
  a.on(57, 127, base);
  b.on(57, 127, p);
  const auto x0 = a.run(0.5, base), x = b.run(0.5, p);
  CHECK(flatness(x, 0) > 10. * flatness(x0, 0));
  // Five time constants on: the same partials, at the same levels
  for(int h = 1; h <= 8; h++)
  {
    const std::size_t from = std::size_t(0.12 * fs);
    const double hz = 220. * h;
    CHECK(std::abs(db(level(x, hz, fs, from, 9600)) - db(level(x0, hz, fs, from, 9600))) < 0.1);
  }
  // At 0, as if it was not there
  auto q = base;
  q.transientTime = 0.2f;
  Rig c;
  c.on(57, 127, q);
  const auto xq = c.run(0.5, q);
  CHECK(std::memcmp(xq.data(), x0.data(), x0.size() * sizeof(float)) == 0);
}

TEST_CASE("The analysis finds the pitch, the harmonics and the noise put in", "[picoplus][analysis]")
{
  const double fs = 48000.;
  // Three seconds of A3 (220 Hz) with a 5-cent, 5 Hz vibrato; harmonic n at
  // 1/n, decaying faster as n rises; around harmonic 6, within half f0 of it
  // but off its peak, noise: many sines at random in two bands either side
  const std::size_t len = std::size_t(3. * fs);
  std::vector<float> x(len);
  std::mt19937 rng(42);
  double phase = 0.;
  struct Partial
  {
    double f, ph;
  };
  std::vector<Partial> noiseBand;
  std::uniform_real_distribution<double> side(55., 105.), turn(0., 2. * kPiD);
  for(int k = 0; k < 60; k++)
    noiseBand.push_back({1320. + (k % 2 ? 1. : -1.) * side(rng), turn(rng)});
  for(std::size_t i = 0; i < len; i++)
  {
    const double t = double(i) / fs;
    const double f = 220. * std::exp2(5. / 1200. * std::sin(2. * kPiD * 5. * t));
    phase += 2. * kPiD * f / fs;
    double v = 0.;
    for(int h = 1; h <= 12; h++)
      v += (1. / h) * std::exp(-t * 0.3 * h) * std::sin(h * phase);
    double y = 0.;
    for(const auto& nb : noiseBand)
      y += std::sin(2. * kPiD * nb.f * t + nb.ph);
    x[i] = float(0.3 * v + 0.0015 * y);
  }
  const auto an = analyse(x, fs, -1);
  REQUIRE(an);
  CHECK(an->pitched);
  CHECK(an->root == 57);
  CHECK(std::abs(1200. * std::log2(an->f0 / 220.)) < 1.);
  REQUIRE(an->frames == int(std::floor((len - 1) / 480.)) + 1);
  // At 1 s: the levels relative to the fundamental's, and the noise
  const std::size_t fr = 100;
  auto at = [&](int h) { return double(an->amp[fr * kHarmonics + std::size_t(h - 1)]); };
  for(int h : {2, 3, 4, 5, 8})
  {
    const double want = (1. / h) * std::exp(-1. * 0.3 * h) / std::exp(-1. * 0.3);
    INFO("harmonic " << h << ": " << db(at(h) / at(1)) << " dB, want " << db(want));
    CHECK(std::abs(db(at(h) / at(1)) - db(want)) < 0.5);
  }
  const auto noise = [&](int h) { return int(an->noise[fr * kHarmonics + std::size_t(h - 1)]); };
  CHECK(noise(6) > noise(2) + 40);
  // The vibrato, followed: the fundamental moves by about 5 cents
  int lo = 1 << 30, hi = -(1 << 30);
  for(int f = 20; f < an->frames - 20; f++)
  {
    lo = std::min(lo, int(an->tenths[std::size_t(f) * kHarmonics]));
    hi = std::max(hi, int(an->tenths[std::size_t(f) * kHarmonics]));
  }
  CHECK((hi - lo) / 10. == Catch::Approx(10.).margin(3.));
  // The loudest frame at the banks' level
  double loudest = 0.;
  for(int f = 0; f < an->frames; f++)
  {
    double e = 0.;
    for(int h = 1; h <= kHarmonics; h++)
    {
      const double v = an->amp[std::size_t(f) * kHarmonics + std::size_t(h - 1)];
      e += v * v;
    }
    loudest = std::max(loudest, e);
  }
  CHECK(loudest == Catch::Approx(kSpectrumPower).epsilon(1e-4));
  // A forced root: measured from it
  const auto forced = analyse(x, fs, 60);
  CHECK(forced->root == 60);
  CHECK(forced->tenths[fr * kHarmonics] / 10. == Catch::Approx(-300.).margin(5.));
}

TEST_CASE("A sample plays its harmonics, keeping its time at any pitch", "[picoplus][analysis]")
{
  const double fs = 48000.;
  // Two harmonics, the second fading out over the first second
  auto an = handmade(200, {});
  for(int f = 0; f < an->frames; f++)
  {
    an->amp[std::size_t(f) * kHarmonics + 0] = 0.5f;
    an->amp[std::size_t(f) * kHarmonics + 1] = 0.5f * std::max(0.f, 1.f - f / 100.f);
  }
  for(int note : {57, 69})
  {
    auto p = plain(SourceId::Sample, 0.f);
    p.scan = 1.f;
    Rig rig;
    rig.s->setAnalysis(0, an.get());
    rig.on(note, 100, p);
    const auto x = rig.run(1.2, p);
    const double f0 = 440. * std::exp2((note - 69) / 12.);
    const double ratio = level(x, 2. * f0, fs, std::size_t(0.5 * fs) - 960, 1920)
                         / level(x, f0, fs, std::size_t(0.5 * fs) - 960, 1920);
    INFO("note " << note);
    CHECK(ratio == Catch::Approx(0.5).margin(0.03)); // half way, at any pitch
  }
}

TEST_CASE("Morph goes from Sample A to Sample B, each at its own time", "[picoplus][analysis]")
{
  // A: the fundamental alone, one second; B: the third harmonic, fading out
  // over two seconds
  auto a = handmade(100, {{1, 0.7f}});
  auto b = handmade(200, {});
  for(int f = 0; f < b->frames; f++)
    b->amp[std::size_t(f) * kHarmonics + 2] = 0.7f * (1.f - f / 200.f);
  const double fs = 48000.;
  auto p = plain(SourceId::Sample, 0.f);
  p.src[1] = {SourceId::Sample, 0.f};
  p.scan = 1.f;
  p.scanLoop = ScanLoop::Off;
  for(float m : {0.f, 0.5f, 1.f})
  {
    p.morph = m;
    Rig rig;
    rig.s->setAnalysis(0, a.get());
    rig.s->setAnalysis(1, b.get());
    rig.on(57, 100, p);
    const auto x = rig.run(1.2, p);
    // At 0.5 s: A at its level, B half way through its fade
    const auto from = std::size_t(0.5 * fs) - 960;
    const double h1 = level(x, 220., fs, from, 1920), h3 = level(x, 660., fs, from, 1920);
    // The handmade level, a voice's, a centred pan's
    const double full = 0.7 * kPerVoice * std::sqrt(0.5);
    INFO("morph " << m << ": " << h1 << " at 220 Hz, " << h3 << " at 660 Hz");
    CHECK(h1 == Catch::Approx((1. - m) * full).margin(0.01 * full));
    CHECK(h3 == Catch::Approx(m * 0.75 * full).margin(0.01 * full));
  }
}

TEST_CASE("A missing harmonic's noise does not leak into the morph", "[picoplus][analysis]")
{
  // B lacks harmonic 2, so its band there is all noise: half way from A, A's
  // harmonic 2 must stay as clean as it was
  CHECK(blendNoise(0.3f, 0.f, 0.f, 1.f, 0.5f) == 0.f);
  CHECK(blendNoise(0.3f, 0.2f, 0.3f, 0.6f, 0.5f) == Catch::Approx(0.4f));
  CHECK(blendNoise(0.f, 1.f, 0.f, 1.f, 0.5f) == 0.f);
  // Twice the level is four times the weight
  CHECK(blendNoise(0.2f, 0.f, 0.4f, 1.f, 0.5f) == Catch::Approx(0.8f));

  auto a = handmade(10, {{1, 0.7f}, {2, 0.35f}});
  auto b = handmade(10, {{1, 0.7f}});
  for(auto& k : b->noise)
    k = 255; // every band B lacks a harmonic in: noise
  for(int f = 0; f < b->frames; f++)
    b->noise[std::size_t(f) * kHarmonics] = 0;
  auto p = plain(SourceId::Sample, 0.5f);
  p.src[1] = {SourceId::Sample, 0.5f};
  p.morph = 0.5f;
  Rig rig;
  rig.s->setAnalysis(0, a.get());
  rig.s->setAnalysis(1, b.get());
  rig.on(57, 100, p);
  rig.run(0.1, p);
  const auto x = rig.run(0.5, p);
  const double h1 = level(x, 220., 48000., 0, x.size()), h2 = level(x, 440., 48000., 0, x.size());
  CHECK(db(h2 / h1) == Catch::Approx(db(0.5 * 0.35 / 0.7)).margin(0.1));
}

TEST_CASE("Scan holds, loops or goes back and forth", "[picoplus][sources]")
{
  CHECK(scanned(0.2f, 0.f, 3., 1., ScanLoop::Off) == 0.2f);
  CHECK(scanned(0.f, 1.f, 0.5, 1., ScanLoop::Off) == Catch::Approx(0.5f));
  CHECK(scanned(0.f, 1.f, 1.5, 1., ScanLoop::Off) == 1.f);
  CHECK(scanned(0.5f, 1.f, 0.75, 1., ScanLoop::Loop) == Catch::Approx(0.75f));
  CHECK(scanned(0.5f, 1.f, 0.6, 1., ScanLoop::BackAndForth) == Catch::Approx(0.9f));
  CHECK(scanned(0.5f, 1.f, 0.8, 1., ScanLoop::BackAndForth) == Catch::Approx(0.7f));
  CHECK(scanned(0.f, 2.f, 1., 4., ScanLoop::Off) == Catch::Approx(0.5f));
}

TEST_CASE("The sample is copied, analysed and swapped, nothing freed on audio",
          "[picoplus][analysis]")
{
  // A two-channel file of 220 Hz, as a host holds it
  const int rate = 44100;
  const std::size_t frames = std::size_t(1.5 * rate);
  std::vector<float> chL(frames), chR(frames);
  for(std::size_t i = 0; i < frames; i++)
  {
    chL[i] = float(0.5 * std::sin(2. * kPiD * 220. * double(i) / rate));
    chR[i] = float(0.25 * std::sin(2. * kPiD * 440. * double(i) / rate));
  }
  const float* chans[2]{chL.data(), chR.data()};

  auto proc = std::make_unique<PicoPlus>();
  std::vector<SampleJob> jobs;
  jobs.reserve(256);
  proc->worker.request = [&](SampleJob j) { jobs.push_back(std::move(j)); };
  proc->prepare({.rate = 48000., .frames = 256});
  std::vector<float> l(256), r(256);
  proc->outputs.audio.samples = new float*[2]{l.data(), r.data()};
  auto tick = [&] { (*proc)(halp::tick{256}); };
  //! What the worker does with a job: on this thread, outside of any tick
  auto work = [&](std::size_t i) { return decltype(PicoPlus::worker)::work(std::move(jobs[i])); };

  auto& sf = proc->inputs.sample_a.soundfile;
  sf.data = chans;
  sf.channels = 2;
  sf.frames = std::int64_t(frames);
  sf.rate = rate;
  proc->inputs.sample_a.update(*proc);
  REQUIRE(jobs.size() == 1);
  REQUIRE(jobs[0].kind == SampleJob::Allocate);
  CHECK(proc->sampleState(0) == LiveMessage::Loading);
  CHECK(proc->sampleState(1) == LiveMessage::None);
  auto made = work(0);
  REQUIRE(made);

  // On audio: the buffer installed, the file copied a block per tick, the
  // analysis asked for; nothing allocated nor freed
  g_allocs = 0;
  g_frees = 0;
  g_watch = true;
  made(*proc);
  int ticks = 0;
  while(jobs.size() < 2 && ticks++ < 100)
    tick();
  g_watch = false;
  CHECK(g_allocs == 0);
  CHECK(g_frees == 0);
  REQUIRE(jobs.size() == 2);
  REQUIRE(jobs[1].kind == SampleJob::Analyse);
  // A stereo file, 256-frame ticks: the budget's samples over two channels
  const std::int64_t chunk = PicoPlus::copyBudget(256) / 2;
  CHECK(ticks == int((std::int64_t(frames) + chunk - 1) / chunk));
  // The channels averaged
  CHECK((*proc->samples[0].capture)[1000] == Catch::Approx(0.5f * (chL[1000] + chR[1000])));

  auto analysed = work(1);
  REQUIRE(analysed);
  const std::weak_ptr<const Analysis> old = analysed.analysis;
  const Analysis* first = analysed.analysis.get();
  g_watch = true;
  analysed(*proc);
  tick();
  g_watch = false;
  CHECK(g_allocs == 0);
  CHECK(g_frees == 0);
  REQUIRE(proc->samples[0].analysis.get() == first);
  CHECK(proc->synth.currentAnalysis(0) == first);
  CHECK(proc->synth.currentAnalysis(1) == nullptr);
  CHECK(proc->samples[0].analysis->root == 57);
  CHECK(proc->sampleState(0) == LiveMessage::Ready);

  // Another root: analysed again, and the old analysis goes back to the
  // worker to be freed there; the audio thread only lets go of it
  proc->inputs.root_a.value = 60;
  proc->inputs.root_a.update(*proc);
  REQUIRE(jobs.size() == 3);
  auto again = work(2);
  g_watch = true;
  again(*proc);
  g_watch = false;
  CHECK(g_allocs == 0);
  CHECK(g_frees == 0);
  CHECK(proc->samples[0].analysis->root == 60);
  REQUIRE(jobs.size() == 4);
  REQUIRE(jobs[3].kind == SampleJob::Dispose);
  CHECK(jobs[3].analysis.get() == old.lock().get());
  CHECK(!old.expired());
  (void)work(3); // the worker frees it
  // the job moved out, then destroyed with the work's temporaries
  CHECK(old.expired());

  // A result for a file that was replaced meanwhile is not installed
  proc->inputs.sample_a.update(*proc); // the same file, loaded again
  REQUIRE(jobs.back().kind == SampleJob::Allocate);
  const std::uint32_t current = proc->samples[0].fileGen;
  SampleResult stale{SampleJob::Allocate, 0, current - 1, std::make_shared<std::vector<float>>(frames), {}};
  stale(*proc);
  CHECK(proc->samples[0].stage == PicoPlus::Stage::Allocating);
  CHECK(jobs.back().kind == SampleJob::Dispose);

  // An analysis still under way when a new file comes is of the file
  // before: it lands nowhere, and the new file goes on to its own
  {
    // First the file loaded again above, through to its analysis
    {
      std::size_t k = jobs.size();
      while(k-- > 0 && !(jobs[k].kind == SampleJob::Allocate && jobs[k].slot == 0))
        ;
      auto settle = work(k);
      settle(*proc);
      while(proc->samples[0].stage == PicoPlus::Stage::Copying)
        tick();
      auto done = work(jobs.size() - 1);
      done(*proc);
      REQUIRE(proc->samples[0].stage == PicoPlus::Stage::Idle);
    }
    proc->inputs.root_a.value = 62;
    proc->inputs.root_a.update(*proc);
    REQUIRE(jobs.back().kind == SampleJob::Analyse);
    auto late = work(jobs.size() - 1); // finished, not yet delivered
    proc->inputs.sample_a.update(*proc); // the file again: a new one
    REQUIRE(jobs.back().kind == SampleJob::Allocate);
    auto made2 = work(jobs.size() - 1);
    const auto* before = proc->synth.currentAnalysis(0);
    late(*proc);
    CHECK(proc->synth.currentAnalysis(0) == before);
    CHECK(proc->samples[0].stage == PicoPlus::Stage::Allocating);
    CHECK(jobs.back().kind == SampleJob::Dispose); // the stale one, freed there
    made2(*proc);
    REQUIRE(proc->samples[0].stage == PicoPlus::Stage::Copying);
    while(proc->samples[0].stage == PicoPlus::Stage::Copying)
      tick();
    REQUIRE(jobs.back().kind == SampleJob::Analyse);
    auto own = work(jobs.size() - 1);
    own(*proc);
    CHECK(proc->samples[0].stage == PicoPlus::Stage::Idle);
    CHECK(proc->samples[0].analysis->root == 62);

    // And with the port emptied meanwhile: nothing comes back
    proc->inputs.root_a.value = 64;
    proc->inputs.root_a.update(*proc);
    auto orphan = work(jobs.size() - 1);
    const auto keep = sf;
    sf = {};
    proc->inputs.sample_a.update(*proc);
    orphan(*proc);
    CHECK(proc->synth.currentAnalysis(0) == nullptr);
    CHECK(proc->sampleState(0) == LiveMessage::None);
    // Back to the file, for what follows
    sf = keep;
    proc->inputs.sample_a.update(*proc);
    auto made3 = work(jobs.size() - 1);
    made3(*proc);
    while(proc->samples[0].stage == PicoPlus::Stage::Copying)
      tick();
    auto own3 = work(jobs.size() - 1);
    own3(*proc);
    REQUIRE(proc->synth.currentAnalysis(0) != nullptr);
  }

  // Sample B: a pipeline of its own, A's analysis left where it is
  {
    const auto* aBefore = proc->synth.currentAnalysis(0);
    auto& sfb = proc->inputs.sample_b.soundfile;
    const float* mono[1]{chR.data()};
    sfb.data = mono;
    sfb.channels = 1;
    sfb.frames = std::int64_t(frames);
    sfb.rate = rate;
    proc->inputs.sample_b.update(*proc);
    REQUIRE(jobs.back().kind == SampleJob::Allocate);
    REQUIRE(jobs.back().slot == 1);
    auto madeB = work(jobs.size() - 1);
    madeB(*proc);
    while(proc->samples[1].stage == PicoPlus::Stage::Copying)
      tick();
    REQUIRE(jobs.back().kind == SampleJob::Analyse);
    REQUIRE(jobs.back().slot == 1);
    auto analysedB = work(jobs.size() - 1);
    analysedB(*proc);
    REQUIRE(proc->synth.currentAnalysis(1) != nullptr);
    CHECK(proc->samples[1].analysis->root == 69); // the right channel: A4
    CHECK(proc->synth.currentAnalysis(0) == aBefore);
    sfb = {};
    proc->inputs.sample_b.update(*proc);
    CHECK(proc->synth.currentAnalysis(1) == nullptr);
  }

  // No file: the Sample source has nothing to play
  sf = {};
  proc->inputs.sample_a.update(*proc);
  CHECK(proc->samples[0].analysis == nullptr);
  CHECK(proc->synth.currentAnalysis(0) == nullptr);
  CHECK(proc->sampleState(0) == LiveMessage::None);
  delete[] proc->outputs.audio.samples;
}

TEST_CASE("A source's pane paints its drawing in one gesture, as drawn", "[picoplus][ui]")
{
  using A = HarmonicsPane<0>;
  A view;
  std::get<1>(view.values) = int(SourceId::Draw);
  std::get<0>(view.values) = std::vector<float>(kDrawBars, 0.f);
  std::vector<std::vector<float>> edits;
  int starts = 0, commits = 0, bankStarts = 0;
  auto& tr = std::get<0>(view.transactions);
  tr.start = [&] { starts++; };
  tr.commit = [&] { commits++; };
  tr.update = [&](const std::vector<float>& v) {
    edits.push_back(v);
    std::get<0>(view.values) = v; // as the host gives it back
  };
  std::get<1>(view.transactions).start = [&] { bankStarts++; };

  // Not with the right button; not outside the pane
  CHECK(!view.mouse_press(Click{A::barX(3) + 1., A::dbY(-30.), Click::right}));
  CHECK(!view.mouse_press(Click{A::barX(3) + 1., A::kTop + A::kPaneH + 4., Click::left}));
  CHECK(starts == 0);
  // A drag across bars 2 to 10, from -30 dB up to 0 dB
  CHECK(view.mouse_press(Click{A::barX(1) + 1., A::dbY(-30.), Click::left}));
  view.mouse_move(A::barX(9) + 1., A::dbY(0.));
  view.mouse_release(0., 0.);
  CHECK(starts == 1);
  CHECK(commits == 1);
  CHECK(bankStarts == 0);
  REQUIRE(!edits.empty());
  const auto last = edits.back();
  REQUIRE(last.size() == std::size_t(kDrawBars));
  CHECK(last[0] == 0.f);
  CHECK(last[1] == Catch::Approx(0.5f).margin(0.01f));
  CHECK(last[9] == Catch::Approx(1.f).margin(0.01f));
  // In between, no gap however fast the drag
  for(int k = 2; k < 9; k++)
    CHECK(last[std::size_t(k)] > last[std::size_t(k - 1)]);
  CHECK(last[10] == 0.f);

  // What is drawn stays where it is drawn: raising one bar moves no other
  std::array<float, kDrawBars> before{}, after{};
  REQUIRE(view.harmonics(before));
  CHECK(before[1] == Catch::Approx(-30.f).margin(0.6f));
  CHECK(view.mouse_press(Click{A::barX(20) + 1., A::dbY(0.), Click::left}));
  view.mouse_release(0., 0.);
  REQUIRE(view.harmonics(after));
  CHECK(after[20] == Catch::Approx(0.f).margin(0.01f));
  for(int k = 0; k < kDrawBars; k++)
    if(k != 20)
      CHECK(after[std::size_t(k)] == before[std::size_t(k)]);

  // A sample is not drawn
  std::get<1>(view.values) = int(SourceId::Sample);
  CHECK(!view.mouse_press(Click{A::barX(3) + 1., A::dbY(-10.), Click::left}));
}

TEST_CASE("A drag on a bank's pane draws it from what it plays, in one gesture",
          "[picoplus][ui]")
{
  using B = HarmonicsPane<1>;
  B view; // on Organ, at its frame
  REQUIRE(view.bank() == SourceId::Organ);
  std::vector<std::vector<float>> edits;
  std::vector<int> banks;
  int starts = 0, commits = 0, bankStarts = 0, bankCommits = 0;
  auto& draw = std::get<0>(view.transactions);
  draw.start = [&] { starts++; };
  draw.commit = [&] { commits++; };
  draw.update = [&](const std::vector<float>& v) { edits.push_back(v); };
  auto& bank = std::get<1>(view.transactions);
  bank.start = [&] { bankStarts++; };
  bank.commit = [&] { bankCommits++; };
  bank.update = [&](int b) { banks.push_back(b); };

  std::array<float, kDrawBars> organ{};
  REQUIRE(view.asDrawing(organ));
  CHECK(view.mouse_press(Click{B::barX(4) + 1., B::dbY(-15.), Click::left}));
  view.mouse_move(B::barX(4) + 1., 0.);
  view.mouse_release(0., 0.);
  CHECK(banks == std::vector<int>{int(SourceId::Draw)});
  CHECK(view.bank() == SourceId::Draw);
  CHECK(starts == 1);
  CHECK(commits == 1);
  CHECK(bankStarts == 1);
  CHECK(bankCommits == 1);
  REQUIRE(!edits.empty());
  CHECK(edits.front()[4] == Catch::Approx(0.75f).margin(0.01f));
  CHECK(edits.back()[4] == 1.f);
  // Its other bars the organ's, its loudest harmonic at the top
  float top = 0.f;
  for(int k = 0; k < kDrawBars; k++)
    if(k != 4)
    {
      CHECK(edits.back()[std::size_t(k)] == organ[std::size_t(k)]);
      top = std::max(top, organ[std::size_t(k)]);
    }
  CHECK(std::max(top, organ[4]) == 1.f);
}

TEST_CASE("Any input is safe, and every voice ends", "[picoplus][robustness]")
{
  Rig rig;
  Params p;
  std::mt19937 rng(7);
  std::uniform_real_distribution<float> any(-1e6f, 1e6f);
  const float bad[] = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                       -std::numeric_limits<float>::infinity(), 1e30f, -1e30f};
  for(int round = 0; round < 40; round++)
  {
    p = Params{};
    float* fields[] = {&p.morph, &p.pitchKeep, &p.scan, &p.parity, &p.tilt, &p.stiffness, &p.warp,
                       &p.cutoff, &p.resonance, &p.slope, &p.vowel, &p.formantShift, &p.formant,
                       &p.aA, &p.aD, &p.aS, &p.aR, &p.attackTilt, &p.decayTilt, &p.transient,
                       &p.transientTime, &p.blur, &p.noise, &p.shimmer, &p.detune, &p.width,
                       &p.glide, &p.level, &p.src[0].frame, &p.src[1].frame,
                       &p.formantKeep, &p.harmonize, &p.strum};
    for(float* f : fields)
      *f = round % 2 ? bad[std::size_t(rng() % 5)] : any(rng);
    p.src[0].bank = SourceId(int(rng() % 64) - 16);
    p.src[1].bank = SourceId(int(rng() % 64) - 16);
    p.filter = FilterMode(int(rng() % 20) - 5);
    p.stereo = StereoMode(int(rng() % 20) - 5);
    p.phase = PhaseMode(int(rng() % 20) - 5);
    p.chord = Chord(int(rng() % 30) - 5);
    p.unison = int(rng() % 20) - 5;
    p.partials = int(rng() % 1000) - 100;
    p.voices = int(rng() % 40) - 5;
    p.lfos[0].target = ModTarget(int(rng() % 30) - 5);
    p.lfos[0].period = bad[std::size_t(rng() % 5)];
    p.sanitize();
    rig.on(int(rng() % 128), 1 + int(rng() % 127), p);
    rig.send(0xE0, 0x7F, 0x7F, p);
    const auto x = rig.run(0.05, p);
    for(float v : x)
      REQUIRE(std::abs(v) <= 1.f);
  }
  // Released, everything ends
  p = plain();
  p.aR = 0.05f;
  rig.send(0xB0, 123, 0, p);
  rig.run(1.0, p);
  CHECK(rig.s->activeVoices() == 0);
}

TEST_CASE("The pedal, all notes off and mono lines behave as in the other synths",
          "[picoplus][robustness]")
{
  auto p = plain();
  p.aR = 0.01f;
  Rig rig;
  rig.send(0xB0, 64, 127, p); // pedal down
  rig.on(60, 100, p);
  rig.off(60, p);
  rig.run(0.3, p);
  CHECK(rig.s->activeVoices() == 1); // held by the pedal
  rig.send(0xB0, 64, 0, p);
  rig.run(0.3, p);
  CHECK(rig.s->activeVoices() == 0);

  // Legato: a second key slides the line instead of restarting it
  p.play = PlayMode::Legato;
  rig.on(60, 100, p);
  rig.run(0.1, p);
  rig.on(64, 100, p);
  rig.run(0.1, p);
  CHECK(rig.s->activeVoices() == 1);
  CHECK(rig.s->voices[0].note == 64);
  rig.off(64, p);
  rig.run(0.05, p);
  CHECK(rig.s->voices[0].note == 60); // back to the key still held
  rig.send(0xB0, 123, 0, p);
  rig.run(0.3, p);
  CHECK(rig.s->activeVoices() == 0);

  // More notes than voices: the oldest is taken, after its fade
  p.play = PlayMode::Poly;
  p.voices = 2;
  p.aR = 1.f;
  rig.on(60, 100, p);
  rig.on(64, 100, p);
  rig.on(67, 100, p);
  rig.run(0.05, p);
  int notes = 0;
  for(auto& v : rig.s->voices)
    if(v.state == Synth::Voice::Active)
      notes += (v.note == 64) + (v.note == 67) * 2;
  CHECK(notes == 3);
}

TEST_CASE("prepare() at the same rate keeps what sounds", "[picoplus][robustness]")
{
  auto p = plain();
  Rig rig;
  rig.on(60, 100, p);
  rig.run(0.1, p);
  rig.s->prepare(48000.);
  const auto x = rig.run(0.1, p);
  CHECK(level(x, 261.63, 48000., 0, x.size()) > 0.05);
}

TEST_CASE("A held note follows every change of its spectrum", "[picoplus][robustness]")
{
  // The per-harmonic stage is kept from one period to the next while what it
  // depends on stays: each of these must reach a note already sounding
  const double fs = 48000.;
  auto p = drawn({1});
  Rig rig;
  rig.on(45, 100, p);
  rig.run(0.2, p);
  auto at = [&](double hz) {
    const auto x = rig.run(0.2, p);
    return level(x, hz, fs, x.size() / 2, x.size() / 2);
  };
  CHECK(at(220.) < 1e-5);
  // The drawing
  p.draw[0][1] = 1.f;
  CHECK(at(220.) > 0.05);
  // The filter
  p.filter = FilterMode::LowPass;
  p.cutoff = 80.f; // 220 Hz a brick wall's octave and a half above
  p.slope = 96.f;
  p.resonance = 0.f;
  CHECK(at(220.) < 1e-4);
  p.filter = FilterMode::Off;
  // The analysis Sample plays, swapped
  auto one = handmade(10, {{1, 0.7f}});
  auto two = handmade(10, {{3, 0.7f}});
  p.src[0].bank = SourceId::Sample;
  rig.s->setAnalysis(0, one.get());
  CHECK(at(330.) < 1e-5);
  rig.s->setAnalysis(0, two.get());
  one.reset(); // its memory may be reused by the next
  CHECK(at(330.) > 0.05);
  // The bank, and the parity
  p.src[0].bank = SourceId::SineSaw;
  p.src[0].frame = 1.f;
  CHECK(at(220.) > 0.02);
  p.parity = -1.f;
  CHECK(at(220.) < 1e-4);
}

TEST_CASE("Unconnected, the processor counts nothing", "[picoplus][ui]")
{
  auto proc = std::make_unique<PicoPlus>();
  proc->prepare({.rate = 48000., .frames = 64});
  std::vector<float> l(64), r(64);
  proc->outputs.audio.samples = new float*[2]{l.data(), r.data()};
  for(int i = 0; i < 100; i++)
    (*proc)(halp::tick{64});
  CHECK(proc->sinceSent == 0);
  delete[] proc->outputs.audio.samples;
}

TEST_CASE("Formant Keep leaves a sample's formant where it is in Hz", "[picoplus][analysis]")
{
  // A file at 220 Hz (handmade's root, 57) whose harmonics follow one
  // formant at 1100 Hz, its fifth harmonic: a third of an octave wide
  auto envelope = [](double hz) {
    const double o = std::log2(hz / 1100.);
    return std::exp(-o * o / (2. * 0.3 * 0.3));
  };
  auto an = handmade(100, {});
  for(int f = 0; f < an->frames; f++)
    for(int h = 1; h <= 40; h++)
      an->amp[std::size_t(f) * kHarmonics + std::size_t(h - 1)] = float(0.3 * envelope(220. * h));

  struct Heard
  {
    std::vector<float> x;
    double f0;
    double at(double hz) const { return level(x, hz, 48000., 9600, 9600); }
    double rms() const
    {
      double e = 0.;
      for(std::size_t i = 9600; i < 19200; i++)
        e += double(x[i]) * x[i];
      return std::sqrt(e / 9600.);
    }
  };
  auto play = [&](int note, float keep) {
    auto p = plain(SourceId::Sample, 0.f);
    p.pitchKeep = 0.f;
    p.formantKeep = keep;
    Rig rig;
    rig.s->setAnalysis(0, an.get());
    rig.on(note, 100, p);
    return Heard{rig.run(0.5, p), 440. * std::exp2((note - 69) / 12.)};
  };

  // At its root, Formant Keep changes nothing
  {
    const auto off = play(57, 0.f), on = play(57, 1.f);
    for(int h : {1, 3, 5, 8})
      CHECK(db(on.at(220. * h)) == Catch::Approx(db(off.at(220. * h))).margin(0.05));
  }
  // An octave up, then down: off, the formant moves with the note; on, it
  // stays at 1100 Hz, each partial at the file's level there, and the
  // loudness the same
  for(int note : {69, 45})
  {
    const auto off = play(note, 0.f), on = play(note, 1.f);
    const double f0 = on.f0;
    int loudestOff = 1, loudestOn = 1;
    for(int n = 1; n <= 20; n++)
    {
      if(off.at(f0 * n) > off.at(f0 * loudestOff))
        loudestOff = n;
      if(on.at(f0 * n) > on.at(f0 * loudestOn))
        loudestOn = n;
    }
    INFO("note " << note << ": loudest partial off " << loudestOff * f0 << " Hz, on "
                 << loudestOn * f0 << " Hz");
    CHECK(loudestOff == 5);
    CHECK(std::abs(std::log2(loudestOn * f0 / 1100.)) < 0.3);
    // Each partial on the file's envelope, between its harmonics
    for(int n = std::max(1, loudestOn - 2); n <= loudestOn + 2; n++)
    {
      const double x = n * f0 / 220.;
      const int j = int(x);
      const double t = x - j;
      const double want = (1. - t) * envelope(220. * j) + t * envelope(220. * (j + 1));
      const double wantLoudest = envelope(220. * loudestOn * f0 / 220.);
      INFO("partial " << n);
      CHECK(db(on.at(f0 * n) / on.at(f0 * loudestOn))
            == Catch::Approx(db(want / wantLoudest)).margin(0.3));
    }
    CHECK(db(on.rms() / off.rms()) == Catch::Approx(0.).margin(1.5));
  }
}

TEST_CASE("A resynthesised pluck starts when it does", "[picoplus][analysis]")
{
  const double fs = 48000.;
  // 0.4 s of silence, then A2 at once, decaying
  const double onset = 0.4;
  const std::size_t len = std::size_t(1.5 * fs);
  std::vector<float> x(len, 0.f);
  for(std::size_t i = std::size_t(onset * fs); i < len; i++)
  {
    const double t = double(i) / fs - onset;
    double v = 0.;
    for(int h = 1; h <= 12; h++)
      v += (1. / h) * std::sin(2. * kPiD * 110. * h * t);
    x[i] = float(0.3 * v * std::exp(-t / 0.5));
  }
  const auto an = analyse(x, fs, -1);
  REQUIRE(an);
  CHECK(an->root == 45);
  auto power = [&](int fr) {
    double e = 0.;
    for(int h = 0; h < kHarmonics; h++)
    {
      const double v = an->amp[std::size_t(fr) * kHarmonics + std::size_t(h)];
      e += v * v;
    }
    return e;
  };
  double peak = 0.;
  for(int f = 0; f < an->frames; f++)
    peak = std::max(peak, power(f));
  const int at = int(std::lround(onset / an->hop));
  // Its window is 85 ms long: without the envelope, 20 ms before the attack
  // the frame already held a tenth of it
  INFO("20 ms before: " << 10. * std::log10(power(at - 2) / peak) << " dB; 10 ms after: "
                        << 10. * std::log10(power(at + 1) / peak) << " dB");
  CHECK(power(at - 2) < peak * 1e-3);
  CHECK(power(at + 1) > peak * 0.5);
  // The decay after it as it was: 50 ms and 300 ms in, at e^(-2t / 0.5)
  CHECK(10. * std::log10(power(at + 30) / power(at + 5))
        == Catch::Approx(10. * std::log10(std::exp(-2. * 0.25 / 0.5))).margin(0.5));

  // Played back: silent until the attack, then there
  auto p = plain(SourceId::Sample, 0.f);
  p.scan = 1.f;
  Rig rig;
  rig.s->setAnalysis(0, an.get());
  rig.on(45, 100, p);
  const auto y = rig.run(0.6, p);
  auto rms = [&](double from) {
    double e = 0.;
    const auto a = std::size_t(from * fs);
    for(std::size_t i = a; i < a + 480; i++)
      e += double(y[i]) * y[i];
    return std::sqrt(e / 480.);
  };
  INFO("played: " << db(rms(onset - 0.02) / rms(onset + 0.02)) << " dB before");
  CHECK(db(rms(onset - 0.02) / rms(onset + 0.02)) < -30.);
}

TEST_CASE("Harmonize draws the partials onto the chord, continuously", "[picoplus][harmonize]")
{
  // The law: at 1, every partial on a note of the chord; at 0, where it was
  auto semis = [](float oct, Chord c, float amount) {
    vf o = vf(oct);
    return 12.f * (oct + shaping::Harmonizer::make(c, amount).offset(o)[0]);
  };
  for(int n = 1; n <= 32; n++)
  {
    const float oct = std::log2(float(n));
    CHECK(std::abs(semis(oct, Chord::Major, 0.f) - 12.f * oct) < 1e-3f);
    const float s = semis(oct, Chord::Major, 1.f);
    const float pc = s - 12.f * std::floor(s / 12.f + 1e-4f);
    // Within a tenth of a semitone of 0, 4 or 7; unless the partial was
    // half way between two of them
    const float was = 12.f * oct - 12.f * std::floor(oct);
    const bool between = std::abs(was - 2.f) < 0.3f || std::abs(was - 5.5f) < 0.3f
                         || std::abs(was - 9.5f) < 0.3f;
    INFO("partial " << n << " to " << pc);
    if(!between)
      CHECK(std::min({std::abs(pc), std::abs(pc - 4.f), std::abs(pc - 7.f), std::abs(pc - 12.f)})
            < 0.1f);
  }
  // A sweep glides: no jump between two close places
  for(float amount : {0.5f, 0.9f})
  {
    float last = semis(0.f, Chord::Minor7, amount), worst = 0.f;
    for(int i = 1; i <= 4000; i++)
    {
      const float s = semis(float(i) / 2000.f, Chord::Minor7, amount);
      worst = std::max(worst, std::abs(s - last));
      last = s;
    }
    INFO("amount " << amount << ": " << worst << " semitones in a 2000th of an octave");
    CHECK(worst < 0.2f);
  }

  // Played: C3's partials on C, E and G, or C, E flat and G
  const double fs = 48000.;
  for(auto [chord, third] : {std::pair{Chord::Major, 28}, std::pair{Chord::Minor, 27}})
  {
    auto p = drawn({1, 2, 3, 4, 5, 6, 8});
    p.harmonize = 1.f;
    p.chord = chord;
    Rig rig;
    rig.on(48, 100, p);
    rig.run(0.2, p);
    const auto x = rig.run(1.0, p);
    const double f0 = 440. * std::exp2((48 - 69) / 12.);
    const std::pair<int, int> want[] = {{1, 0}, {2, 12}, {3, 19}, {4, 24}, {5, third}, {6, 31}, {8, 36}};
    for(auto [n, s] : want)
    {
      const double hz = f0 * std::exp2(s / 12.);
      const double got = measureFrequency(x, hz, fs);
      INFO("partial " << n << ": " << got << " Hz, want " << hz);
      CHECK(std::abs(1200. * std::log2(got / hz)) < 2.);
      CHECK(level(x, hz, fs, 0, 9600) > 0.05);
    }
  }
}

TEST_CASE("Strum starts the partials one after another, up or down", "[picoplus][envelope]")
{
  const double fs = 48000.;
  // At 110 Hz, the partials sound up to 181: 7.5 octaves the strum spreads
  // over, the 16th 4 of them up
  const double octaves = std::log2(181.);
  for(float strum : {0.4f, -0.4f})
  {
    auto p = drawn({1, 16});
    p.strum = strum;
    Rig rig;
    rig.on(45, 100, p);
    const auto x = rig.run(0.7, p);
    auto start = [&](double hz) {
      const std::size_t n = 480;
      const double final_ = level(x, hz, fs, x.size() - 4800, 4800);
      for(std::size_t from = 0; from + n < x.size(); from += 48)
        if(level(x, hz, fs, from, n) >= final_ * 0.5)
          return (double(from) + n * 0.5) / fs;
      return 1e9;
    };
    const double up = 4. / octaves;
    const double want1 = strum > 0.f ? 0. : 0.4, want16 = strum > 0.f ? 0.4 * up : 0.4 * (1. - up);
    const double t1 = start(110.), t16 = start(1760.);
    INFO("strum " << strum << ": the 1st at " << t1 << " s, the 16th at " << t16 << " s");
    CHECK(t1 == Catch::Approx(want1).margin(0.012));
    CHECK(t16 == Catch::Approx(want16).margin(0.012));
  }
  // No strum, no wait
  {
    auto p = drawn({1, 16});
    Rig rig;
    rig.on(45, 100, p);
    const auto x = rig.run(0.05, p);
    CHECK(level(x, 1760., fs, 960, 960) > 0.1);
  }
}

TEST_CASE("PicoPlus's cost", "[picoplus][.bench]")
{
  auto bench = [](const char* what, Params p, int count, int first, int step) {
    Rig rig(48000.);
    for(int n = 0; n < count; n++)
      rig.on(first + step * n, 100, p);
    std::vector<float> l(256), r(256);
    for(int b = 0; b < 40; b++)
      rig.s->render(p, l.data(), r.data(), 256);
    const int blocks = int(5. * 48000. / 256.);
    const auto t0 = std::chrono::steady_clock::now();
    for(int b = 0; b < blocks; b++)
      rig.s->render(p, l.data(), r.data(), 256);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("picoplus, %s: %.2f %% of one core at 48 kHz\n", what, 100. * took / 5.);
  };
  auto typical = plain();
  typical.filter = FilterMode::LowPass;
  typical.cutoff = 6000.f;
  typical.sanitize();
  bench("16 voices around C3, nothing moving", typical, 16, 44, 1);
  auto worst = typical;
  worst.unison = 2;
  worst.shimmer = 0.5f;
  worst.noise = 0.3f;
  worst.lfos[0] = {ModTarget::Pitch, LfoShape::Sine, 0.2f, 0.2f, 0.f, 0.f};
  worst.sanitize();
  bench("16 voices of 512 sines from C1, unison, shimmer, noise, vibrato", worst, 16, 24, 1);
  // Harmonize moves every partial, and the vibrato makes it recomputed
  // every period; Strum makes every note wait
  auto harmonized = worst;
  harmonized.harmonize = 0.8f;
  harmonized.chord = Chord::Minor7;
  harmonized.strum = 0.5f;
  harmonized.sanitize();
  bench("the same, harmonized and strummed", harmonized, 16, 24, 1);
}
