// Kabang and Minibang's sampler: samples of any channel count, tuning, the
// envelopes, and nothing allocated while they play.
#include "AllocationCounter.hpp"

#include <Kabang/Kabang.hpp>
#include <Kabang/Minibang.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <vector>

namespace
{
constexpr int rate = 48000;
constexpr int block = 64;

//! A sample of `channels` channels, channel c a sine of `frequency` * (c + 1) Hz
struct Sample
{
  std::vector<std::vector<float>> data;
  std::vector<const float*> pointers;
  Sample(int channels, int frames, double frequency = 500.)
  {
    for(int c = 0; c < channels; c++)
    {
      auto& d = data.emplace_back(frames);
      for(int i = 0; i < frames; i++)
        d[i] = 0.2f * std::sin(2. * 3.141592653589793 * frequency * (c + 1) * i / rate);
      pointers.push_back(d.data());
    }
  }
  halp::soundfile_view<float> view()
  {
    return {
        .data = pointers.data(),
        .frames = int64_t(data.front().size()),
        .channels = int32_t(data.size()),
        .rate = rate};
  }
};

template <typename Synth>
struct Rig
{
  std::unique_ptr<Synth> synth = std::make_unique<Synth>();
  std::array<double, block> left{}, right{};
  double* output[2]{left.data(), right.data()};
  std::vector<double> l, r;

  Rig()
  {
    synth->prepare(halp::setup{
        .input_channels = 0, .output_channels = 2, .frames = block, .rate = rate});
    synth->inputs.volume.value = 1.f;
    synth->outputs.audio.samples = output;
    // As the host's worker would, at once
    synth->worker.request = [s = synth.get()](kbng::sampler* target, double r) {
      decltype(s->worker)::work(target, r)(*s);
    };
    synth->inputs.midi.midi_messages.reserve(64);
    l.reserve(rate * 4);
    r.reserve(rate * 4);
  }

  //! A sample loaded as the host loads one while the processor runs
  void load(kbng::DrumChannel& channel, Sample& sample)
  {
    channel.sample.soundfile = sample.view();
    channel.sample.update(*synth);
  }

  void note(unsigned char status, int key, int velocity, int ts = 0)
  {
    synth->inputs.midi.midi_messages.push_back(
        {.bytes = {status, (unsigned char)key, (unsigned char)velocity}, .timestamp = ts});
  }

  //! Renders `frames`, appended to l and r
  void render(int frames)
  {
    while(frames > 0)
    {
      const int count = std::min(frames, block);
      left.fill(0.);
      right.fill(0.);
      (*synth)(halp::tick{count});
      synth->inputs.midi.midi_messages.clear();
      l.insert(l.end(), left.begin(), left.begin() + count);
      r.insert(r.end(), right.begin(), right.begin() + count);
      frames -= count;
    }
  }
};

double peak(const std::vector<double>& x, std::size_t from = 0)
{
  double p = 0.;
  for(std::size_t i = from; i < x.size(); i++)
    p = std::max(p, std::abs(x[i]));
  return p;
}

//! Of a sine, from its rising zero crossings
double frequency(const std::vector<double>& x, std::size_t from, std::size_t to)
{
  double first = -1., last = -1.;
  int periods = -1;
  for(std::size_t i = from + 1; i < std::min(to, x.size()); i++)
  {
    if(x[i - 1] < 0. && x[i] >= 0.)
    {
      last = double(i) - x[i] / (x[i] - x[i - 1]);
      if(periods++ < 0)
        first = last;
    }
  }
  return periods > 0 ? periods * rate / (last - first) : 0.;
}
}

TEST_CASE("Kabang plays the first two channels of a sample of more", "[synthimi][kabang]")
{
  Sample stereo(2, rate / 2);
  for(int channels : {3, 4, 8})
  {
    INFO(channels << " channels");
    Sample many(channels, rate / 2);
    Rig<kbng::Kabang> a, b;
    a.load(a.synth->inputs.s1, stereo);
    b.load(b.synth->inputs.s1, many);
    for(auto* rig : {&a, &b})
    {
      rig->synth->inputs.s1.pitch.value = 1.5f;
      rig->synth->inputs.s1.amp_env_enable.value = false;
      rig->note(0x90, 38, 100);
      rig->render(rate / 4);
    }
    CHECK(peak(b.l) > 0.05);
    CHECK(peak(b.r) > 0.05);
    CHECK(b.l == a.l);
    CHECK(b.r == a.r);
  }
}

