// FoMo's LFO Delay: each voice plays without the LFO for the delay from its
// own note-on, then the LFO fades in over half the delay, as on Cordito.
#include <Fomo/Fomo.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <memory>
#include <vector>

namespace
{
constexpr double rate = 48000.;
constexpr int block = 64;

std::size_t at(double seconds)
{
  return std::size_t(seconds * rate);
}

struct Rig
{
  Synthimi::Fomo fomo;
  std::vector<float> l = std::vector<float>(block), r = std::vector<float>(block);
  float* channels[2]{l.data(), r.data()};
  std::vector<float> out;

  //! Op 1 alone, a sine held at full level; `lfo` sets the LFO's depths
  Rig(bool lfo, Synthimi::LfoShape shape, float period, float am, float pitch, float delay)
  {
    fomo.prepare(
        halp::setup{.input_channels = 0, .output_channels = 2, .frames = block, .rate = rate});
    fomo.outputs.audio.samples = channels;
    fomo.outputs.audio.channels = 2;
    fomo.inputs.midi.midi_messages.reserve(16);
    auto& in = fomo.inputs;
    auto cells = Synthimi::Fomo::defaultMatrix();
    cells[1] = 0.f;
    in.matrix.value = cells;
    in.attack_0.value = 0.001f;
    in.sustain_0.value = 1.f;
    in.lfo_shape.value = shape;
    in.lfo_period.value = period;
    in.lfo_delay.value = delay;
    in.am_0.value = lfo ? am : 0.f;
    in.lfo_pitch.value = lfo ? pitch : 0.f;
  }

  void push(unsigned char status, int note, int vel)
  {
    halp::midi_msg msg;
    msg.bytes = {status, (unsigned char)note, (unsigned char)vel};
    fomo.inputs.midi.midi_messages.push_back(msg);
  }
  void on(int note) { push(0x90, note, 100); }
  void off(int note) { push(0x80, note, 0); }

  //! Runs until `seconds` of audio were played in all
  void until(double seconds)
  {
    while(out.size() < at(seconds))
    {
      fomo(block);
      fomo.inputs.midi.midi_messages.clear();
      out.insert(out.end(), l.begin(), l.end());
    }
  }
};

float largest_difference(
    const std::vector<float>& a, const std::vector<float>& b, std::size_t from, std::size_t to)
{
  float d = 0.f;
  for(std::size_t i = from; i < to && i < a.size() && i < b.size(); i++)
    d = std::max(d, std::abs(a[i] - b[i]));
  return d;
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to)
{
  double s = 0.;
  for(std::size_t i = from; i < to; i++)
    s += double(x[i]) * x[i];
  return std::sqrt(s / double(to - from));
}
}

TEST_CASE("FoMo's LFO has no effect during its delay, then fades in over half of it",
          "[synthimi][fomo][lfo]")
{
  using enum Synthimi::LfoShape;
  // A rising saw this slow stays near -1: the AM holds the level near
  // 1 - fade, so the level read against the dry rig is the fade itself
  constexpr float delay = 0.5f;
  constexpr double start = 0.25;
  auto wet = std::make_unique<Rig>(true, SawUp, 100.f, 1.f, 0.f, delay);
  auto dry = std::make_unique<Rig>(false, SawUp, 100.f, 1.f, 0.f, delay);
  for(auto* rig : {wet.get(), dry.get()})
  {
    rig->until(start);
    rig->on(60);
    rig->until(start + 2. * delay);
  }

  CHECK(largest_difference(wet->out, dry->out, at(start), at(start + delay)) == 0.f);

  auto level = [&](double t) {
    return rms(wet->out, at(t), at(t + 0.01)) / rms(dry->out, at(t), at(t + 0.01));
  };
  INFO("level at the end of the delay: " << level(start + delay));
  CHECK(level(start + delay) > 0.95);
  INFO("level halfway through the fade: " << level(start + 1.25 * delay));
  CHECK(level(start + 1.25 * delay) > 0.44);
  CHECK(level(start + 1.25 * delay) < 0.56);
  INFO("level once faded in: " << level(start + 1.5 * delay));
  CHECK(level(start + 1.5 * delay) < 0.05);
}

