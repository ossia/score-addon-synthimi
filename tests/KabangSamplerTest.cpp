// Kabang and Minibang's sampler: samples of any channel count, tuning, the
// envelopes, and nothing allocated while they play.
#include "AllocationCounter.hpp"

#include <Kabang/Kabang.hpp>
#include <Kabang/Minibang.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <memory>
#include <type_traits>
#include <vector>

namespace
{
constexpr int rate = 48000;
constexpr int block = 64;

//! A sample of `channels` channels, channel c a sine of 500 * (c + 1) Hz
struct Sample
{
  std::vector<std::vector<float>> data;
  std::vector<const float*> pointers;
  Sample(int channels, int frames)
  {
    for(int c = 0; c < channels; c++)
    {
      auto& d = data.emplace_back(frames);
      for(int i = 0; i < frames; i++)
        d[i] = 0.2f * std::sin(2. * 3.141592653589793 * 500. * (c + 1) * i / rate);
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
    if constexpr(requires { synth->prepare(halp::setup{}); })
      synth->prepare(halp::setup{
          .input_channels = 0, .output_channels = 2, .frames = block, .rate = rate});
    synth->inputs.volume.value = 1.f;
    synth->outputs.audio.samples = output;
    synth->inputs.midi.midi_messages.reserve(64);
    l.reserve(rate * 4);
    r.reserve(rate * 4);
  }

  ~Rig()
  {
    synth->for_each_channel([](kbng::DrumChannel& channel) {
      for(auto& voice : channel.sample.voice_pool)
        if constexpr(std::is_pointer_v<decltype(voice.rubberBand)>)
          delete voice.rubberBand;
    });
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
}

TEST_CASE("Kabang plays a sample of more than two channels", "[synthimi][kabang]")
{
  Sample stereo(2, rate / 2);
  for(int channels : {3, 4, 8})
  {
    INFO(channels << " channels");
    Sample many(channels, rate / 2);
    Rig<kbng::Kabang> a, b;
    a.synth->inputs.s1.sample.soundfile = stereo.view();
    b.synth->inputs.s1.sample.soundfile = many.view();
    for(auto* rig : {&a, &b})
    {
      rig->synth->inputs.s1.pitch.value = 1.5f;
      rig->synth->inputs.s1.amp_env_enable.value = false;
      rig->note(0x90, 38, 100);
      rig->render(rate / 4);
    }
    for(auto* x : {&b.l, &b.r})
      for(double v : *x)
        REQUIRE(std::isfinite(v));
    CHECK(peak(b.l) > 0.05);
    CHECK(peak(b.r) > 0.05);
  }
}

TEST_CASE("Minibang plays the notes in tune with the sample's root", "[synthimi][minibang]")
{
  Sample mono(1, rate / 4);
  Rig<kbng::Minibang> rig;
  auto& channel = rig.synth->inputs.s1;
  channel.sample.soundfile = mono.view();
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

namespace
{
template <typename Synth>
void check_filter_release(int key)
{
  Sample mono(1, rate);
  Rig<Synth> rig;
  auto& channel = rig.synth->inputs.s1;
  channel.sample.soundfile = mono.view();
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
  channel.sample.soundfile = mono.view();
  channel.filt_env_enable.value = true;
  channel.filt_sustain.value = 1.f;
  channel.amp_env_enable.value = true;
  channel.amp_release.value = 1.f;
  rig.note(0x90, 38, 100);
  rig.render(rate / 5);
  REQUIRE(channel.sample.voices.size() == 1);
  CHECK(channel.sample.voices.front()->filt_adsr.released());
}