TEST_CASE("Kabang allocates nothing to play its samples", "[synthimi][kabang]")
{
  Sample mono(1, rate / 4), stereo(2, rate / 4);
  Rig<kbng::Kabang> rig;
  auto& in = rig.synth->inputs;
  rig.load(in.s1, mono);
  rig.load(in.s2, stereo);
  in.s2.midi_key.value = 39;
  in.s1.pitch.value = 1.5f;
  in.s2.pitch.value = 0.75f;
  in.s2.pitch_env_enable.value = true;

  g_allocs = 0;
  g_watch = true;
  // More hits than voices, so that voices are stolen too
  for(int i = 0; i < 12; i++)
  {
    rig.note(0x90, 38, 100, 3);
    rig.note(0x90, 39, 90, 17);
    rig.render(block * 4);
    rig.note(0x80, 38, 0);
    rig.render(block * 4);
  }
  g_watch = false;
  CHECK(g_allocs == 0);

  // A sample of another channel count, then more hits
  rig.load(in.s1, stereo);
  rig.load(in.s2, mono);
  rig.l.clear();
  rig.r.clear();
  g_watch = true;
  for(int i = 0; i < 4; i++)
  {
    rig.note(0x90, 38, 100);
    rig.note(0x90, 39, 100);
    rig.render(block * 8);
  }
  g_watch = false;
  CHECK(g_allocs == 0);
  CHECK(peak(rig.l) > 0.05);
}

// A sample loaded while the processor runs: its stretchers are made by the
// worker, never in the audio callback, and its notes are pitched once they
// are there.
TEST_CASE("Kabang has the stretchers of a sample loaded later made by its worker",
          "[synthimi][kabang]")
{
  Sample mono(1, rate / 4);
  Rig<kbng::Kabang> rig;
  std::vector<std::pair<kbng::sampler*, double>> requests;
  rig.synth->worker.request
      = [&](kbng::sampler* target, double r) { requests.emplace_back(target, r); };
  auto& channel = rig.synth->inputs.s1;
  channel.pitch.value = 1.5f;
  CHECK(!channel.sample.has_stretchers());

  rig.load(channel, mono);
  rig.load(channel, mono);
  REQUIRE(requests.size() == 1);
  CHECK(requests[0].first == &channel.sample);
  CHECK(requests[0].second == rate);

  // Not there yet: unpitched
  rig.note(0x90, 38, 100);
  rig.render(block * 4);
  REQUIRE(channel.sample.voices.size() == 1);
  CHECK(!channel.sample.voices.front()->stretched);
  CHECK(peak(rig.l) > 0.05);

  using worker = decltype(rig.synth->worker);
  worker::work(requests[0].first, requests[0].second)(*rig.synth);
  CHECK(channel.sample.has_stretchers());
  rig.note(0x90, 38, 100);
  rig.render(block);
  CHECK(channel.sample.voices.back()->stretched);
  CHECK(!channel.sample.voices.front()->stretched);
}

TEST_CASE("Minibang plays the notes in tune with the sample's root", "[synthimi][minibang]")
{
  Sample mono(1, rate / 4);
  Rig<kbng::Minibang> rig;
  auto& channel = rig.synth->inputs.s1;
  rig.load(channel, mono);
  channel.midi_key.value = 60;
  for(auto [key, ratio] : {std::pair{60, 1.}, {72, 2.}, {48, 0.5}, {67, std::exp2(7. / 12.)},
                           {59, std::exp2(-1. / 12.)}})
  {
    INFO("key " << key);
    rig.note(0x90, key, 100);
    rig.render(block);
    REQUIRE(!channel.sample.voices.empty());
    CHECK(std::abs(channel.sample.voices.back()->pitch - ratio) < 1e-6);
    rig.note(0x80, key, 0);
    rig.render(rate / 2);
  }
}

TEST_CASE("Minibang sounds an octave of its sample twelve keys away", "[synthimi][minibang]")
{
  Sample mono(1, rate, 220.);
  for(auto [key, expected] :
      {std::pair{38, 220.}, {50, 440.}, {26, 110.}, {45, 220. * std::exp2(7. / 12.)}})
  {
    Rig<kbng::Minibang> rig;
    auto& channel = rig.synth->inputs.s1;
    rig.load(channel, mono);
    channel.midi_key.value = 38;
    rig.note(0x90, key, 127);
    rig.render(rate * 3 / 4);
    const double hz = frequency(rig.l, rate / 4, rate * 3 / 4);
    INFO("key " << key << ": " << hz << " Hz, expected " << expected);
    // The stretcher alone is up to 1.3% off on such low sines, a semitone is 6%
    CHECK(std::abs(hz / expected - 1.) < 0.015);
  }
}

