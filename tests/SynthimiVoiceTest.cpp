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
