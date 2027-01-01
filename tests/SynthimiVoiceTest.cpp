// Synthimi's voices: the MIDI it plays, its glides, its envelopes and pan.
#include <Synthimi/SynthimiModel.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <vector>

namespace
{
struct Rig
{
  Synthimi::Synthimi s;
  std::vector<double> l, r;
  double* channels[2]{};
  int frames{};
  static constexpr double rate = 48000.;

  explicit Rig(int frames = 64)
      : frames{frames}
  {
    l.resize(frames);
    r.resize(frames);
    s.prepare(halp::setup{
        .input_channels = 0, .output_channels = 2, .frames = frames, .rate = rate});
    channels[0] = l.data();
    channels[1] = r.data();
    s.outputs.audio.samples = channels;
  }
  using Mode = decltype(Synthimi::Synthimi::inputs.poly_mode.value);
  void mode(Mode m) { s.inputs.poly_mode.value = m; }

  void push(unsigned char b0, unsigned char b1, unsigned char b2)
  {
    halp::midi_msg msg;
    msg.bytes = {b0, b1, b2};
    s.inputs.midi.midi_messages.push_back(msg);
  }
  void on(int note, int ch = 0) { push(0x90 | ch, note, 100); }
  void off(int note, int ch = 0) { push(0x80 | ch, note, 0); }
  void cc(int num, int value, int ch = 0) { push(0xB0 | ch, num, value); }

  //! One block; its peak.
  double block()
  {
    s(halp::tick{frames});
    s.inputs.midi.midi_messages.clear();
    double peak = 0.;
    for(int i = 0; i < frames; i++)
      peak = std::max({peak, std::abs(l[i]), std::abs(r[i])});
    return peak;
  }
  //! Runs `seconds` of audio; returns the peak of the last block.
  double run(double seconds)
  {
    double peak = 0.;
    const int blocks = std::max(1, int(seconds * rate / frames));
    for(int b = 0; b < blocks; b++)
      peak = block();
    return peak;
  }
};
}

TEST_CASE("Synthimi in mono plays the notes after the last key let go", "[synthimi]")
{
  auto rig = std::make_unique<Rig>();
  rig->mode(Rig::Mode::Mono);
  rig->on(60);
  CHECK(rig->run(0.1) > 1e-3);

  // One buffer: the only key held is let go, then another is played
  rig->off(60);
  rig->on(62);
  CHECK(rig->run(0.5) > 1e-3);
  CHECK(rig->s.mono.main.pitch == 62.);

  rig->off(62);
  CHECK(rig->run(3.) < 1e-4);
}

TEST_CASE("Synthimi glides from where the pitch is when a glide is retargeted", "[synthimi]")
{
  auto rig = std::make_unique<Rig>(1);
  rig->mode(Rig::Mode::Mono);
  rig->s.inputs.portamento.value = 0.1f;
  rig->on(60);
  rig->run(0.05);
  rig->on(64);
  rig->run(0.05); // half way to 64
  const double mid = rig->s.mono.main.pitch;
  CHECK(mid > 61.);
  CHECK(mid < 63.);

  rig->on(67);
  double prev = mid, highest = mid, largest_step = 0.;
  for(int i = 0; i < 9600; i++)
  {
    rig->block();
    const double p = rig->s.mono.main.pitch;
    highest = std::max(highest, p);
    largest_step = std::max(largest_step, std::abs(p - prev));
    prev = p;
  }
  // Up to 67 in 0.1 s, never past it, by steps of a glide
  CHECK(highest <= 67. + 1e-9);
  CHECK(prev == 67.);
  CHECK(largest_step < 2. * (67. - mid) / 4800.);
}

