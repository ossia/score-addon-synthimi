// Kaboom's notes and choke groups, in the order and at the times they come.
#include <Kaboom/Kaboom.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <memory>
#include <vector>

namespace
{
constexpr double rate = 48000.;

struct Rig
{
  kbm::Kaboom kaboom;
  static constexpr int frames = 256;
  std::vector<double> l = std::vector<double>(frames), r = std::vector<double>(frames);
  double* channels[2]{l.data(), r.data()};
  std::vector<double> outL, outR;

  Rig()
  {
    kaboom.prepare(
        halp::setup{.input_channels = 0, .output_channels = 2, .frames = frames, .rate = rate});
    kaboom.outputs.audio.samples = channels;
    kaboom.inputs.volume.value = 1.f;
  }
  void hit(int key, int ts = 0, int velocity = 100)
  {
    halp::midi_msg msg;
    msg.bytes = {0x90, (unsigned char)key, (unsigned char)velocity};
    msg.timestamp = ts;
    kaboom.inputs.midi.midi_messages.push_back(msg);
  }
  void tick(int n)
  {
    kaboom(halp::tick{n});
    kaboom.inputs.midi.midi_messages.clear();
    outL.insert(outL.end(), l.begin(), l.begin() + n);
    outR.insert(outR.end(), r.begin(), r.begin() + n);
  }
  //! The peak of `seconds` of audio
  double run(double seconds)
  {
    const auto from = outL.size();
    for(int b = 0; b < std::max(1, int(seconds * rate / frames)); b++)
      tick(frames);
    double peak = 0.;
    for(auto i = from; i < outL.size(); i++)
      peak = std::max({peak, std::abs(outL[i]), std::abs(outR[i])});
    return peak;
  }
};

//! A closed hat on 42 and an open one on 46, which choke each other
void hats(Rig& rig)
{
  auto& closed = rig.kaboom.inputs.s1;
  auto& open = rig.kaboom.inputs.s2;
  closed.midi_key.value = 42;
  open.midi_key.value = 46;
  closed.choke.value = 1;
  open.choke.value = 1;
  closed.pan.value = -1.f;
  open.pan.value = 1.f;
  open.decay.value = 2.f;
  open.amp_decay.value = 2.f;
}
}

TEST_CASE("Kaboom plays a closed then an open hat of the same block", "[synthimi][kaboom]")
{
  auto whole = std::make_unique<Rig>();
  auto cut = std::make_unique<Rig>();
  hats(*whole);
  hats(*cut);

  whole->hit(42, 10);
  whole->hit(46, 100);
  whole->tick(256);

  cut->tick(10);
  cut->hit(42);
  cut->tick(90);
  cut->hit(46);
  cut->tick(156);

  // The closed hat, alone on the left, sounds from 10 until the open one
  double closed = 0.;
  for(int i = 10; i < 100; i++)
    closed = std::max(closed, std::abs(whole->outL[std::size_t(i)]));
  CHECK(closed > 1e-3);
  CHECK(whole->outL == cut->outL);
  CHECK(whole->outR == cut->outR);
}

TEST_CASE("Kaboom chokes an open hat when the closed one is struck, not before",
          "[synthimi][kaboom]")
{
  auto whole = std::make_unique<Rig>();
  auto cut = std::make_unique<Rig>();
  hats(*whole);
  hats(*cut);
  whole->hit(46);
  cut->hit(46);
  whole->run(0.1);
  cut->run(0.1);

  whole->hit(42, 128);
  whole->tick(256);
  cut->tick(128);
  cut->hit(42);
  cut->tick(128);
  CHECK(whole->outR == cut->outR);
}

TEST_CASE("Kaboom chokes the group of every channel a key plays", "[synthimi][kaboom]")
{
  auto rig = std::make_unique<Rig>();
  auto& in = rig->kaboom.inputs;
  // 42 plays s1 in group 1 and s2 in group 2, both silent
  in.s1.midi_key.value = 42;
  in.s2.midi_key.value = 42;
  in.s1.choke.value = 1;
  in.s2.choke.value = 2;
  in.s1.level.value = 0.f;
  in.s2.level.value = 0.f;
  // s3 rings in group 1, s4 in group 2
  for(auto* c : {&in.s3, &in.s4})
  {
    c->decay.value = 4.f;
    c->amp_decay.value = 4.f;
    c->level.value = 0.f;
  }
  in.s3.midi_key.value = 50;
  in.s4.midi_key.value = 51;
  in.s3.choke.value = 1;
  in.s4.choke.value = 2;

  for(auto* ringing : {&in.s3, &in.s4})
  {
    INFO((ringing == &in.s3 ? "group 1" : "group 2"));
    in.s3.level.value = 0.f;
    in.s4.level.value = 0.f;
    ringing->level.value = 1.f;
    rig->hit(ringing->midi_key.value);
    CHECK(rig->run(0.1) > 1e-3);
    rig->hit(42);
    rig->run(0.05);
    CHECK(rig->run(0.05) < 1e-5);
  }
}

// A drum struck again while it rings: its amplitude envelope, which scales
// what still rings of the previous strike, goes to the new peak in a ramp
// of 1 ms, not in one sample.
TEST_CASE("Kaboom's amplitude envelope has no step on a strike while it rings",
          "[synthimi][kaboom]")
{
  for(int second : {10, 127})
  {
    const int first = second == 10 ? 127 : 10;
    INFO("velocity " << first << " then " << second);
    auto rig = std::make_unique<Rig>();
    auto& d = rig->kaboom.inputs.s1;
    auto& env = rig->kaboom.states[0].ampEnv;
    d.amp_decay.value = 2.f;
    rig->hit(d.midi_key.value, 0, first);
    rig->run(0.2);
    const float before = env.value;
    rig->hit(d.midi_key.value, 0, second);
    float prev = before, step = 0.f;
    for(int i = 0; i < 256; i++)
    {
      rig->tick(1);
      step = std::max(step, std::abs(env.value - prev));
      prev = env.value;
    }
    INFO("from " << before << " to " << prev);
    CHECK(std::abs(prev - before) > 0.3f);
    CHECK(step < std::abs(prev - before) / 40.f);
  }
}
