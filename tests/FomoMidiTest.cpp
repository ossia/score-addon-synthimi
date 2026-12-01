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

TEST_CASE("FoMo lets go of a note on its own channel only", "[synthimi][fomo]")
{
  auto rig = std::make_unique<Rig>();
  rig->on(60, 0);
  rig->on(60, 1);
  rig->run(0.1);
  rig->off(60, 1);
  // The release is 0.4 s; the note on channel 1 sustains
  CHECK(rig->run(2.) > 1e-3);
  rig->off(60, 0);
  CHECK(rig->run(3.) < 1e-5);
}

TEST_CASE("FoMo plays its notes at their timestamps", "[synthimi][fomo]")
{
  auto rig = std::make_unique<Rig>(256, 256);
  rig->on(60, 0, 100);
  rig->tick(256);
  for(int i = 0; i < 100; i++)
    REQUIRE(rig->outL[std::size_t(i)] == 0.f);
  float after = 0.f;
  for(int i = 100; i < 256; i++)
    after = std::max(after, std::abs(rig->outL[std::size_t(i)]));
  CHECK(after > 1e-3);
}

TEST_CASE("FoMo renders a block with notes as the same blocks cut at the notes",
          "[synthimi][fomo]")
{
  auto whole = std::make_unique<Rig>(256, 256);
  auto cut = std::make_unique<Rig>(256, 256);
  whole->on(60);
  whole->on(67, 0, 40);
  whole->off(60, 0, 200);
  whole->tick(256);

  cut->on(60);
  cut->tick(40);
  cut->on(67);
  cut->tick(160);
  cut->off(60);
  cut->tick(56);

  REQUIRE(whole->outL.size() == cut->outL.size());
  CHECK(whole->outL == cut->outL);
}

namespace
{
float largest_step(const std::vector<float>& x, std::size_t from, std::size_t to)
{
  float step = 0.f;
  for(std::size_t i = std::max<std::size_t>(from, 1); i < to && i < x.size(); i++)
    step = std::max(step, std::abs(x[i] - x[i - 1]));
  return step;
}
}

// Every voice held, the next note takes the oldest one: what it played must
// not stop dead. One loud sine voice, the oldest, among fifteen inaudible.
TEST_CASE("FoMo takes over a stolen voice without a step", "[synthimi][fomo]")
{
  auto rig = std::make_unique<Rig>();
  auto& in = rig->fomo.inputs;
  auto cells = Synthimi::Fomo::defaultMatrix();
  cells[1] = 0.f; // no FM: op 1 alone, a sine
  in.matrix.value = cells;
  in.vel_0.value = 1.f;
  in.attack_0.value = 0.001f;
  rig->push(0x90, 60, 127);
  rig->run(0.05);
  for(int n = 0; n < 15; n++)
    rig->push(0x90, 61 + n, 1);
  rig->run(0.1);
  const auto steal = rig->outL.size();
  const float steady = largest_step(rig->outL, steal - 2000, steal);
  rig->push(0x90, 80, 1);
  rig->run(0.05);
  const float at_steal = largest_step(rig->outL, steal - 1, steal + 2000);
  INFO("largest step: " << steady << " before, " << at_steal << " at the steal");
  CHECK(at_steal < 1.5f * steady);

  // The note that took the voice plays, once the old one faded out
  auto playing = [&](int note) {
    for(auto& g : rig->fomo.groups)
      for(int l = 0; l < Synthimi::Lanes; l++)
        if(g.active[std::size_t(l)] && g.gate[std::size_t(l)] && !g.stealing[std::size_t(l)]
           && g.note[std::size_t(l)] == note)
          return true;
    return false;
  };
  CHECK(playing(80));
  CHECK(!playing(60));

  // A note let go while the voice it takes fades out never starts
  rig->push(0x90, 81, 1);
  rig->run(0.001);
  rig->push(0x80, 81, 0);
  rig->run(0.05);
  CHECK(!playing(81));
}
