#include "Sampler.hpp"

#include "PitchEnvelope.hpp"

namespace kbng
{

sampler::sampler(halp::soundfile_view<float>& sf)
    : sf{sf}
{
  for(int i = 0; i < pool_size; i++)
    available_voices.push_back(&voice_pool[i]);
}

sampler::stretchers sampler::make_stretchers(double rate)
{
  using opt_t = RubberBand::RubberBandStretcher::Option;
  using preset_t = RubberBand::RubberBandStretcher::PresetOption;
  uint32_t preset = 0;
  preset |= preset_t::PercussiveOptions;
  preset |= opt_t::OptionProcessRealTime;
  preset |= opt_t::OptionThreadingNever;
  preset |= opt_t::OptionEngineFaster;
  preset |= opt_t::OptionPitchHighConsistency;

  // Two channels whatever the sample: the output is stereo, and a mono
  // sample is fed with a silent second channel. The stretcher's transient
  // detection sums the magnitudes of its channels, so a silent one leaves
  // it, and the first channel's output, as a mono stretcher would have them.
  // The rate is the engine's: score decodes every sample at that rate.
  stretchers made;
  for(auto& s : made)
    s = std::make_unique<RubberBand::RubberBandStretcher>(rate, 2, preset);
  return made;
}

void sampler::prepare(double rate)
{
  if(rate <= 0.)
    return;
  const bool rate_changed = rate != prepared_rate;
  if(rate_changed && has_stretchers())
  {
    // Made for another rate: the notes they play end here
    available_voices.insert(available_voices.end(), voices.begin(), voices.end());
    voices.clear();
    for(auto& v : voice_pool)
      v.rubberBand.reset();
  }
  prepared_rate = rate;
  // A request under way is for the rate it was made at
  if(sf.channels > 0 && !has_stretchers() && (!stretchers_requested || rate_changed))
  {
    auto made = make_stretchers(rate);
    install(made, rate);
  }
}

void sampler::install(stretchers& made, double rate) noexcept
{
  stretchers_requested = false;
  // Made for a rate since replaced by prepare(), or already there: what is
  // given back is left in `made`
  if(rate != prepared_rate || has_stretchers())
    return;
  for(int i = 0; i < pool_size; i++)
    voice_pool[i].rubberBand = std::move(made[i]);
}

void sampler::choke(std::optional<midi_key> key)
{
  for(auto it = voices.begin(); it != voices.end();)
  {
    auto* v = *it;
    if(!key || v->key == *key)
    {
      // Two hits at the same offset: there is no previous audio to fade.
      if(v->position == 0)
      {
        available_voices.push_back(v);
        it = voices.erase(it);
        continue;
      }
      v->fading = true;
    }
    ++it;
  }
}

voice& sampler::trigger()
{
  // Every voice sounding: the oldest fades out over 3 ms, cut it would click
  int sounding = 0;
  for(voice* v : voices)
    sounding += !v->fading;
  if(sounding >= max_voices)
  {
    for(voice* v : voices)
    {
      if(!v->fading)
      {
        v->fading = true;
        v->fade = 1.;
        break;
      }
    }
  }

  voice* ptr{};
  if(BOOST_UNLIKELY(available_voices.empty()))
  {
    // A same-key retrigger may have taken a voice other than the oldest.
    auto it
        = std::find_if(voices.begin(), voices.end(), [](voice* v) { return v->fading; });
    ptr = *it;
    voices.erase(it);
  }
  else
  {
    ptr = available_voices.back();
    available_voices.pop_back();
  }
  ptr->fading = false;
  ptr->fade = 1.;

  // The slot may still hold filter history from a hit faded out mid-sample.
  ptr->lowpassFilter.reset();
  ptr->highpassFilter.reset();
  ptr->continuous_pitch = false;
  ptr->stretched = ptr->rubberBand != nullptr;
  if(ptr->stretched)
    ptr->rubberBand->reset();
  ptr->position = 0;
  ptr->read_position = 0;
  ptr->played_out = false;
  voices.push_back(ptr);
  return *ptr;
}

void sampler::filter(voice& v, double* (&arr)[2])
{
  // Apply filters
  double fenv = v.filt_adsr();

  double filt_env = v.flt_envelope ? fenv * (1. + v.filt_track) : 0.;
  Dsp::Params params;
  params[0] = sf.rate;

  // HPF                                           // sample rate
  params[1] = std::clamp(v.hpCutoff - 1000. * filt_env, 20., 20000.); // cutoff
  params[2] = v.hpRes;                                                // Q
  v.highpassFilter.setParams(params);

  // LPF
  params[1] = std::clamp(v.lpCutoff + 1000. * filt_env, 20., 20000.); // cutoff
  params[2] = v.lpRes;                                                // Q
  v.lowpassFilter.setParams(params);

  v.lowpassFilter.process(1, arr);
  v.highpassFilter.process(1, arr);

  // Apply amplitude
  double aenv = v.amp_adsr();
  const double amp_env = v.amp_envelope ? aenv * (1. + v.ampl_track) : 1.;
  *arr[0] *= amp_env;
  *arr[1] *= amp_env;
}

void sampler::process_frame(voice& v, double& out_l, double& out_r)
{
  // 1. Feed frames to rubberband until we can get one out. The output is
  // stereo: the first two channels of the sample are all it plays.
  const bool mono = sf.channels == 1;
  float samples[2]{};
  float* in_arr[2]{&samples[0], &samples[1]};

  auto penv = v.pitch_adsr();

  auto end_of_sample = [&] {
    v.release();
    v.played_out = true;
  };

  // Process pitch envelope
  const bool pitched
      = v.stretched && (v.continuous_pitch || v.pitch_envelope || v.pitch != 1.);
  if(pitched)
    v.rubberBand->setPitchScale(
        pitch_scale(v.pitch, penv, v.pitch_amount, v.pitch_envelope, v.pitch_track));

  if(v.played_out)
  {
    // Nothing left of the sample: the envelopes' release, on silence
  }
  else if(pitched)
  {
    // The stretcher's output lags its input: past the end of the sample it is
    // told there is no more, and gives what it still holds before the end
    for(;;)
    {
      const int available = v.rubberBand->available();
      if(available > 0)
      {
        v.rubberBand->retrieve(in_arr, 1);
        break;
      }
      if(available < 0)
      {
        end_of_sample();
        break;
      }
      if(v.read_position < sf.frames)
      {
        // As many frames as its next chunk needs, at once: a note's first
        // output frame needs a whole window of input, about a thousand frames
        constexpr int chunk = 256;
        float l[chunk], r[chunk];
        const int64_t required
            = std::max<int64_t>(1, int64_t(v.rubberBand->getSamplesRequired()));
        const int n = int(std::min({required, int64_t(chunk), sf.frames - v.read_position}));
        for(int i = 0; i < n; i++)
        {
          l[i] = sf.data[0][v.read_position + i];
          r[i] = mono ? 0.f : sf.data[1][v.read_position + i];
        }
        v.read_position += n;
        const float* chunk_in[2]{l, r};
        v.rubberBand->process(chunk_in, n, false);
      }
      else
      {
        v.rubberBand->process(in_arr, 0, true);
      }
    }
  }
  else if(v.read_position < sf.frames)
  {
    samples[0] = sf.data[0][v.read_position];
    samples[1] = mono ? 0.f : sf.data[1][v.read_position];
    v.read_position++;
  }
  else
  {
    end_of_sample();
  }

  double ld = samples[0];
  double rd = mono ? samples[0] : samples[1];
  double* in_arr_d[2]{&ld, &rd};

  // 3. Process
  filter(v, in_arr_d);

  double gain = volume * v.level;
  if(v.fading)
  {
    gain *= v.fade;
    v.fade = std::max(0., v.fade - 1. / (0.003 * sf.rate));
  }
  out_l += ld * gain;
  out_r += rd * gain;
}

void sampler::sample_to_2(int frames, double** buffers)
{
  for(auto it = this->voices.begin(); it != this->voices.end();)
  {
    voice& v = **it;
    const int64_t start = v.position;

    // Copy it at the given position for each output
    {
      auto out_l = buffers[0];
      auto out_r = buffers[1];

      for(int j = 0; j < frames; j++)
      {
        if(start + j >= 0)
        {
          process_frame(v, out_l[j], out_r[j]);
        }
      }
    }
    v.position += frames;

    bool finished = (v.amp_envelope ? v.amp_adsr.done() : v.played_out)
                    || (v.fading && v.fade <= 0.);
    if(!finished)
    {
      ++it;
    }
    else
    {
      it = this->voices.erase(it);
      this->available_voices.push_back(&v);
    }
  }
}

}
