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
TEST_CASE("Kaboom ramps the envelope of an accumulating strike while it rings",
          "[synthimi][kaboom]")
{
  for(int second : {10, 127})
  {
    const int first = second == 10 ? 127 : 10;
    INFO("velocity " << first << " then " << second);
    auto rig = std::make_unique<Rig>();
    auto& d = rig->kaboom.inputs.s1;
    rig->kaboom.inputs.retrigger_1.value = kbm::Retrigger::Accumulate;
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

TEST_CASE("Kaboom retriggers the body even at a cancelling strike interval",
          "[synthimi][kaboom]")
{
  // The original Deep Cellar membrane, without the direct click. At 150 BPM
  // the sixth eighth-note impulse nearly cancels the previous vibration.
  for(auto mode : {kbm::Retrigger::Reset, kbm::Retrigger::Damped,
                   kbm::Retrigger::Accumulate})
  {
    INFO("mode " << int(mode));
    auto rig = std::make_unique<Rig>();
    auto& in = rig->kaboom.inputs;
    in.retrigger_1.value = mode;
    auto& d = in.s1;
    d.midi_key.value = 35; // Isolate this voice: all eight default to key 36.
    d.modes.value = 1;
    d.pitch.value = 34.f;
    d.pitch_env.value = 18.f;
    d.pitch_decay.value = 0.04f;
    d.decay.value = 5.70836f;
    d.tension.value = 0.082168f;
    d.mallet_hard.value = 0.984528f;
    d.mallet_alpha.value = 1.496586f;
    d.mallet_damp.value = 16.050175f;
    d.mallet_mass.value = 0.019917f;
    d.strike_vel.value = 3.56916f;
    d.amp_decay.value = 4.237258f;
    d.transient.value = 0.f;

    constexpr int step = 9600;
    for(int i = 0; i < 6; ++i)
    {
      rig->hit(d.midi_key.value, 0, 127);
      for(int remaining = step; remaining > 0; remaining -= Rig::frames)
        rig->tick(std::min(remaining, Rig::frames));
    }
    auto energy = [&](int hit) {
      double e = 0.;
      for(int j = 48; j < 2880; ++j)
      {
        double y = rig->outL[hit * step + j];
        e += y * y;
      }
      return e;
    };
    REQUIRE(energy(0) > 0.01);
    for(int i = 1; i < 6; ++i)
    {
      const double ratio = std::sqrt(energy(i) / energy(0));
      INFO("strike " << i + 1 << ", relative RMS " << ratio);
      if(mode == kbm::Retrigger::Reset)
        CHECK(std::abs(ratio - 1.) < 1e-5);
      else if(mode == kbm::Retrigger::Damped)
      {
        CHECK(ratio > 0.6);
        CHECK(ratio < 1.4);
        CHECK(std::abs(ratio - 1.) > 0.001);
      }
      else if(i == 5)
        CHECK(ratio < 0.35);
    }
  }
}

TEST_CASE("Kaboom smooths the retrigger seam without fading out the next beater",
          "[synthimi][kaboom]")
{
  for(auto mode : {kbm::Retrigger::Reset, kbm::Retrigger::Damped})
  {
    auto rig = std::make_unique<Rig>();
    auto& in = rig->kaboom.inputs;
    in.retrigger_1.value = mode;
    auto& d = in.s1;
    d.midi_key.value = 35; // Isolate this voice: all eight default to key 36.
    d.mallet_hard.value = 1.f;
    d.mallet_mass.value = 0.002f;
    d.amp_attack.value = 0.05f;
    d.vel_amp.value = 1.f;
    rig->hit(d.midi_key.value, 0, 10);
    rig->tick(256);
    rig->hit(d.midi_key.value, 53, 127);
    rig->tick(256);
    CHECK(std::abs(rig->l[53] - rig->l[52]) < 1e-6);
    // The full contact ends in the first millisecond, long before the body.
    const auto peak = *std::max_element(rig->l.begin() + 53, rig->l.begin() + 101);
    CHECK(peak > 0.15);
    CHECK(rig->kaboom.states[0].ampEnv.value < 0.1f);
  }
}

TEST_CASE("Kaboom selects retrigger per pad and applies it to flam repeats",
          "[synthimi][kaboom]")
{
  auto rig = std::make_unique<Rig>();
  auto& in = rig->kaboom.inputs;
  REQUIRE(in.retrigger_1.value == kbm::Retrigger::Reset);
  in.retrigger_8.value = kbm::Retrigger::Damped;
  in.s8.flam_count.value = 2;
  in.s8.flam_time.value = 0.01f;
  in.s8.flam_rand.value = 0.f;
  rig->kaboom.process_message({7});
  rig->tick(256);
  auto& st = rig->kaboom.states[7];
  CHECK(st.retrigger == kbm::Retrigger::Damped);
  in.retrigger_8.value = kbm::Retrigger::Reset;
  rig->tick(128);
  CHECK(st.retrigger == kbm::Retrigger::Damped);
  rig->tick(128);
  CHECK(st.retrigger == kbm::Retrigger::Reset);
  CHECK(st.fadeRemaining > 0);
}