TEST_CASE("FoMo's LFO delay starts at each voice's own note-on", "[synthimi][fomo][lfo]")
{
  using enum Synthimi::LfoShape;
  constexpr float delay = 0.3f;
  constexpr double second = 1.;
  auto both = std::make_unique<Rig>(true, Sine, 0.2f, 0.5f, 0.5f, delay);
  auto first = std::make_unique<Rig>(true, Sine, 0.2f, 0.5f, 0.5f, delay);
  auto later = std::make_unique<Rig>(true, Sine, 0.2f, 0.5f, 0.5f, delay);
  auto laterDry = std::make_unique<Rig>(false, Sine, 0.2f, 0.5f, 0.5f, delay);

  both->on(60);
  first->on(60);
  for(auto* rig : {both.get(), first.get(), later.get(), laterDry.get()})
    rig->until(second);
  both->on(67);
  later->on(67);
  laterDry->on(67);
  for(auto* rig : {both.get(), first.get(), later.get(), laterDry.get()})
    rig->until(second + 3. * delay);

  // The later note alone plays dry for its delay...
  CHECK(largest_difference(later->out, laterDry->out, at(second), at(second + delay)) == 0.f);
  CHECK(largest_difference(later->out, laterDry->out, at(second + delay), later->out.size())
        > 1e-3f);

  // ...and so it does next to the first note, already modulated
  std::vector<float> sum(both->out.size());
  for(std::size_t i = 0; i < sum.size(); i++)
    sum[i] = first->out[i] + later->out[i];
  CHECK(largest_difference(first->out, both->out, at(delay), at(second)) == 0.f);
  CHECK(largest_difference(sum, both->out, 0, sum.size()) < 1e-5f);
}

TEST_CASE("FoMo's LFO delay starts again on each note of a voice", "[synthimi][fomo][lfo]")
{
  using enum Synthimi::LfoShape;
  constexpr float delay = 0.3f;
  constexpr double again = 1.;
  // AM only: the LFO leaves the phases alone, so a rig without it plays the
  // very same samples whenever the LFO does nothing
  auto wet = std::make_unique<Rig>(true, Sine, 0.2f, 1.f, 0.f, delay);
  auto dry = std::make_unique<Rig>(false, Sine, 0.2f, 1.f, 0.f, delay);

  SECTION("the key played again while held")
  {
    for(auto* rig : {wet.get(), dry.get()})
    {
      rig->on(60);
      rig->until(again);
      rig->on(60);
      rig->until(again + 2. * delay);
    }
    CHECK(largest_difference(wet->out, dry->out, at(delay * 1.5), at(again)) > 1e-3f);
    CHECK(largest_difference(wet->out, dry->out, at(again), at(again + delay)) == 0.f);
    CHECK(largest_difference(wet->out, dry->out, at(again + delay), wet->out.size()) > 1e-3f);
  }

  SECTION("the key played again while its release rings")
  {
    for(auto* rig : {wet.get(), dry.get()})
    {
      rig->fomo.inputs.release_0.value = 0.02f;
      rig->on(60);
      rig->until(again - 0.005);
      rig->off(60);
      rig->until(again);
      rig->on(60);
      rig->until(again + 2. * delay);
    }
    // The released voice rings on in its own lane, modulated, until 20 ms
    const double tailEnded = again + 0.05;
    CHECK(largest_difference(wet->out, dry->out, at(again), at(again + 0.01)) > 1e-4f);
    CHECK(largest_difference(wet->out, dry->out, at(tailEnded), at(again + delay)) == 0.f);
    CHECK(largest_difference(wet->out, dry->out, at(again + delay), wet->out.size()) > 1e-3f);
  }
}