TEST_CASE("Synthimi with no portamento goes straight to the next legato note", "[synthimi]")
{
  auto rig = std::make_unique<Rig>(1);
  rig->mode(Rig::Mode::Mono);
  rig->s.inputs.portamento.value = 0.f;
  rig->on(60);
  rig->run(0.05);
  rig->on(62);
  double highest = 0.;
  for(int i = 0; i < 64; i++)
  {
    rig->block();
    highest = std::max(highest, rig->s.mono.main.pitch);
  }
  CHECK(highest == 62.);
  CHECK(rig->s.mono.main.pitch == 62.);
}

TEST_CASE("Synthimi leaves the global rand() sequence alone", "[synthimi]")
{
  auto rig = std::make_unique<Rig>();
  rig->s.inputs.osc0_waveform.value = Synthimi::Waveform::Noise;
  rig->s.inputs.unison.value = 8;
  std::srand(1234);
  const int expected = std::rand();
  std::srand(1234);
  rig->on(60);
  rig->on(64);
  CHECK(rig->run(0.05) > 1e-3);
  CHECK(std::rand() == expected);
}

TEST_CASE("Synthimi limits unison to the available subvoices", "[synthimi]")
{
  auto rig = std::make_unique<Rig>(256);
  auto reference = std::make_unique<Rig>(256);
  rig->on(60);
  reference->on(60);

  const auto compare = [&](int requested, int expected) {
    CAPTURE(requested, expected);
    rig->s.inputs.unison.value = requested;
    reference->s.inputs.unison.value = expected;
    rig->block();
    REQUIRE(reference->block() > 0.);
    CHECK(rig->l == reference->l);
    CHECK(rig->r == reference->r);
    CHECK(rig->s.inputs.unison.value == requested);
  };
  compare(-1, 0);
  compare(8, 8);
  const auto& unison = rig->s.voices.active.back().unison;
  CHECK(unison[7].phase[0] != 0.);
  CHECK(unison[8].phase[0] == 0.);
  compare(37, 16);
}

TEST_CASE("Synthimi spreads its unison voices around the centre", "[synthimi]")
{
  auto rig = std::make_unique<Rig>();
  rig->s.inputs.unison.value = 16;
  double sum = 0., lo = 1., hi = 0.;
  int count = 0;
  for(int n = 0; n < 64; n++)
  {
    rig->on(60);
    rig->block();
    for(auto& u : rig->s.voices.active.back().unison)
    {
      sum += u.pan;
      lo = std::min(lo, u.pan);
      hi = std::max(hi, u.pan);
      count++;
    }
    rig->off(60);
    rig->run(1.);
  }
  const double mean = sum / count;
  INFO("pan mean " << mean << " in [" << lo << ", " << hi << "]");
  CHECK(std::abs(mean - 0.5) < 0.01);
  CHECK(lo < 0.5);
  CHECK(hi > 0.5);
  CHECK(std::abs((0.5 - lo) - (hi - 0.5)) < 0.01);
}

TEST_CASE("Synthimi releases the filter envelope with the note", "[synthimi]")
{
  auto rig = std::make_unique<Rig>();
  auto& in = rig->s.inputs;
  in.filt_env.value = true;
  in.filt_sustain.value = 1.f;
  in.filt_release.value = 0.05f;
  in.amp_release.value = 2.f;

  SECTION("poly")
  {
    rig->on(60);
    rig->run(0.3);
    rig->off(60);
    rig->run(0.2);
    REQUIRE(rig->s.voices.active.size() == 1);
    auto& v = rig->s.voices.active.front();
    CHECK(v.filt_adsr.released());
    CHECK(v.filt_adsr.value() < 0.01);
  }
  SECTION("mono")
  {
    rig->mode(Rig::Mode::Mono);
    rig->on(60);
    rig->run(0.3);
    rig->off(60);
    rig->run(0.2);
    CHECK(rig->s.mono.filt_adsr.released());
    CHECK(rig->s.mono.filt_adsr.value() < 0.01);
  }
}