namespace
{
double rms(const std::vector<double>& x, std::size_t from, std::size_t to)
{
  double sum = 0.;
  for(std::size_t i = from; i < to; i++)
    sum += x[i] * x[i];
  return std::sqrt(sum / double(to - from));
}

//! The level of a held note at `velocity`
template <typename Synth>
double level(int velocity, bool envelope, float vel_to_amp, float pitch)
{
  Sample mono(1, rate);
  Rig<Synth> rig;
  auto& channel = rig.synth->inputs.s1;
  rig.load(channel, mono);
  channel.amp_env_enable.value = envelope;
  channel.amp_envelop.value = vel_to_amp;
  channel.pitch.value = pitch;
  rig.note(0x90, 38, velocity);
  rig.render(rate / 2);
  return rms(rig.l, rate / 4, rate / 2);
}

template <typename Synth>
void check_velocity()
{
  const double full = 0.2 / std::sqrt(2.);
  for(bool envelope : {false, true})
  {
    INFO("amplitude envelope: " << envelope);
    const double loudest = level<Synth>(127, envelope, 0.f, 1.f);
    CHECK(std::abs(loudest / full - 1.) < 0.01);
    for(int velocity : {1, 32, 64, 100})
    {
      const double ratio = level<Synth>(velocity, envelope, 0.f, 1.f) / loudest;
      INFO("velocity " << velocity << ": " << ratio);
      CHECK(std::abs(ratio - velocity / 127.) < 1e-4);
    }
  }

  // Through the stretcher
  const double pitched = level<Synth>(127, false, 0.f, 1.5f);
  CHECK(pitched > 0.5 * full);
  CHECK(std::abs(level<Synth>(64, false, 0.f, 1.5f) / pitched - 64. / 127.) < 1e-4);

  // Vel->Amp still scales the envelope: by 1 + its amount at full velocity
  for(float amount : {-0.5f, 1.f})
  {
    INFO("Vel->Amp " << amount);
    CHECK(std::abs(level<Synth>(127, true, amount, 1.f) / full - (1. + amount)) < 0.02);
    CHECK(level<Synth>(64, true, amount, 1.f) < level<Synth>(127, true, amount, 1.f));
  }
}
}

TEST_CASE("Kabang plays a hit at the level of its velocity", "[synthimi][kabang]")
{
  check_velocity<kbng::Kabang>();
}

TEST_CASE("Minibang plays a hit at the level of its velocity", "[synthimi][minibang]")
{
  check_velocity<kbng::Minibang>();
}

TEST_CASE("Kabang keeps the level of each voice", "[synthimi][kabang]")
{
  Sample mono(1, rate);
  Rig<kbng::Kabang> rig;
  auto& channel = rig.synth->inputs.s1;
  rig.load(channel, mono);
  // The same sine from three hits of one tick: the levels add up
  for(int velocity : {127, 64, 32})
    rig.note(0x90, 38, velocity);
  rig.render(rate / 2);
  REQUIRE(channel.sample.voices.size() == 3);
  const double expected = 0.2 / std::sqrt(2.) * (127. + 64. + 32.) / 127.;
  CHECK(std::abs(rms(rig.l, rate / 4, rate / 2) / expected - 1.) < 0.01);
}

namespace
{
template <typename Synth>
void check_filter_release(int key)
{
  Sample mono(1, rate);
  Rig<Synth> rig;
  auto& channel = rig.synth->inputs.s1;
  rig.load(channel, mono);
  channel.midi_key.value = key;
  channel.filt_env_enable.value = true;
  channel.filt_sustain.value = 1.f;
  channel.filt_release.value = 0.01f;
  channel.amp_env_enable.value = true;
  channel.amp_release.value = 1.f;
  rig.note(0x90, key, 100);
  rig.render(rate / 10);
  REQUIRE(channel.sample.voices.size() == 1);
  auto* voice = channel.sample.voices.front();
  CHECK(!voice->filt_adsr.released());
  rig.note(0x80, key, 0);
  rig.render(rate / 10);
  REQUIRE(channel.sample.voices.size() == 1);
  CHECK(voice->filt_adsr.released());
  CHECK(voice->filt_adsr.value() < 1e-3);
}
}

