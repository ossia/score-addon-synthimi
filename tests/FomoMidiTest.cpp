// FoMo's MIDI and its audio thread: notes at their timestamps, note-offs on
// their own channel, and nothing allocated while it plays.
#include "AllocationCounter.hpp"

#include <Fomo/Fomo.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <memory>
#include <vector>

#include <ossia/math/safe_math.hpp>

namespace
{
constexpr double rate = 48000.;

struct Rig
{
  Synthimi::Fomo fomo;
  int frames{};
  std::vector<float> l, r;
  float* channels[2]{};
  std::vector<float> outL, outR;

  explicit Rig(int prepared = 64, int largest = 64)
      : frames{prepared}
  {
    l.resize(largest);
    r.resize(largest);
    channels[0] = l.data();
    channels[1] = r.data();
    fomo.prepare(halp::setup{
        .input_channels = 0, .output_channels = 2, .frames = prepared, .rate = rate});
    fomo.outputs.audio.samples = channels;
    fomo.outputs.audio.channels = 2;
    fomo.inputs.midi.midi_messages.reserve(64);
    outL.reserve(std::size_t(rate * 4));
    outR.reserve(std::size_t(rate * 4));
  }
  void push(unsigned char status, int d1, int d2, int ts = 0)
  {
    halp::midi_msg msg;
    msg.bytes = {status, (unsigned char)d1, (unsigned char)d2};
    msg.timestamp = ts;
    fomo.inputs.midi.midi_messages.push_back(msg);
  }
  void on(int note, int ch = 0, int ts = 0) { push(0x90 | ch, note, 100, ts); }
  void off(int note, int ch = 0, int ts = 0) { push(0x80 | ch, note, 0, ts); }

  //! One call of `n` frames, appended to outL / outR
  void tick(int n)
  {
    fomo(n);
    fomo.inputs.midi.midi_messages.clear();
    for(int i = 0; i < n; i++)
    {
      REQUIRE(ossia::safe_isfinite(l[i]));
      outL.push_back(l[i]);
      outR.push_back(r[i]);
    }
  }
  //! `seconds` in blocks of the prepared size; the peak of the last one
  float run(double seconds)
  {
    float peak = 0.f;
    for(int b = 0; b < std::max(1, int(seconds * rate / frames)); b++)
    {
      tick(frames);
      peak = 0.f;
      for(int i = 0; i < frames; i++)
        peak = std::max(peak, std::abs(l[i]));
    }
    return peak;
  }
};
}

TEST_CASE("FoMo plays a matrix of the wrong size as the default one, allocating nothing",
          "[synthimi][fomo]")
{
  auto a = std::make_unique<Rig>();
  auto b = std::make_unique<Rig>();
  a->fomo.inputs.matrix.value = Synthimi::Fomo::defaultMatrix();
  b->fomo.inputs.matrix.value = {0.5f, 0.5f};
  a->on(60);
  b->on(60);
  a->run(0.1);
  g_allocs = 0;
  g_watch = true;
  b->run(0.1);
  g_watch = false;
  CHECK(g_allocs == 0);
  CHECK(b->outL == a->outL);
  CHECK(a->outL.size() > 0);
}

TEST_CASE("FoMo plays a block larger than prepared, allocating nothing", "[synthimi][fomo]")
{
  auto a = std::make_unique<Rig>(64, 1024);
  auto b = std::make_unique<Rig>(64, 1024);
  a->fomo.inputs.lfo_pitch.value = 2.f;
  b->fomo.inputs.lfo_pitch.value = 2.f;
  a->on(60);
  b->on(60);
  for(int i = 0; i < 16; i++)
    a->tick(64);
  g_allocs = 0;
  g_watch = true;
  b->tick(1024);
  g_watch = false;
  CHECK(g_allocs == 0);
  REQUIRE(a->outL.size() == b->outL.size());
  CHECK(b->outL == a->outL);
}
