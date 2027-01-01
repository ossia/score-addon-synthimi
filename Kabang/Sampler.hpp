#pragma once
#include <DspFilters/Filter.h>
#include <DspFilters/RBJ.h>
#include <DspFilters/SmoothedFilter.h>
#include <Gamma/Envelope.h>
#include <boost/container/static_vector.hpp>
#include <halp/audio.hpp>
#include <halp/compat/gamma.hpp>
#include <halp/controls.hpp>
#include <halp/file_port.hpp>
#include <halp/soundfile_port.hpp>
#if __has_include(<RubberBandStretcher.h>)
#include <RubberBandStretcher.h>
#elif __has_include(<rubberband/RubberBandStretcher.h>)
#include <rubberband/RubberBandStretcher.h>
#endif

#include <array>
#include <cinttypes>
#include <functional>
#include <memory>
#include <optional>

namespace kbng
{
struct midi_key
{
  uint8_t note{}, channel{};
  bool operator==(const midi_key&) const = default;
};

struct voice
{
  double level{1.};
  double ampl_track{};
  double filt_track{};
  double pitch_track{};
  double pitch{};
  double pitch_amount{};
  int64_t position{};
  int64_t read_position{};

  double lpCutoff{};
  double lpRes{};
  double hpCutoff{};
  double hpRes{};
  midi_key key{};
  bool amp_envelope{};
  bool flt_envelope{};
  bool pitch_envelope{};

  gam::ADSR<double, double, halp::compat::gamma_domain> amp_adsr;
  gam::ADSR<double, double, halp::compat::gamma_domain> pitch_adsr;
  gam::ADSR<double, double, halp::compat::gamma_domain> filt_adsr;

  static constexpr auto chans = 2;
  Dsp::SmoothedFilterDesign<Dsp::RBJ::Design::LowPass, chans> lowpassFilter{128};
  Dsp::SmoothedFilterDesign<Dsp::RBJ::Design::HighPass, chans> highpassFilter{128};

  //! Made off the audio thread, see sampler::prepare
  std::unique_ptr<RubberBand::RubberBandStretcher> rubberBand;
  //! Whether this note goes through rubberBand: decided at its start, as the
  //! stretcher may arrive while it plays
  bool stretched{};
  //! Keep the stretcher in the signal path through unity on a legato line.
  bool continuous_pitch{};
  //! All of the sample has come out
  bool played_out{};
  //! Taken by a newer hit: fading out, then free
  bool fading{};
  double fade{1.};

  void release()
  {
    amp_adsr.release();
    pitch_adsr.release();
    filt_adsr.release();
  }
};

struct sampler
{
  halp::soundfile_view<float>& sf;

  //! Voices sounding at once; one more is there for a voice fading out
  //! when a hit takes it
  static constexpr const int max_voices = 8;
  static constexpr const int pool_size = max_voices + 1;
  voice voice_pool[pool_size];
  double volume{1.};

  boost::container::static_vector<voice*, pool_size> available_voices;
  boost::container::static_vector<voice*, pool_size> voices;

  explicit sampler(halp::soundfile_view<float>&);

  using stretchers = std::array<std::unique_ptr<RubberBand::RubberBandStretcher>, pool_size>;

  //! A stretcher for each voice, at `rate`. Allocates: never on the audio thread
  static stretchers make_stretchers(double rate);

  /*! The stretchers are made for a channel with a sample only, each costing
   *  about a megabyte. Those loaded with the document get them here; one
   *  loaded later asks the processor's worker, from update(), and plays
   *  unpitched until install() is given them.
   */
  void prepare(double rate);
  void install(stretchers& made, double rate) noexcept;
  [[nodiscard]] bool has_stretchers() const noexcept
  {
    return voice_pool[0].rubberBand != nullptr;
  }
  double prepared_rate{};
  bool stretchers_requested{};

  //! Fade out a key (Retrigger) or the entire channel (Mono).
  void choke(std::optional<midi_key> key = {});
  voice& trigger();

  void filter(voice& v, double* (&arr)[2]);
  void process_frame(voice& v, double& out_l, double& out_r);
  void sample_to_2(int frames, double** buffers);
};

//! Makes the stretchers of a sample loaded while the processor runs
template <typename Processor>
struct stretcher_worker
{
  std::function<void(sampler*, double)> request;

  static std::function<void(Processor&)> work(sampler* target, double rate)
  {
    auto made = std::make_shared<sampler::stretchers>(sampler::make_stretchers(rate));
    return [target, made, rate](Processor&) { target->install(*made, rate); };
  }
};

template <halp::static_string lit, typename T = float>
struct sample_port
    : public halp::soundfile_port<lit, T>
    , public sampler
{
  sample_port() noexcept
      : sampler{this->soundfile}
  {
  }
  ~sample_port() = default;

  void update(const auto& obj)
  {
    available_voices.insert(available_voices.end(), voices.begin(), voices.end());
    voices.clear();

    if(this->channels() > 0 && prepared_rate > 0. && !has_stretchers()
       && !stretchers_requested)
    {
      if constexpr(requires { obj.worker.request; })
      {
        if(obj.worker.request)
        {
          stretchers_requested = true;
          obj.worker.request(static_cast<sampler*>(this), prepared_rate);
        }
      }
    }
  }

  void sample(int frames_to_write, int numchannels, double** buffers)
  {
    if(this->voices.empty())
      return;
    if(this->channels() == 0)
      return;
    if(frames_to_write == 0 || numchannels == 0)
      return;

    if(numchannels == 2)
      sample_to_2(frames_to_write, buffers);
  }
};
}