TEST_CASE("Kabang releases the filter envelope with the note", "[synthimi][kabang]")
{
  check_filter_release<kbng::Kabang>(38);
}

TEST_CASE("Minibang releases the filter envelope with the note", "[synthimi][minibang]")
{
  check_filter_release<kbng::Minibang>(38);
}

TEST_CASE("Kabang releases the filter envelope at the end of the sample", "[synthimi][kabang]")
{
  Sample mono(1, rate / 10);
  Rig<kbng::Kabang> rig;
  auto& channel = rig.synth->inputs.s1;
  rig.load(channel, mono);
  channel.filt_env_enable.value = true;
  channel.filt_sustain.value = 1.f;
  channel.amp_env_enable.value = true;
  channel.amp_release.value = 1.f;
  rig.note(0x90, 38, 100);
  rig.render(rate / 5);
  REQUIRE(channel.sample.voices.size() == 1);
  CHECK(channel.sample.voices.front()->filt_adsr.released());
}

// The stretcher gives its output with a delay: the voice plays until what was
// read of the sample has come out, the end of the sample included.
TEST_CASE("Kabang plays a pitched sample to its end", "[synthimi][kabang]")
{
  constexpr int frames = rate / 4;
  Sample mono(1, frames);
  Rig<kbng::Kabang> rig;
  auto& channel = rig.synth->inputs.s1;
  rig.load(channel, mono);
  channel.amp_env_enable.value = false;
  channel.pitch.value = 2.f;
  rig.note(0x90, 38, 100);
  rig.render(frames * 2);

  std::size_t first = 0, last = 0;
  for(std::size_t i = 0; i < rig.l.size(); i++)
    if(std::abs(rig.l[i]) > 1e-3)
    {
      if(first == 0)
        first = i;
      last = i;
    }
  INFO("sound from " << first << " to " << last);
  // As long as the sample, give or take the stretcher's window
  CHECK(last - first > frames - 600);
}

// Timing, so not run by ctest: run it alone, on an idle machine. The first
// output frame of a pitched note needs a window of input, about a thousand
// frames: handed to the stretcher one at a time, a note's first block cost
// 2.6 times a steady one (Debug build), in chunks 1.2 times.
TEST_CASE("Kabang starts a pitched note without a spike", "[.perf][synthimi][kabang]")
{
  using clock = std::chrono::steady_clock;
  Sample mono(1, rate);
  std::vector<double> first, steady;
  for(int run = 0; run < 50; run++)
  {
    Rig<kbng::Kabang> rig;
    rig.load(rig.synth->inputs.s1, mono);
    rig.synth->inputs.s1.pitch.value = 1.5f;
    rig.synth->inputs.s1.amp_env_enable.value = false;
    rig.note(0x90, 38, 100);
    for(int b = 0; b < 40; b++)
    {
      const auto t0 = clock::now();
      rig.render(block);
      const double us
          = std::chrono::duration<double, std::micro>(clock::now() - t0).count();
      (b == 0 ? first : steady).push_back(us);
    }
  }
  std::sort(first.begin(), first.end());
  std::sort(steady.begin(), steady.end());
  const double ratio = first[first.size() / 2] / steady[steady.size() / 2];
  INFO("first block " << first[first.size() / 2] << " us, steady "
                      << steady[steady.size() / 2] << " us");
  CHECK(ratio < 1.8);
}

namespace
{
//! The largest step between two successive samples in [from, to)
double largest_step(const std::vector<double>& x, std::size_t from, std::size_t to)
{
  double step = 0.;
  for(std::size_t i = std::max<std::size_t>(from, 1); i < to && i < x.size(); i++)
    step = std::max(step, std::abs(x[i] - x[i - 1]));
  return step;
}
}