TEST_CASE("Synthimi holds the notes under the sustain pedal", "[synthimi]")
{
  auto rig = std::make_unique<Rig>();
  SECTION("poly") { rig->mode(Rig::Mode::Poly); }
  SECTION("mono") { rig->mode(Rig::Mode::Mono); }
  rig->on(60);
  rig->run(0.1);
  rig->cc(64, 127);
  rig->off(60);
  CHECK(rig->run(1.) > 1e-3);
  rig->cc(64, 0);
  CHECK(rig->run(3.) < 1e-4);
}

TEST_CASE("Synthimi's pedal holds the notes of its own channel only", "[synthimi]")
{
  auto rig = std::make_unique<Rig>();
  rig->on(60, 0);
  rig->run(0.1);
  rig->cc(64, 127, 1);
  rig->off(60, 0);
  CHECK(rig->run(3.) < 1e-4);
}

TEST_CASE("Synthimi releases every note on all notes off", "[synthimi]")
{
  auto rig = std::make_unique<Rig>();
  SECTION("poly") { rig->mode(Rig::Mode::Poly); }
  SECTION("mono") { rig->mode(Rig::Mode::Mono); }
  rig->on(60);
  rig->on(64);
  rig->run(0.1);
  rig->cc(123, 0);
  CHECK(rig->run(3.) < 1e-4);
  // Nothing left held: a new note plays and stops
  rig->on(67);
  CHECK(rig->run(0.1) > 1e-3);
  rig->off(67);
  CHECK(rig->run(3.) < 1e-4);
}

// MIDI 1.0: All Notes Off is a note-off for every key, which the pedal holds
TEST_CASE("Synthimi's all notes off leaves the pedal's notes to the pedal", "[synthimi]")
{
  auto rig = std::make_unique<Rig>();
  SECTION("poly") { rig->mode(Rig::Mode::Poly); }
  SECTION("mono") { rig->mode(Rig::Mode::Mono); }
  rig->cc(64, 127);
  rig->on(60);
  rig->on(64);
  rig->run(0.1);
  rig->cc(123, 0);
  CHECK(rig->run(1.) > 1e-3);
  rig->cc(64, 0);
  CHECK(rig->run(3.) < 1e-4);
}

TEST_CASE("Synthimi is silent at once on all sound off", "[synthimi]")
{
  auto rig = std::make_unique<Rig>();
  rig->s.inputs.amp_release.value = 8.f;
  SECTION("poly") { rig->mode(Rig::Mode::Poly); }
  SECTION("mono") { rig->mode(Rig::Mode::Mono); }
  rig->cc(64, 127);
  rig->on(60);
  rig->on(64);
  rig->run(0.1);
  rig->off(60);
  rig->cc(120, 0);
  CHECK(rig->block() == 0.);
  // The pedal was let go with the sound
  rig->s.inputs.amp_release.value = 0.1f;
  rig->on(67);
  CHECK(rig->run(0.1) > 1e-3);
  rig->off(67);
  CHECK(rig->run(3.) < 1e-4);
}

TEST_CASE("Synthimi's reset all controllers lets the pedal go", "[synthimi]")
{
  auto rig = std::make_unique<Rig>();
  SECTION("poly") { rig->mode(Rig::Mode::Poly); }
  SECTION("mono") { rig->mode(Rig::Mode::Mono); }
  rig->cc(64, 127);
  rig->on(60);
  rig->run(0.1);
  rig->off(60);
  CHECK(rig->run(1.) > 1e-3);
  rig->cc(121, 0);
  CHECK(rig->run(3.) < 1e-4);
}

TEST_CASE("Synthimi's voice storage is the size of its polyphony", "[synthimi]")
{
  INFO("sizeof(Voice) " << sizeof(Synthimi::Voice) << ", sizeof(Synthimi) "
                        << sizeof(Synthimi::Synthimi));
  CHECK(sizeof(Synthimi::Voices) <= (Synthimi::max_voices + 1) * sizeof(Synthimi::Voice));
  CHECK(sizeof(Synthimi::Synthimi) < (Synthimi::max_voices + 8) * sizeof(Synthimi::Voice));
}
