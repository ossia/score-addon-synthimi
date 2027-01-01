#include "Synthimi.hpp"

#include <algorithm>
#include <cstdlib>
#include <iterator>

#include <kfr/dsp/oscillators.hpp>
#include <libremidi/message.hpp>

#include <cstdint>
#include <numbers>

#include <ossia/math/safe_math.hpp>

// This is a bit slow to build and I want to go fast tonight... so maybe...

// #include <ossia/network/dataspace/gain.hpp>
// #include <ossia/network/dataspace/time.hpp>
// #include <ossia/network/dataspace/value_with_unit.hpp>

namespace Synthimi
{
constexpr int upsample_factor = 1;
constexpr double two_pi = 2. * std::numbers::pi_v<double>;
/*
struct nan_detector
{
  double v;
  nan_detector() { ; }
  nan_detector(double v) { *this = v; }
  void check(double v)
  {
    SCORE_ASSERT(!ossia::safe_isnan(v));
    SCORE_ASSERT(!ossia::safe_isinf(v));
  }
  operator double()
  {
    check(v);
    return v;
  }
  auto& operator+=(double vv)
  {
    check(v);
    check(vv);
    v += vv;
    return *this;
  }
  friend nan_detector operator+(nan_detector t, double rhs)
  {
    t.check(t.v);
    t.check(rhs);
    t.v = t.v + rhs;
    t.check(t.v);
    return t;
  }
  friend nan_detector operator-(nan_detector t, double rhs)
  {
    t.check(t.v);
    t.check(rhs);
    t.v = t.v - rhs;
    t.check(t.v);
    return t;
  }
  friend nan_detector operator*(nan_detector t, double rhs)
  {
    t.check(t.v);
    t.check(rhs);
    t.v = t.v * rhs;
    t.check(t.v);
    return t;
  }
  friend nan_detector operator*(double rhs, nan_detector t)
  {
    t.check(t.v);
    t.check(rhs);
    t.v = t.v * rhs;
    t.check(t.v);
    return t;
  }
  friend nan_detector operator/(nan_detector t, double rhs)
  {
    SCORE_ASSERT(rhs != 0.);
    t.check(t.v);
    t.check(rhs);
    t.v = t.v / rhs;
    t.check(t.v);
    return t;
  }
  nan_detector& operator=(double vv)
  {
    check(vv);
    v = vv;
    return *this;
  }
};*/

using nan_detector = double;

void Synthimi::prepare(halp::setup info)
{
  double upsample = upsample_factor * info.rate;
  this->settings = info;
  this->mono.init(upsample);
  if constexpr (upsample_factor > 1) {
      this->resample_l = std::make_unique<r8b::CDSPResampler>(upsample,
                                                              info.rate,
                                                              upsample_factor * info.frames,
                                                              3.0,
                                                              206.91,
                                                              r8b::fprMinPhase);
      this->resample_r = std::make_unique<r8b::CDSPResampler>(upsample,
                                                              info.rate,
                                                              upsample_factor * info.frames,
                                                              3.0,
                                                              206.91,
                                                              r8b::fprMinPhase);
  }
}

void Synthimi::update_pitches()
{
  if (this->settings.rate <= 0.)
    return;

  for (auto& v : voices.active)
  {
    v.set_freq(*this);
  }
  mono.set_freq(*this);
}

void Synthimi::operator()(halp::tick t)
{
  // Now we have to start thinking about our synth - for good

  // First we'll need to define a voice structure
  // - oscillators
  // - ADSR state

  // And handle them dynamically - with some limits, e.g. 1000 voices

  // I'd like 4xOSC per voice

  // We have to think about our oscillator parameters:
  // - waveform
  // - octave
  // - pitch
  // - unison ?
  // - sub channel
  // - dephase

  // And how we can combine them:
  // sum ? FM ?

  // - legato / portamento ? idk how to do that aha

  // - noise channel would be cool :)

  double *l{};
  double *r{};
  const int upsample_frames = t.frames * upsample_factor;
  if constexpr (upsample_factor > 1) {
      l = (double *) alloca(sizeof(double) * upsample_frames);
      r = (double *) alloca(sizeof(double) * upsample_frames);
  } else {
      l = outputs.audio.samples[0];
      r = outputs.audio.samples[1];
  }
  std::fill_n(l, upsample_frames, 0.);
  std::fill_n(r, upsample_frames, 0.);

  process_midi();

  process_voices(t.frames, l, r);

  postprocess(t.frames, l, r);
}

void Synthimi::process_midi()
{
    auto &voices = this->voices.active;

    // Switching mode starts over. In Mono the voice list is the stack of held
    // keys and only the mono voice sounds; in Poly every voice in the list
    // sounds. Poly voices left in the list would make the next mono note
    // legato and keep the stack from emptying (a stuck mono voice). The keys
    // held across the switch are dropped: their note-offs find nothing.
    if (const int mode = int(inputs.poly_mode.value); mode != last_poly_mode) {
        if (last_poly_mode != -1) {
            voices.clear();
            mono.stop();
            mono.sustained = false;
            porta_from = -1;
            porta_to = -1;
            porta_cur_samples = 0;
        }
        last_poly_mode = mode;
    }
    for (const auto& m : this->inputs.midi.midi_messages) {
        if (m.bytes.size() < 3)
            continue;

        const int ch = m.bytes[0] & 0x0F;
        switch ((libremidi::message_type)(m.bytes[0] & 0xF0)) {
        case libremidi::message_type::NOTE_ON: {
            auto note = m.bytes[1];
            if (auto ampl = m.bytes[2] / 127.; ampl > 0) {
                // The container is a static_vector: running past its capacity
                // throws bad_alloc from the audio callback, which is a hard
                // crash rather than a dropped note. Voices only leave through
                // amp_adsr.done(), so a held sustain, a missed note-off or a
                // dense passage all pile up without a ceiling. Steal instead:
                // prefer the oldest voice that has already been released, and
                // fall back to the oldest voice outright.
                if (voices.size() >= max_voices) {
                    auto victim = voices.end();
                    for (auto it = voices.begin(); it != voices.end(); ++it) {
                        if (it->amp_adsr.released()) {
                            victim = it;
                            break;
                        }
                    }
                    if (victim == voices.end())
                        victim = voices.begin();
                    voices.erase(victim);
                }
                voices.emplace_back(note, ampl, rng);
                voices.back().channel = ch;
                voices.back().init(settings.rate * upsample_factor);
                voices.back().set_freq(*this);
                // The mono voice and the portamento are Mono's only: nothing in
                // Poly renders or releases the mono voice, so gating it here
                // would make a later switch to Mono play it with no key held.
                if (inputs.poly_mode != decltype(inputs.poly_mode.value)::Mono) {
                    // Poly: the voice list is what sounds
                } else if (voices.size() >= 2) {
                    // From where the pitch is now, which a glide still under way
                    // has not brought to its note yet
                    porta_samples = this->inputs.portamento * upsample_factor
                                    * this->settings.rate;
                    porta_cur_samples = 0;
                    porta_from = mono.main.pitch;
                    porta_to = voices.back().main.pitch;
                } else {
                    porta_samples = 0;
                    porta_cur_samples = 0;
                    porta_from = voices.back().main.pitch;
                    porta_to = voices.back().main.pitch;
                    // Cut by All Sound Off, the envelope is done but not released
                    const bool had_released
                        = mono.amp_adsr.released() || mono.amp_adsr.done();
                    mono = std::move(voices.back());
                    if (!had_released) {
                        mono.amp_adsr.resetSoft();
                        mono.filt_adsr.resetSoft();
                    } else {
                        mono.amp_adsr.reset();
                        mono.filt_adsr.reset();
                    }
                }
            } else {
                // Some synths send a note-on of velocity 0 for a note-off
                note_off(note, ch);
            }
            break;
        }
        case libremidi::message_type::NOTE_OFF:
            note_off(m.bytes[1], ch);
            break;
        case libremidi::message_type::CONTROL_CHANGE:
            controller(m.bytes[1], m.bytes[2], ch);
            break;
        default:
            break;
        }
    }
}

void Synthimi::note_off(int note, int ch)
{
    auto& voices = this->voices.active;
    for (auto it = voices.rbegin(); it != voices.rend();) {
        if (it->main.pitch != note) {
            ++it;
            continue;
        }
        switch (inputs.poly_mode) {
        case decltype(inputs.poly_mode.value)::Mono: {
            if (voices.size() == 1) {
                // The stack is empty: nothing is left to search, and the
                // messages after this one still have to be read.
                voices.clear();
                let_go_mono(ch);
                return;
            }
            const bool sounding = it == voices.rbegin();
            voices.erase(std::next(it).base());

            // Back to the newest key still held, at once
            if (sounding) {
                porta_from = voices.back().main.pitch;
                porta_to = voices.back().main.pitch;
                porta_cur_samples = porta_samples;
            }
            return;
        }
        case decltype(inputs.poly_mode.value)::Poly: {
            // We don't remove it directly, we just signal the ADSR that it gotta
            // start the release, or the pedal holds it
            if (!it->amp_adsr.released()) {
                if (pedal[it->channel])
                    it->sustained = true;
                else
                    it->stop();
            }
            ++it;
            // Deliberately NOT breaking out of the loop: one note-on
            // per note-off is the polite case, but a sequencer that
            // retriggers a held key, or any dropped note-off, leaves
            // the older voice gated forever. Releasing every voice
            // still sounding at this pitch cannot strand one.
            continue;
        }
        }
        return;
    }
}

void Synthimi::let_go_mono(int ch)
{
    if (pedal[ch]) {
        mono.sustained = true;
        mono.channel = ch;
    } else {
        mono.stop();
    }
}

void Synthimi::controller(int cc, int value, int ch)
{
    auto& voices = this->voices.active;
    const bool is_mono = inputs.poly_mode == decltype(inputs.poly_mode.value)::Mono;
    switch (cc) {
    case 64:
        set_pedal(ch, value >= 64);
        break;
    case 120: // all sound off
    case 123: // all notes off
    {
        // 123 is a note-off for every key of the channel, which the pedal
        // holds; 120 silences them at once, pedal included
        if (cc == 120)
            pedal[ch] = false;
        if (is_mono) {
            // The keys of this channel leave the stack
            const bool had_keys = !voices.empty();
            const bool top_gone = had_keys && voices.back().channel == ch;
            erase_channel(ch);
            const bool mono_gone = (had_keys && voices.empty())
                                   || (!had_keys && mono.channel == ch);
            if (cc == 120 && mono_gone) {
                mono.amp_adsr.finish();
                mono.filt_adsr.finish();
                mono.sustained = false;
                porta_from = -1;
                porta_to = -1;
            } else if (had_keys && voices.empty()) {
                let_go_mono(ch);
            } else if (top_gone) {
                porta_from = voices.back().main.pitch;
                porta_to = voices.back().main.pitch;
                porta_cur_samples = porta_samples;
            }
        } else if (cc == 120) {
            erase_channel(ch);
        } else {
            for (auto& v : voices) {
                if (v.channel != ch || v.amp_adsr.released())
                    continue;
                if (pedal[ch])
                    v.sustained = true;
                else
                    v.stop();
            }
        }
        break;
    }
    case 121: // reset all controllers: the pedal is the only one Synthimi follows
        set_pedal(ch, false);
        break;
    default:
        break;
    }
}

void Synthimi::erase_channel(int ch)
{
    auto& voices = this->voices.active;
    voices.erase(
        std::remove_if(
            voices.begin(), voices.end(), [ch](const Voice& v) { return v.channel == ch; }),
        voices.end());
}

void Synthimi::set_pedal(int ch, bool down)
{
    pedal[ch] = down;
    if (down)
        return;
    if (inputs.poly_mode == decltype(inputs.poly_mode.value)::Mono) {
        if (mono.sustained && mono.channel == ch) {
            mono.sustained = false;
            if (this->voices.active.empty())
                mono.stop();
        }
        return;
    }
    for (auto& v : this->voices.active) {
        if (v.channel == ch && v.sustained) {
            v.sustained = false;
            v.stop();
        }
    }
}

void Synthimi::process_voices(int frames, double* l, double* r)
{
  for (auto it = this->voices.active.begin(); it != this->voices.active.end();)
  {
    auto& voice = *it;
    voice.update_envelope(*this);
    if (voice.amp_adsr.done())
    {
      it = this->voices.active.erase(it);
    }
    else
    {
      ++it;
    }
  }

  // For each frame, process all the running voices
  const int upsample_frames = frames * upsample_factor;
  this->mono.update_envelope(*this);
  switch (inputs.poly_mode)
  {
    case decltype(inputs.poly_mode.value)::Mono:
    {
      if (this->mono.amp_adsr.done() || (porta_from == -1 && porta_to == -1))
        return;

      for (int i = 0; i < upsample_frames; i++)
      {
        if (porta_cur_samples < porta_samples)
        {
          porta_cur_samples++;
          // The length is not a whole number of samples: the last step lands on
          // the note, not past it
          const double t = std::min(1., porta_cur_samples / porta_samples);
          mono.set_pitch(*this, porta_from + (porta_to - porta_from) * t);
        }
        else
        {
          mono.set_pitch(*this, porta_to);
        }

        auto [lx, rx] = mono.run(*this);
        l[i] += lx;
        r[i] += rx;
      }

      break;
    }
    case decltype(inputs.poly_mode.value)::Poly:
    {
      if (this->voices.active.empty())
        return;

      for (int i = 0; i < upsample_frames; i++)
      {
        for (auto& voice : this->voices.active)
        {
          auto [lx, rx] = voice.run(*this);
          l[i] += lx;
          r[i] += rx;
        }
      }
      break;
    }
  }
}

void Synthimi::postprocess(int frames, double* l, double* r)
{
  const int upsample_frames = frames * upsample_factor;

  // Postprocess
  const double drive = 1. + 10. * this->inputs.drive;
  if (this->inputs.drive > 0)
  {
    for (int i = 0; i < upsample_frames; i++)
    {
      l[i] = std::tanh(drive * l[i]);
      r[i] = std::tanh(drive * r[i]);
    }
  }

  if constexpr (upsample_factor > 1) {
      // Resample
      double *lptr;
      double *rptr;
      this->resample_l->process(l, upsample_frames, lptr);
      this->resample_r->process(r, upsample_frames, rptr);
      std::copy_n(lptr, frames, outputs.audio.samples[0]);
      std::copy_n(rptr, frames, outputs.audio.samples[1]);
  }
}

static double wave(Waveform::enum_type t, const double ph, Random& rng) noexcept
{
  switch (t)
  {
    default:
    case Waveform::Sine:
      return kfr::sine(ph);
    case Waveform::Square:
      return kfr::square(ph);
    case Waveform::Triangle:
      return kfr::triangle(ph);
    case Waveform::Sawtooth:
      return kfr::sawtooth(ph);
    case Waveform::Noise:
      return 2. * rng.uniform() - 1.;
  }
}

HALP_INLINE_FLATTEN void Voice::set_freq(Synthimi& synth)
{
  main.set_freq(synth);
  for (auto& sub : unison)
  {
    sub.set_freq(synth);
  }
}

void Voice::update_envelope(Synthimi& synth)
{
  amp_adsr.attack(synth.inputs.amp_attack);
  amp_adsr.decay(synth.inputs.amp_decay);
  amp_adsr.sustain(synth.inputs.amp_sustain);
  amp_adsr.release(synth.inputs.amp_release);

  filt_adsr.attack(synth.inputs.filt_attack);
  filt_adsr.decay(synth.inputs.filt_decay);
  filt_adsr.sustain(synth.inputs.filt_sustain);
  filt_adsr.release(synth.inputs.filt_release);
}

HALP_INLINE_FLATTEN double Subvoice::run(Voice& v, Synthimi& s)
{
  auto& p = s.inputs;

  nan_detector x{};

  // An oscillator at amp 0 contributes nothing: in Sum mode its term is
  // multiplied by 0, and in the chain modes it lands in the next operator's
  // phase as an exact 0. Evaluating it anyway meant a one-oscillator patch paid
  // for four -- and with unison every skipped oscillator is skipped 17 times
  // over, which is where most of the saving is.
  const double a0 = p.osc0_amp, a1 = p.osc1_amp, a2 = p.osc2_amp, a3 = p.osc3_amp;

  // 1. Run the oscillators
  nan_detector wf[4] = {0.};
  switch (p.matrix)
  {
    default:
    case decltype(p.matrix)::S: // Sum
    {
      if (a0 != 0.)
        x += 0.25 * a0 * wave(p.osc0_waveform, this->phase[0], s.rng);
      if (a1 != 0.)
        x += 0.25 * a1 * wave(p.osc1_waveform, this->phase[1], s.rng);
      if (a2 != 0.)
        x += 0.25 * a2 * wave(p.osc2_waveform, this->phase[2], s.rng);
      if (a3 != 0.)
        x += 0.25 * a3 * wave(p.osc3_waveform, this->phase[3], s.rng);

      break;
    }
    case decltype(p.matrix)::C: // Chain
    {
      if (a0 != 0.) wf[0] = a0 * wave(p.osc0_waveform, this->phase[0], s.rng);
      if (a1 != 0.) wf[1] = a1 * wave(p.osc1_waveform, wf[0] + this->phase[1], s.rng);
      if (a2 != 0.) wf[2] = a2 * wave(p.osc2_waveform, wf[1] + this->phase[2], s.rng);
      if (a3 != 0.) wf[3] = a3 * wave(p.osc3_waveform, wf[2] + this->phase[3], s.rng);

      x = wf[3];

      break;
    }
    case decltype(p.matrix)::CSP: // Chain Sum +
    {
      if (a0 != 0.) wf[0] = a0 * wave(p.osc0_waveform, this->phase[0], s.rng);
      if (a1 != 0.) wf[1] = a1 * wave(p.osc1_waveform, wf[0] + this->phase[1], s.rng);
      if (a2 != 0.) wf[2] = a2 * wave(p.osc2_waveform, this->phase[2], s.rng);
      if (a3 != 0.) wf[3] = a3 * wave(p.osc3_waveform, wf[2] + this->phase[3], s.rng);

      x = 0.5 * (wf[1] + wf[3]);

      break;
    }
    case decltype(p.matrix)::CST: // Chain Sum *
    {
      if (a0 != 0.) wf[0] = a0 * wave(p.osc0_waveform, this->phase[0], s.rng);
      if (a1 != 0.) wf[1] = a1 * wave(p.osc1_waveform, wf[0] * this->phase[1], s.rng);
      if (a2 != 0.) wf[2] = a2 * wave(p.osc2_waveform, this->phase[2], s.rng);
      if (a3 != 0.) wf[3] = a3 * wave(p.osc3_waveform, wf[2] * this->phase[3], s.rng);

      x = 0.5 * (wf[1] + wf[3]);

      break;
    }
    case decltype(p.matrix)::CSC: // Chain Sum Chain
    {
      if (a0 != 0.) wf[0] = a0 * wave(p.osc0_waveform, this->phase[0], s.rng);
      if (a1 != 0.) wf[1] = a1 * wave(p.osc1_waveform, wf[0] + this->phase[1], s.rng);
      if (a2 != 0.) wf[2] = a2 * wave(p.osc2_waveform, this->phase[2], s.rng);
      if (a3 != 0.) wf[3] = a3 * wave(p.osc3_waveform, wf[1] + wf[2] + this->phase[3], s.rng);

      x = wf[3];

      break;
    }
  }

  // 2. Increase the phase
  this->phase[0] += this->phase_incr[0];
  this->phase[1] += this->phase_incr[1];
  this->phase[2] += this->phase_incr[2];
  this->phase[3] += this->phase_incr[3];

  if (this->phase[0] > two_pi)
    this->phase[0] -= two_pi;
  if (this->phase[1] > two_pi)
    this->phase[1] -= two_pi;
  if (this->phase[2] > two_pi)
    this->phase[2] -= two_pi;
  if (this->phase[3] > two_pi)
    this->phase[3] -= two_pi;
  return x;
}

HALP_INLINE_FLATTEN void Subvoice::set_freq(Synthimi& s)
{
  const auto& p = s.inputs;
  const nan_detector rf = two_pi / double(upsample_factor * s.settings.rate);
  this->phase_incr[0] = m2f(p.osc0_pitch + p.osc0_oct * 12. + pitch) * rf;
  this->phase_incr[1] = m2f(p.osc1_pitch + p.osc1_oct * 12. + pitch) * rf;
  this->phase_incr[2] = m2f(p.osc2_pitch + p.osc2_oct * 12. + pitch) * rf;
  this->phase_incr[3] = m2f(p.osc3_pitch + p.osc3_oct * 12. + pitch) * rf;
}

Frame Voice::run(Synthimi& synth)
{
  auto& p = synth.inputs;

  const double x0 = main.run(*this, synth) * main.ampl;
  Frame res = {x0, x0};
  const int count = std::clamp(p.unison.value, 0, int(std::size(unison)));
  for (int i = 0; i < count; i++)
  {
    const double x = unison[i].run(*this, synth);
    res.l += unison[i].ampl * unison[i].pan * x;
    res.r += unison[i].ampl * (1. - unison[i].pan) * x;
  }

  // 3. Apply envelope

  const double env = this->amp_adsr();
  res.l *= env;
  res.r *= env;

  // 4. Apply filter
  // we'll also fetch it from a lib.. DSPFilters it is !
  if (synth.inputs.filt_env)
  {
    double cutoff_mult = this->filt_adsr();
    double* arr[2] = {&res.l, &res.r};

    double cutf = cutoff_mult * p.filt_cutoff;

    // Q reaches the RBJ setup as a divisor; a zero here poisons the biquad
    // state with NaN for the rest of the voice's life, so refuse it whatever
    // the port range says.
    const double q = std::max(0.05, (double)synth.inputs.filt_res);

    // setParams re-runs the whole RBJ design -- trig included -- and arms a
    // 128-sample coefficient interpolation. Calling it once per sample per
    // voice cost more than every oscillator in the synth put together:
    // measured on 16 held notes at a 64-frame block, one saw voice went from
    // 1.7% of a core with the filter bypassed to 5.3% with it engaged.
    // SmoothedFilterDesign exists precisely so the design can be refreshed
    // occasionally and interpolated in between, so only redesign when the
    // envelope has actually moved the cutoff somewhere new. A 0.5% step is
    // about a hundredth of a semitone: inaudible, and it collapses the steady
    // sustain portion of every note to zero redesigns.
    const bool typeChanged = (int)p.filt_type != last_filt_type;
    if (typeChanged || q != last_q || cutf < last_cutf * 0.995
        || cutf > last_cutf * 1.005)
    {
      Dsp::Params params;
      params[0] = upsample_factor * synth.settings.rate; // sample rate
      params[2] = q;                                     // Q
      switch (p.filt_type)
      {
        default:
        case decltype(p.filt_type)::LPF:
          params[1] = std::max(20., cutf);
          this->lowpassFilter.setParams(params);
          break;
        case decltype(p.filt_type)::HPF:
          params[1] = std::min(18000., cutf);
          this->highpassFilter.setParams(params);
          break;
      }
      last_cutf = cutf;
      last_q = q;
      last_filt_type = (int)p.filt_type;
    }

    switch (p.filt_type)
    {
      default:
      case decltype(p.filt_type)::LPF:
        this->lowpassFilter.process(1, arr);
        break;
      case decltype(p.filt_type)::HPF:
        this->highpassFilter.process(1, arr);
        break;
    }
  }

  return res;
}

void Voice::stop()
{
  this->amp_adsr.release();
  this->filt_adsr.release();
}

}