// A ninth hit while eight voices sound takes the oldest: it fades out
// instead of being cut. A sine starting at 0 makes no step of its own.
TEST_CASE("Kabang fades out the voice a hit steals", "[synthimi][kabang]")
{
  Sample mono(1, rate);
  Rig<kbng::Kabang> rig;
  auto& channel = rig.synth->inputs.s1;
  rig.load(channel, mono);
  channel.amp_env_enable.value = false;
  for(int i = 0; i < 8; i++)
  {
    rig.note(0x90, 38, 127);
    rig.render(277);
  }
  REQUIRE(channel.sample.voices.size() == 8);
  const auto steal = rig.l.size();
  const double steady = largest_step(rig.l, steal - 2000, steal);
  rig.note(0x90, 38, 127);
  rig.render(2000);
  const double at_steal = largest_step(rig.l, steal - 1, steal + 2000);
  INFO("largest step: " << steady << " before, " << at_steal << " at the steal");
  CHECK(at_steal < 1.5 * steady);
  // The oldest is gone once faded, the eight newest play
  CHECK(channel.sample.voices.size() == 8);

  // Hits faster than the fade: still eight at most, once the fades are over
  for(int i = 0; i < 4; i++)
  {
    rig.note(0x90, 38, 127);
    rig.render(16);
  }
  rig.render(block * 4);
  CHECK(channel.sample.voices.size() == 8);
}

TEST_CASE("Minibang releases only the matching key and channel at the note offset",
          "[synthimi][minibang]")
{
  Sample mono(1, rate);
  Rig<kbng::Minibang> rig;
  auto& channel = rig.synth->inputs.s1;
  rig.load(channel, mono);
  channel.amp_env_enable.value = true;
  channel.amp_release.value = 0.001f;
  rig.note(0x90, 38, 100);
  rig.note(0x91, 38, 100);
  rig.note(0x90, 50, 100);
  rig.render(1024);
  rig.note(0x90, 38, 0, block - 1);
  rig.render(block);
  auto& voices = channel.sample.voices;
  REQUIRE(voices.size() == 3);
  CHECK(voices[0]->amp_adsr.released());
  CHECK_FALSE(voices[1]->amp_adsr.released());
  CHECK_FALSE(voices[2]->amp_adsr.released());
  rig.render(2 * block);
  CHECK(voices.size() == 2);
}

TEST_CASE("Minibang layers hits or replaces just the repeated key", "[synthimi][minibang]")
{
  using Mode = kbng::Minibang::PlayMode;
  Sample mono(1, rate);
  Rig<kbng::Minibang> rig;
  auto& in = rig.synth->inputs;
  rig.load(in.s1, mono);
  CHECK(in.play_mode.value == Mode::Poly);
  in.s1.amp_env_enable.value = false;
  auto& voices = in.s1.sample.voices;
  rig.note(0x91, 38, 100);
  rig.note(0x90, 50, 100);
  rig.note(0x90, 38, 100);
  rig.note(0x90, 38, 100, 17);
  rig.render(block);
  REQUIRE(voices.size() == 4);
  in.play_mode.value = Mode::Retrigger;
  rig.note(0x90, 38, 80, 31);
  rig.render(block);
  REQUIRE(voices.size() == 5);
  CHECK(voices[2]->fading);
  CHECK(voices[3]->fading);
  CHECK(voices.back()->position == block - 31);
  rig.render(3 * block);
  REQUIRE(voices.size() == 3);
  CHECK(voices[0]->key.channel == 1);
  CHECK(voices[1]->key.note == 50);

  // Even when the pool fills mid-fade, keep the unrelated voices.
  g_allocs = 0;
  g_watch = true;
  for(int i = 0; i < 16; ++i)
  {
    rig.note(0x90, 38, 100);
    rig.render(8);
  }
  g_watch = false;
  CHECK(g_allocs == 0);
  rig.render(3 * block);
  REQUIRE(voices.size() == 3);
  CHECK(voices[0]->key.channel == 1);
  CHECK(voices[1]->key.note == 50);
}

TEST_CASE("Minibang mono restarts at the event and fades the previous one-shot",
          "[synthimi][minibang]")
{
  Sample mono(1, rate);
  Rig<kbng::Minibang> rig, reference;
  for(auto* r : {&rig, &reference})
  {
    auto& in = r->synth->inputs;
    r->load(in.s1, mono);
    in.play_mode.value = kbng::Minibang::PlayMode::Mono;
    in.s1.amp_env_enable.value = false;
    r->note(0x90, 38, 100);
    r->render(1024);
  }
  rig.note(0x90, 38, 100, 47);
  rig.render(block);
  reference.render(block);
  CHECK(std::equal(rig.l.begin(), rig.l.begin() + 1024 + 47, reference.l.begin()));
  auto& voices = rig.synth->inputs.s1.sample.voices;
  REQUIRE(voices.size() == 2);
  CHECK(voices.front()->fading);
  CHECK(voices.back()->position == block - 47);
  rig.render(256);
  REQUIRE(voices.size() == 1);
  CHECK(largest_step(rig.l, 1024, rig.l.size()) < 2.1 * largest_step(rig.l, 0, 1024));
  rig.note(0x91, 50, 100);
  rig.note(0x80, 38, 0, 10);
  rig.render(256);
  REQUIRE(voices.size() == 1);
  CHECK(voices.back()->position == 256);
  CHECK(voices.back()->pitch == 2.);
  CHECK_FALSE(voices.back()->amp_adsr.released());
}

