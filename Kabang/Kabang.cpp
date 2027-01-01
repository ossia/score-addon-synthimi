#include "Kabang.hpp"

#include "Minibang.hpp"

namespace kbng
{

voice* DrumChannel::trigger(int ts, int vel_byte)
{
  double rate = this->sample.soundfile.rate;
  int channels = this->sample.soundfile.channels;

  if(channels <= 0)
    return nullptr;
  if(rate <= 0)
    return nullptr;

  voice& v = this->sample.trigger();
  double vel = vel_byte / 127.;
  v.level = vel;
  v.ampl_track = vel * this->amp_envelop;
  v.filt_track = vel * this->filt_envelop;
  v.pitch_track = vel * this->pitch_envelop;

  v.amp_envelope = this->amp_env_enable;
  v.flt_envelope = this->filt_env_enable;
  v.pitch_envelope = this->pitch_env_enable;

  v.pitch = this->pitch;
  // Set by the processor, which holds the amounts
  v.pitch_amount = 0.;
  v.position = -ts;
  v.lpCutoff = this->lp_cutoff.value;
  v.lpRes = this->lp_res.value;
  v.hpCutoff = this->hp_cutoff.value;
  v.hpRes = this->hp_res.value;

  //qDebug() << "Pitch amplitude: " << pitch_envelop.value * v.velocity;
  //qDebug() << "Filt amplitude: " << filt_envelop.value * v.velocity;

  v.pitch_adsr.reset();
  v.pitch_adsr.set_sample_rate(rate);
  v.pitch_adsr.attack(this->pitch_attack);
  v.pitch_adsr.decay(this->pitch_decay);
  v.pitch_adsr.sustain(this->pitch_sustain);
  v.pitch_adsr.release(this->pitch_release);

  v.filt_adsr.reset();
  v.filt_adsr.set_sample_rate(rate);
  v.filt_adsr.attack(this->filt_attack);
  v.filt_adsr.decay(this->filt_decay);
  v.filt_adsr.sustain(this->filt_sustain);
  v.filt_adsr.release(this->filt_release);

  v.amp_adsr.reset();
  v.amp_adsr.set_sample_rate(rate);
  v.amp_adsr.attack(this->amp_attack);
  v.amp_adsr.decay(this->amp_decay);
  v.amp_adsr.sustain(this->amp_sustain);
  v.amp_adsr.release(this->amp_release);

  return &v;
}

voice* DrumChannel::trigger(int ts, float pitch_ratio, int vel_byte)
{
  auto v = trigger(ts, vel_byte);
  if(!v)
    return nullptr;
  v->pitch *= pitch_ratio;
  return v;
}

void DrumChannel::run(int frames, int channels, double** out, double volume)
{
  this->sample.volume = this->vol * volume;
  sample.sample(frames, channels, out);
}

void Kabang::operator()(halp::tick t)
{
  for(auto& msg : inputs.midi)
  {
    if(msg.bytes.size() < 3)
      continue;

    auto m = libremidi::message{{msg.bytes[0], msg.bytes[1], msg.bytes[2]}};
    if(m.get_message_type() == libremidi::message_type::NOTE_ON && msg.bytes[2] != 0)
    {
      for_each_channel_amount([&msg](DrumChannel& channel, float pitch_amount) {
        if(msg.bytes[1] == channel.midi_key)
          if(auto* v = channel.trigger(msg.timestamp, msg.bytes[2]))
            v->pitch_amount = pitch_amount;
      });
    }
    else if(m.get_message_type() == libremidi::message_type::NOTE_OFF
            || (m.get_message_type() == libremidi::message_type::NOTE_ON
                && msg.bytes[2] == 0))
    {
      for_each_channel([&msg](DrumChannel& channel) {
        if(msg.bytes[1] == channel.midi_key)
        {
          for(auto& voice : channel.sample.voices)
            voice->release();
        }
      });
    }
  }

  // Drums played from the UI
  if(pending_plays != 0)
  {
    int i = 0;
    for_each_channel_amount([&](DrumChannel& channel, float pitch_amount) {
      if(pending_plays & (1u << i++))
        if(auto* v = channel.trigger(0, 100))
          v->pitch_amount = pitch_amount;
    });
    pending_plays = 0;
  }

  for_each_channel([&](DrumChannel& channel) {
    channel.run(t.frames, 2, outputs.audio.samples, inputs.volume);
  });
}

float Minibang::pitch_ratio(midi_key key) const
{
  return std::exp2(float(key.note - inputs.s1.midi_key.value) / 12.f);
}

void Minibang::retune(voice& v, midi_key key)
{
  v.key = key;
  v.pitch = inputs.s1.pitch.value * pitch_ratio(key);
  v.continuous_pitch = true;
}

void Minibang::note_on(midi_key key, int velocity)
{
  auto& channel = inputs.s1;
  if(!channel.sample || channel.sample.soundfile.rate <= 0)
    return;
  auto& voices = channel.sample.voices;
  const auto mode = inputs.play_mode.value;
  const bool mono = mode == PlayMode::Mono || mode == PlayMode::Legato;
  if(mono)
  {
    // A one-shot may have finished, or the sample been replaced, since the
    // last MIDI event. Never bring a key from that line back into this one.
    if(voices.empty() || voices.back()->played_out || voices.back()->fading)
      held.clear();
    const bool connected = !held.empty() && held.back() != key;
    held.erase(std::remove(held.begin(), held.end(), key), held.end());
    held.push_back(key);
    if(mode == PlayMode::Legato && connected)
    {
      retune(*voices.back(), key);
      return;
    }
    channel.sample.choke();
  }
  else if(mode == PlayMode::Retrigger)
    channel.sample.choke(key);

  if(auto* v = channel.trigger(0, pitch_ratio(key), velocity))
  {
    v->key = key;
    v->pitch_amount = inputs.pitch_amount_1.value;
    if(mono)
    {
      // A line that can change pitch must keep reading through RubberBand,
      // including at the root: its input cursor runs ahead of its output.
      v->continuous_pitch = mode == PlayMode::Legato || held.size() > 1;
    }
  }
}

void Minibang::note_off(midi_key key)
{
  held.erase(std::remove(held.begin(), held.end(), key), held.end());
  for(auto* v : inputs.s1.sample.voices)
  {
    if(v->key != key || v->fading || v->played_out)
      continue;
    if(held.empty())
      v->release();
    else
    {
      // Return to the newest key still down without striking it again.
      retune(*v, held.back());
    }
  }
}

void Minibang::operator()(halp::tick t)
{
  if(inputs.play_mode.value == PlayMode::Poly
     || inputs.play_mode.value == PlayMode::Retrigger)
    held.clear();

  // Render up to each event before changing a sounding voice. A delay on
  // the new hit alone would start the old one's fade or release too early.
  int pos = 0;
  auto render_to = [&](int end) {
    if(end <= pos)
      return;
    if(!inputs.s1.sample.voices.empty())
    {
      double* out[]{outputs.audio.samples[0] + pos, outputs.audio.samples[1] + pos};
      inputs.s1.run(end - pos, 2, out, inputs.volume);
    }
    pos = end;
  };
  for(const auto& msg : inputs.midi)
  {
    const auto& b = msg.bytes;
    if(b.size() < 3 || b[1] >= 128 || b[2] >= 128)
      continue;
    const int type = b[0] & 0xf0;
    if(type != 0x90 && type != 0x80)
      continue;
    render_to(int(std::clamp<int64_t>(msg.timestamp, pos, t.frames)));
    const midi_key key{b[1], uint8_t(b[0] & 0x0f)};
    if(type == 0x90 && b[2] != 0)
      note_on(key, b[2]);
    else
      note_off(key);
  }
  render_to(t.frames);
}
}
