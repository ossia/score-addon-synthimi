#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "Kabang.hpp"

#include <halp/controls.enums.hpp>

namespace kbng
{
class Minibang
{
public:
  halp_meta(name, "Minibang")
  halp_meta(category, "Synths")
  halp_meta(c_name, "minibang")
  halp_meta(author, "Jean-Michaël Celerier")
  halp_meta(description, "Basic MIDI drum sampler")
  halp_meta(uuid, "686cb911-42ad-4bc6-a058-1962e746367f")

  enum class PlayMode
  {
    Poly,
    Retrigger,
    Mono,
    Legato
  };

  struct ins
  {
    halp::midi_bus<"Input"> midi;
    halp::knob_f32<"Volume"> volume;

    DrumChannel s1;

    // After the channel: see pitch_env_amount
    pitch_env_amount pitch_amount_1;
    struct : halp::combobox_t<"Play Mode", PlayMode>
    {
      struct range
      {
        std::string_view values[4]{"Poly", "Retrigger", "Mono", "Legato"};
        PlayMode init = PlayMode::Retrigger;
      };
      static constexpr int legacy_default() { return int(PlayMode::Poly); }
      halp_meta(
          description,
          "Poly layers hits. Retrigger replaces the same key. Mono restarts on each "
          "hit. Legato changes pitch without restarting while keys overlap.")
    } play_mode;
  } inputs;

  struct
  {
    halp::fixed_audio_bus<"Output", double, 2> audio;
  } outputs;

  using type = const DrumChannel&;
  void for_each_channel(auto&& f) { f(inputs.s1); }

  void prepare(halp::setup info) { inputs.s1.sample.prepare(info.rate); }

  stretcher_worker<Minibang> worker;

  using tick = halp::tick;
  void operator()(halp::tick t);

  // One entry per distinct MIDI key, newest last, even across channels.
  boost::container::static_vector<midi_key, 16 * 128> held;
  void note_on(midi_key key, int velocity);
  void note_off(midi_key key);
  float pitch_ratio(midi_key key) const;
  void retune(voice& v, midi_key key);

  struct panel
  {
    halp_meta(layout, halp::layouts::vbox)
    static constexpr halp::look cell{.hide_label = true};

    struct
    {
      halp_meta(layout, halp::layouts::hbox)
      halp::item<&DrumChannel::sample, halp::label_as("Sample")> sample;
      halp::item<&DrumChannel::midi_key, halp::label_as("Root")> root;
      halp::item<&ins::play_mode, halp::label_as("Mode")> mode;
      halp::item<&DrumChannel::vol, halp::label_as("Trim")> trim;
      halp::item<&ins::volume, halp::label_as("Master")> master;
    } source;

    struct
    {
      halp_meta(layout, halp::layouts::grid)
      halp_meta(columns, 6)
      halp::item<&DrumChannel::pitch> pitch;
      halp::item<&ins::pitch_amount_1, halp::label_as("Env (st)")> amount;
      halp::item<&DrumChannel::hp_cutoff> hp_cutoff;
      halp::item<&DrumChannel::hp_res> hp_res;
      halp::item<&DrumChannel::lp_cutoff> lp_cutoff;
      halp::item<&DrumChannel::lp_res> lp_res;

      // The first envelope labels the columns for all three.
      halp::item<&DrumChannel::pitch_env_enable, halp::label_as("Pitch")> pitch_e;
      halp::item<&DrumChannel::pitch_attack, halp::label_as("Attack")> pitch_a;
      halp::item<&DrumChannel::pitch_decay, halp::label_as("Decay")> pitch_d;
      halp::item<&DrumChannel::pitch_sustain, halp::label_as("Sustain")> pitch_s;
      halp::item<&DrumChannel::pitch_release, halp::label_as("Release")> pitch_r;
      halp::item<&DrumChannel::pitch_envelop, halp::label_as("Velocity")> pitch_vel;

      halp::item<&DrumChannel::filt_env_enable, halp::label_as("Filter")> filter_e;
      halp::item<&DrumChannel::filt_attack, cell> filter_a;
      halp::item<&DrumChannel::filt_decay, cell> filter_d;
      halp::item<&DrumChannel::filt_sustain, cell> filter_s;
      halp::item<&DrumChannel::filt_release, cell> filter_r;
      halp::item<&DrumChannel::filt_envelop, cell> filter_vel;

      halp::item<&DrumChannel::amp_env_enable, halp::label_as("Amp")> amp_e;
      halp::item<&DrumChannel::amp_attack, cell> amp_a;
      halp::item<&DrumChannel::amp_decay, cell> amp_d;
      halp::item<&DrumChannel::amp_sustain, cell> amp_s;
      halp::item<&DrumChannel::amp_release, cell> amp_r;
      halp::item<&DrumChannel::amp_envelop, cell> amp_vel;
    } controls;
  };

  struct ui
  {
    halp_meta(name, "Main")
    halp_meta(layout, halp::layouts::vbox)
    halp_meta(background, halp::colors::background_darker)
    halp::recursive_group_item<&ins::s1, panel> s1;
  };
};
}