TEST_CASE("Minibang legato keeps playing through the root and returns to held notes",
          "[synthimi][minibang]")
{
  Sample mono(1, rate);
  Rig<kbng::Minibang> rig;
  auto& in = rig.synth->inputs;
  rig.load(in.s1, mono);
  in.play_mode.value = kbng::Minibang::PlayMode::Legato;
  in.s1.amp_env_enable.value = true;
  auto& voices = in.s1.sample.voices;
  rig.note(0x90, 38, 100);
  rig.render(4096);
  REQUIRE(voices.size() == 1);
  auto* line = voices.back();
  rig.note(0x91, 50, 90, 23);
  rig.render(4096);
  REQUIRE(voices.size() == 1);
  CHECK(voices.back() == line);
  CHECK(line->position == 8192);
  CHECK(line->rubberBand->getPitchScale() == 2.);
  CHECK(peak(rig.l, 6000) > 0.05);
  rig.note(0x90, 26, 90);
  rig.note(0x91, 50, 0, 13); // no longer the top key
  rig.render(block);
  CHECK(line->pitch == 0.5);
  rig.note(0x80, 26, 0);
  rig.render(block);
  CHECK(line->rubberBand->getPitchScale() == 1.);
  CHECK_FALSE(line->amp_adsr.released());
  rig.note(0x80, 38, 0);
  rig.render(block);
  CHECK(line->amp_adsr.released());
  rig.note(0x90, 50, 100);
  rig.render(256);
  REQUIRE(voices.size() == 1);
  CHECK(voices.back()->position == 256);

  // A new sample cannot inherit the last sample's keys.
  rig.load(in.s1, mono);
  rig.note(0x90, 38, 100);
  rig.render(block);
  rig.note(0x80, 38, 0);
  rig.render(block);
  REQUIRE(voices.size() == 1);
  CHECK(voices.back()->amp_adsr.released());
}

TEST_CASE("Simultaneous Minibang retriggers have only one attack", "[synthimi][minibang]")
{
  using Mode = kbng::Minibang::PlayMode;
  Sample mono(1, rate);
  for(auto mode : {Mode::Retrigger, Mode::Mono})
  {
    Rig<kbng::Minibang> rig, reference;
    for(auto* r : {&rig, &reference})
    {
      auto& in = r->synth->inputs;
      r->load(in.s1, mono);
      in.play_mode.value = mode;
      in.s1.amp_env_enable.value = false;
      r->note(0x90, 38, 100, 19);
    }
    rig.note(0x90, 38, 100, 19);
    rig.render(block);
    reference.render(block);
    CHECK(rig.l == reference.l);
    CHECK(rig.synth->inputs.s1.sample.voices.size() == 1);
  }
}

TEST_CASE("A recycled Minibang mono voice restarts with a clean attack", "[synthimi][minibang]")
{
  Sample mono(1, rate);
  Rig<kbng::Minibang> rig;
  auto& in = rig.synth->inputs;
  rig.load(in.s1, mono);
  in.play_mode.value = kbng::Minibang::PlayMode::Mono;
  in.s1.amp_env_enable.value = false;
  for(int hit = 0; hit < 3; ++hit)
  {
    rig.note(0x90, 38, 100);
    rig.render(277);
  }
  // The third hit reuses the first hit's slot. Once the second hit's 3 ms
  // fade is over, the third hit alone must sound like the first one.
  REQUIRE(in.s1.sample.voices.size() == 1);
  double error = 0.;
  for(int i = 145; i < 277; ++i)
    error = std::max(error, std::abs(rig.l[2 * 277 + i] - rig.l[i]));
  // DSPFilters adds an alternating 1e-8 to prevent denormals.
  CHECK(error < 1e-7);
}
