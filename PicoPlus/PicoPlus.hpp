#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

#include <PicoPlus/Dsp/Analysis.hpp>
#include <PicoPlus/PicoPlusDsp.hpp>
#include <PicoPlus/SpectrumView.hpp>
#include <avnd/common/enum_reflection.hpp>
#include <avnd/introspection/input.hpp>
#include <halp/audio.hpp>
#include <halp/controls.enums.hpp>
#include <halp/controls.hpp>
#include <halp/custom_widgets.hpp>
#include <halp/layout.hpp>
#include <halp/mappers.hpp>
#include <halp/meta.hpp>
#include <halp/midi.hpp>
#include <halp/soundfile_port.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace picoplus
{
#if AVND_ENUM_REFLECTION_SUPPORTED
static_assert(avnd::enum_names<SourceId>().size() == kSourceCount);
static_assert(avnd::enum_names<ScanLoop>().size() == kScanLoopCount);
static_assert(avnd::enum_names<PhaseMode>().size() == kPhaseModeCount);
static_assert(avnd::enum_names<FilterMode>().size() == kFilterModeCount);
static_assert(avnd::enum_names<StereoMode>().size() == kStereoModeCount);
static_assert(avnd::enum_names<ModTarget>().size() == kModTargetCount);
static_assert(avnd::enum_names<ExprTarget>().size() == kExprTargetCount);
static_assert(avnd::enum_names<PlayMode>().size() == kPlayModeCount);
static_assert(avnd::enum_names<Chord>().size() == kChordCount);
#endif

consteval halp::look small_knob_as(std::string_view name)
{
  auto l = halp::label_as(name);
  l.size = halp::control_size::compact;
  l.widget = halp::control_widget::knob;
  return l;
}
consteval halp::look dropdown_as(std::string_view name)
{
  auto l = halp::label_as(name);
  l.widget = halp::control_widget::combo;
  return l;
}

//! What the menus show; presets store the index, so these can be reworded
inline constexpr std::array<std::string_view, kSourceCount> kSourceLabels{
    "Sine-Saw", "Shapes",  "Square-Saw", "Pulse Width", "Sync",    "Partials", "Harmonics",
    "Organ",    "Glass",   "Comb",       "Fold",        "Digital", "Phase Dist", "FM",
    "Vowels",   "Brass",   "Reeds",      "Strings",     "Voices",  "Keys",     "Plucked",
    "Winds",    "Mallets", "Bumps",      "Drawbars",    "Bell",    "Draw",     "Sample"};
inline constexpr std::array<std::string_view, kScanLoopCount> kScanLoopLabels{
    "Off", "Loop", "Back and forth"};
inline constexpr std::array<std::string_view, kPhaseModeCount> kPhaseLabels{
    "Aligned", "Spread", "Random"};
inline constexpr std::array<std::string_view, kFilterModeCount> kFilterLabels{
    "Off", "Low-pass", "High-pass", "Band-pass", "Notch", "Comb", "Phaser"};
inline constexpr std::array<std::string_view, kStereoModeCount> kStereoLabels{
    "Odd/Even", "Random", "Rising", "Unison"};
inline constexpr std::array<std::string_view, kLfoShapeCount> kLfoShapeLabels{
    "Triangle", "Sine", "Square", "Saw Up", "Saw Down", "Random"};
inline constexpr std::array<std::string_view, kModTargetCount> kModTargetLabels{
    "Off",       "Pitch", "Morph", "Frame A", "Frame B", "Cutoff",
    "Resonance", "Warp",  "Vowel", "Tilt",    "Width",   "Level", "Harmonize"};
inline constexpr std::array<std::string_view, kExprTargetCount> kExprLabels{
    "Off", "Morph", "Cutoff", "Vowel", "Frame A", "Noise", "Shimmer", "Harmonize"};
inline constexpr std::array<std::string_view, kChordCount> kChordLabels{
    "Octaves", "Fifths",  "Major",      "Minor",      "Sus4",      "Maj7",
    "Min7",    "Dom7",    "Pentatonic", "Whole Tone", "Diminished"};
inline constexpr std::array<std::string_view, kPlayModeCount> kPlayModeLabels{
    "Poly", "Mono", "Legato"};

#define PICOPLUS_COMBO(NAME, ENUM, LABELS, INIT)                                          \
  struct : halp::combobox_t<NAME, ENUM>                                                 \
  {                                                                                     \
    struct range                                                                        \
    {                                                                                   \
      decltype(LABELS) values = LABELS;                                                 \
      ENUM init{INIT};                                                                  \
    };                                                                                  \
    ENUM value{INIT};                                                                   \
  }

//! A drawing's bars at a saw's levels: 1/n, 0..1 over -60..0 dB
inline std::vector<float> sawDrawing()
{
  std::vector<float> v(kDrawBars);
  for(int k = 0; k < kDrawBars; k++)
    v[std::size_t(k)] = float(1. - std::log10(double(k + 1)) / 3.);
  return v;
}

class PicoPlus;

//! A sample's journey off the audio thread: a buffer made, then analysed.
//! Its memory is made and freed on the worker, never on the audio thread.
struct SampleJob
{
  enum Kind : std::uint8_t
  {
    Allocate, // make a buffer of `frames` for the file
    Analyse,  // analyse `capture`
    Dispose   // free what it holds
  } kind{Dispose};
  std::uint8_t slot{0}; // Sample A or Sample B
  std::uint32_t gen{0};
  std::int64_t frames{0};
  double rate{48000.};
  int root{-1};
  std::shared_ptr<std::vector<float>> capture;
  std::shared_ptr<const Analysis> analysis;
};

//! A worker's result, applied on the audio thread: it hands the processor
//! what was made, and keeps nothing to free there
struct SampleResult
{
  SampleJob::Kind kind{SampleJob::Dispose};
  std::uint8_t slot{0};
  std::uint32_t gen{0};
  std::shared_ptr<std::vector<float>> capture;
  std::shared_ptr<const Analysis> analysis;

  explicit operator bool() const noexcept { return kind != SampleJob::Dispose; }
  void operator()(PicoPlus& p);
};

class PicoPlus
{
public:
  halp_meta(name, "PicoPlus")
  halp_meta(category, "Synths")
  halp_meta(c_name, "picoplus")
  halp_meta(author, "Jean-Michaël Celerier")
  halp_meta(
      description,
      "Additive synthesizer: two morphing spectra, resynthesis of a sound file, a spectral "
      "filter and formant, inharmonicity, per-partial envelopes, noise and unison")
  halp_meta(uuid, "5d0b6b9e-8f3c-4a71-b2e6-3c9a1f7e4d28")

  // The .scp preset format stores values by port index. Until the first
  // release, ports go where they belong and tools/SynthimiPresets.cpp
  // regenerates the presets; after it, this order is frozen.
  struct ins
  {
    halp::midi_bus<"Input"> midi;

    // ---- the sources ----
    PICOPLUS_COMBO("A Bank", SourceId, kSourceLabels, SourceId::SineSaw) a_bank;
    halp::knob_f32<"A Frame", halp::range{0., 1., 1.}> a_frame;
    PICOPLUS_COMBO("B Bank", SourceId, kSourceLabels, SourceId::Organ) b_bank;
    halp::knob_f32<"B Frame", halp::range{0., 1., 0.5}> b_frame;
    halp::knob_f32<"Morph", halp::range{0., 1., 0.}> morph;
    struct : halp::val_port<"A Draw", std::vector<float>>
    {
      enum widget
      {
        multi_slider
      };
      struct range
      {
        float min = 0.f, max = 1.f, init = 0.f;
      };
      std::vector<float> value = sawDrawing();
    } a_draw;
    struct : halp::val_port<"B Draw", std::vector<float>>
    {
      enum widget
      {
        multi_slider
      };
      struct range
      {
        float min = 0.f, max = 1.f, init = 0.f;
      };
      std::vector<float> value = sawDrawing();
    } b_draw;
    // A new file, or a new root: on the audio thread (sampleChanged). Source
    // A's Sample bank plays Sample A, source B's Sample B.
    struct : halp::soundfile_port<"Sample A">
    {
      void update(auto& p) { p.sampleChanged(0); }
    } sample_a;
    struct : halp::spinbox_i32<"Root A", halp::range{-1, 127, -1}>
    {
      void update(auto& p) { p.rootChanged(0); }
    } root_a;
    struct : halp::soundfile_port<"Sample B">
    {
      void update(auto& p) { p.sampleChanged(1); }
    } sample_b;
    struct : halp::spinbox_i32<"Root B", halp::range{-1, 127, -1}>
    {
      void update(auto& p) { p.rootChanged(1); }
    } root_b;
    halp::knob_f32<"Pitch Keep", halp::range{0., 1., 0.3}> pitch_keep;
    halp::knob_f32<"Formant Keep", halp::range{0., 1., 0.}> formant_keep;
    halp::knob_f32<"Scan", halp::range{0., 4., 0.}> scan;
    PICOPLUS_COMBO("Scan Loop", ScanLoop, kScanLoopLabels, ScanLoop::Off) scan_loop;

    // ---- the harmonics ----
    halp::spinbox_i32<"Partials", halp::range{1, kHarmonics, kHarmonics}> partials;
    halp::knob_f32<"Parity", halp::range{-1., 1., 0.}> parity;
    halp::knob_f32<"Tilt", halp::range{-12., 12., 0.}> tilt;
    halp::knob_f32<"Stiffness", halp::range{0., 1., 0.}> stiffness;
    halp::knob_f32<"Warp", halp::range{-1., 1., 0.}> warp;
    halp::knob_f32<"Harmonize", halp::range{0., 1., 0.}> harmonize;
    PICOPLUS_COMBO("Chord", Chord, kChordLabels, Chord::Major) chord;
    PICOPLUS_COMBO("Phase", PhaseMode, kPhaseLabels, PhaseMode::Aligned) phase;

    // ---- the filter and the formant ----
    PICOPLUS_COMBO("Filter", FilterMode, kFilterLabels, FilterMode::LowPass) filter;
    struct : halp::knob_f32<"Cutoff", halp::range{20., 20000., 8000.}>
    {
      using mapper = halp::log_mapper<std::ratio<85, 100>>;
    } cutoff;
    halp::knob_f32<"Resonance", halp::range{0., 1., 0.2}> resonance;
    halp::knob_f32<"Slope", halp::range{6., 96., 24.}> slope;
    halp::knob_f32<"Key Track", halp::range{0., 1., 0.5}> key_track;
    halp::knob_f32<"Vel Cutoff", halp::range{0., 48., 12.}> vel_cutoff;
    halp::knob_f32<"Vowel", halp::range{0., 1., 0.}> vowel;
    halp::knob_f32<"Formant Shift", halp::range{-12., 12., 0.}> formant_shift;
    halp::knob_f32<"Formant", halp::range{0., 1., 0.}> formant;

    // ---- the envelopes ----
    halp::time_chooser<"Amp Attack", halp::range{0., 10., 0.005}> a_attack;
    halp::time_chooser<"Amp Decay", halp::range{0., 10., 0.3}> a_decay;
    halp::knob_f32<"Amp Sustain", halp::range{0., 1., 0.8}> a_sustain;
    halp::time_chooser<"Amp Release", halp::range{0., 10., 0.4}> a_release;
    halp::knob_f32<"Attack Tilt", halp::range{-1., 1., 0.}> attack_tilt;
    halp::knob_f32<"Decay Tilt", halp::range{-1., 1., 0.}> decay_tilt;
    // Seconds; negative, from the top down
    halp::knob_f32<"Strum", halp::range{-4., 4., 0.}> strum;
    halp::knob_f32<"Transient", halp::range{0., 1., 0.}> transient;
    halp::time_chooser<"Transient Time", halp::range{0.002, 0.3, 0.03}> transient_time;
    halp::time_chooser<"Blur", halp::range{0., 4., 0.}> blur;
    halp::time_chooser<"Spec Attack", halp::range{0., 10., 0.005}> s_attack;
    halp::time_chooser<"Spec Decay", halp::range{0., 10., 0.4}> s_decay;
    halp::knob_f32<"Spec Sustain", halp::range{0., 1., 0.3}> s_sustain;
    halp::time_chooser<"Spec Release", halp::range{0., 10., 0.4}> s_release;
    halp::knob_f32<"Env Cutoff", halp::range{-72., 72., 0.}> env_cutoff;
    halp::knob_f32<"Env Morph", halp::range{-1., 1., 0.}> env_morph;

    // ---- motion ----
    halp::knob_f32<"Noise", halp::range{0., 1., 0.}> noise;
    halp::knob_f32<"Shimmer", halp::range{0., 1., 0.}> shimmer;
    halp::spinbox_i32<"Unison", halp::range{1, kMaxUnison, 1}> unison;
    halp::knob_f32<"Detune", halp::range{0., 100., 15.}> detune;
    PICOPLUS_COMBO("Stereo", StereoMode, kStereoLabels, StereoMode::Rising) stereo;
    halp::knob_f32<"Width", halp::range{0., 1., 0.3}> width;

    // ---- four LFOs per voice, each moving one target; Off by default ----
#define PICOPLUS_LFO_PORTS(N, SHAPE, PERIOD, DEPTH)                                       \
  PICOPLUS_COMBO("LFO " #N " Target", ModTarget, kModTargetLabels, ModTarget::Off)       \
      lfo##N##_target;                                                                  \
  PICOPLUS_COMBO("LFO " #N " Shape", LfoShape, kLfoShapeLabels, LfoShape::SHAPE)         \
      lfo##N##_shape;                                                                   \
  halp::time_chooser<"LFO " #N " Period", halp::range{0.02, 20., PERIOD}> lfo##N##_period; \
  halp::knob_f32<"LFO " #N " Depth", halp::range{0., 1., DEPTH}> lfo##N##_depth;        \
  halp::knob_f32<"LFO " #N " Phase", halp::range{0., 360., 0.}> lfo##N##_phase;         \
  halp::time_chooser<"LFO " #N " Delay", halp::range{0., 4., 0.}> lfo##N##_delay;
    PICOPLUS_LFO_PORTS(1, Sine, 4., 0.5)
    PICOPLUS_LFO_PORTS(2, Triangle, 0.2, 0.1)
    PICOPLUS_LFO_PORTS(3, Sine, 8., 0.3)
    PICOPLUS_LFO_PORTS(4, Random, 0.25, 0.3)
#undef PICOPLUS_LFO_PORTS

    // ---- playing ----
    PICOPLUS_COMBO("Play Mode", PlayMode, kPlayModeLabels, PlayMode::Poly) play_mode;
    halp::time_chooser<"Glide", halp::range{0., 2., 0.}> glide;
    halp::spinbox_i32<"Bend Range", halp::range{0, 48, 2}> bend_range;
    halp::spinbox_i32<"Octave", halp::range{-3, 3, 0}> octave;
    halp::knob_f32<"Tune", halp::range{-100., 100., 0.}> tune;
    halp::knob_f32<"Vel Level", halp::range{0., 1., 0.5}> vel_level;
    PICOPLUS_COMBO("Pressure To", ExprTarget, kExprLabels, ExprTarget::Off) pressure_to;
    PICOPLUS_COMBO("CC74 To", ExprTarget, kExprLabels, ExprTarget::Off) cc74_to;

    halp::knob_f32<"Level", halp::range{0., 4., 0.7}> level;
    halp::spinbox_i32<"Voices", halp::range{1, kMaxVoices, kMaxVoices}> voices;
  } inputs;

  struct
  {
    halp::fixed_audio_bus<"Output", float, 2> audio;
  } outputs;

  struct
  {
    std::function<void(SampleJob)> request;
    static SampleResult work(SampleJob j)
    {
      switch(j.kind)
      {
        case SampleJob::Allocate:
          // Zeroed here: the audio thread then writes pages already mapped
          return {
              SampleJob::Allocate, j.slot, j.gen,
              std::make_shared<std::vector<float>>(std::size_t(std::max<std::int64_t>(j.frames, 0))),
              nullptr};
        case SampleJob::Analyse:
          return {
              SampleJob::Analyse, j.slot, j.gen, nullptr,
              j.capture ? analyse(*j.capture, j.rate, j.root) : nullptr};
        default:
        case SampleJob::Dispose:
          // What it holds goes with it, here
          return {};
      }
    }
  } worker;

  Synth synth;

  std::function<void(LiveMessage)> send_message;
  LiveMessage sent;
  int sinceSent{0};
  int sinceResent{0};
  int sendEvery{1600};
  int resendEvery{24000};

  void prepare(halp::setup s)
  {
    synth.prepare(s.rate);
    sendEvery = std::max(1, int(s.rate / 30.));
    resendEvery = std::max(1, int(s.rate / 2.));
  }

  // ---- the samples: each copied off the host's file a block at a time,
  // then analysed on the worker. All of it on the audio thread but the
  // worker's part, which allocates, analyses and frees. ----
  enum class Stage : std::uint8_t
  {
    Idle,
    Allocating,
    Copying,
    Analysing
  };
  //! Samples of the host's file copied per tick, for a tick of `frames`: in
  //! proportion to it, so that the copy is a few percent of a tick's time
  //! at any buffer size; at least 4096, at most 65536
  [[nodiscard]] static constexpr std::int64_t copyBudget(int frames) noexcept
  {
    return std::clamp<std::int64_t>(std::int64_t(frames) * 64, 4096, 65536);
  }
  struct SampleSlot
  {
    Stage stage{Stage::Idle};
    std::uint32_t fileGen{0};     // the file the port holds
    std::uint32_t analysisGen{0}; // the analysis asked for last
    std::int64_t copyFrames{0}, copied{0};
    double fileRate{48000.};
    std::shared_ptr<std::vector<float>> capture; // the file, mono, ours
    std::shared_ptr<const Analysis> analysis;    // what its Sample bank plays
  };
  std::array<SampleSlot, 2> samples;

  [[nodiscard]] const halp::soundfile_view<float>& soundfile(int s) const noexcept
  {
    return s == 0 ? inputs.sample_a.soundfile : inputs.sample_b.soundfile;
  }
  [[nodiscard]] int rootOf(int s) const noexcept
  {
    return s == 0 ? inputs.root_a.value : inputs.root_b.value;
  }

  //! What we hold no longer: freed on the worker
  void dispose(std::shared_ptr<std::vector<float>> c, std::shared_ptr<const Analysis> a)
  {
    if(!c && !a)
      return;
    if(worker.request)
      worker.request(SampleJob{SampleJob::Dispose, 0, 0, 0, 0., -1, std::move(c), std::move(a)});
  }

  //! A new file in a port, or none: on the audio thread
  void sampleChanged(int s)
  {
    auto& sl = samples[std::size_t(s)];
    // An analysis still on its way is of the file before: it must not land
    sl.fileGen++;
    sl.analysisGen++;
    dispose(std::exchange(sl.capture, nullptr), nullptr);
    const auto& sf = soundfile(s);
    if(!sf.data || sf.channels <= 0 || sf.frames <= 0)
    {
      synth.setAnalysis(s, nullptr);
      dispose(nullptr, std::exchange(sl.analysis, nullptr));
      sl.stage = Stage::Idle;
      return;
    }
    sl.fileRate = sf.rate > 0 ? double(sf.rate) : 48000.;
    sl.copyFrames
        = std::min<std::int64_t>(sf.frames, std::int64_t(kMaxAnalysisSeconds * sl.fileRate));
    sl.copied = 0;
    sl.stage = Stage::Allocating;
    if(worker.request)
      worker.request(SampleJob{
          SampleJob::Allocate, std::uint8_t(s), sl.fileGen, sl.copyFrames, sl.fileRate, -1,
          {}, {}});
  }

  void rootChanged(int s)
  {
    auto& sl = samples[std::size_t(s)];
    if(sl.capture && sl.copied == sl.copyFrames
       && (sl.stage == Stage::Idle || sl.stage == Stage::Analysing))
      requestAnalysis(s);
  }

  void requestAnalysis(int s)
  {
    auto& sl = samples[std::size_t(s)];
    sl.analysisGen++;
    sl.stage = Stage::Analysing;
    if(worker.request)
      worker.request(SampleJob{
          SampleJob::Analyse, std::uint8_t(s), sl.analysisGen, 0, sl.fileRate, rootOf(s),
          sl.capture, {}});
  }

  void installCapture(int s, std::uint32_t gen, std::shared_ptr<std::vector<float>> c)
  {
    auto& sl = samples[std::size_t(s)];
    if(gen != sl.fileGen || sl.stage != Stage::Allocating || !c
       || std::int64_t(c->size()) != sl.copyFrames)
    {
      dispose(std::move(c), nullptr);
      return;
    }
    dispose(std::exchange(sl.capture, std::move(c)), nullptr);
    sl.copied = 0;
    sl.stage = Stage::Copying;
  }

  void installAnalysis(int s, std::uint32_t gen, std::shared_ptr<const Analysis> a)
  {
    auto& sl = samples[std::size_t(s)];
    if(gen != sl.analysisGen || sl.stage != Stage::Analysing || !a)
    {
      dispose(nullptr, std::move(a));
      return;
    }
    auto old = std::exchange(sl.analysis, std::move(a));
    synth.setAnalysis(s, sl.analysis.get());
    dispose(nullptr, std::move(old));
    sl.stage = Stage::Idle;
  }

  //! A block of a file into our buffer, its channels averaged
  void copySome(int s, int frames)
  {
    auto& sl = samples[std::size_t(s)];
    const auto& sf = soundfile(s);
    if(!sl.capture || !sf.data || sf.channels <= 0)
    {
      sl.stage = Stage::Idle;
      return;
    }
    const std::int64_t chunk = std::max<std::int64_t>(1, copyBudget(frames) / sf.channels);
    const std::int64_t end = std::min(sl.copyFrames, sl.copied + chunk);
    float* out = sl.capture->data();
    const float g = 1.f / float(sf.channels);
    for(std::int64_t i = sl.copied; i < end; i++)
    {
      float acc = 0.f;
      for(int c = 0; c < sf.channels; c++)
        acc += sf.data[c][i];
      // A file's NaN or infinity would poison its whole analysis
      out[i] = synthimi::finite(acc) ? acc * g : 0.f;
    }
    sl.copied = end;
    if(sl.copied >= sl.copyFrames)
      requestAnalysis(s);
  }

  [[nodiscard]] LiveMessage::Sample sampleState(int s) const noexcept
  {
    const auto& sl = samples[std::size_t(s)];
    if(sl.stage != Stage::Idle)
      return LiveMessage::Loading;
    return sl.analysis ? LiveMessage::Ready : LiveMessage::None;
  }

  // ---- the controls ----
  Params params() const noexcept
  {
    Params p;
    const auto& in = inputs;
    p.src = {{{in.a_bank.value, in.a_frame.value}, {in.b_bank.value, in.b_frame.value}}};
    auto bars = [](const std::vector<float>& v, std::array<float, kDrawBars>& out) {
      out.fill(0.f);
      std::copy_n(v.begin(), std::min(v.size(), out.size()), out.begin());
    };
    bars(in.a_draw.value, p.draw[0]);
    bars(in.b_draw.value, p.draw[1]);
    p.morph = in.morph.value;
    p.pitchKeep = in.pitch_keep.value;
    p.formantKeep = in.formant_keep.value;
    p.scan = in.scan.value;
    p.scanLoop = in.scan_loop.value;
    p.partials = in.partials.value;
    p.parity = in.parity.value;
    p.tilt = in.tilt.value;
    p.stiffness = in.stiffness.value;
    p.warp = in.warp.value;
    p.harmonize = in.harmonize.value;
    p.chord = in.chord.value;
    p.phase = in.phase.value;
    p.filter = in.filter.value;
    p.cutoff = in.cutoff.value;
    p.resonance = in.resonance.value;
    p.slope = in.slope.value;
    p.keyTrack = in.key_track.value;
    p.velCutoff = in.vel_cutoff.value;
    p.vowel = in.vowel.value;
    p.formantShift = in.formant_shift.value;
    p.formant = in.formant.value;
    p.aA = in.a_attack.value;
    p.aD = in.a_decay.value;
    p.aS = in.a_sustain.value;
    p.aR = in.a_release.value;
    p.attackTilt = in.attack_tilt.value;
    p.decayTilt = in.decay_tilt.value;
    p.strum = in.strum.value;
    p.transient = in.transient.value;
    p.transientTime = in.transient_time.value;
    p.blur = in.blur.value;
    p.sA = in.s_attack.value;
    p.sD = in.s_decay.value;
    p.sS = in.s_sustain.value;
    p.sR = in.s_release.value;
    p.envCutoff = in.env_cutoff.value;
    p.envMorph = in.env_morph.value;
    p.noise = in.noise.value;
    p.shimmer = in.shimmer.value;
    p.unison = in.unison.value;
    p.detune = in.detune.value;
    p.stereo = in.stereo.value;
    p.width = in.width.value;
    auto lfo = [](auto& target, auto& shape, auto& period, auto& depth, auto& phase,
                  auto& delay) {
      return LfoParams{target.value, shape.value,         period.value,
                       depth.value,  phase.value / 360.f, delay.value};
    };
    p.lfos = {
        lfo(in.lfo1_target, in.lfo1_shape, in.lfo1_period, in.lfo1_depth, in.lfo1_phase,
            in.lfo1_delay),
        lfo(in.lfo2_target, in.lfo2_shape, in.lfo2_period, in.lfo2_depth, in.lfo2_phase,
            in.lfo2_delay),
        lfo(in.lfo3_target, in.lfo3_shape, in.lfo3_period, in.lfo3_depth, in.lfo3_phase,
            in.lfo3_delay),
        lfo(in.lfo4_target, in.lfo4_shape, in.lfo4_period, in.lfo4_depth, in.lfo4_phase,
            in.lfo4_delay)};
    p.play = in.play_mode.value;
    p.glide = in.glide.value;
    p.bendRange = float(in.bend_range.value);
    p.octave = float(in.octave.value);
    p.tune = in.tune.value;
    p.velLevel = in.vel_level.value;
    p.pressureTo = in.pressure_to.value;
    p.cc74To = in.cc74_to.value;
    p.level = in.level.value;
    p.voices = in.voices.value;
    p.sanitize();
    return p;
  }

  using tick = halp::tick;
  void operator()(halp::tick t)
  {
    for(int s = 0; s < 2; s++)
      if(samples[std::size_t(s)].stage == Stage::Copying)
        copySome(s, t.frames);

    const int frames = t.frames;
    float* l = outputs.audio.samples[0];
    float* r = outputs.audio.samples[1];
    if(frames <= 0 || !l || !r)
      return;
    const Params p = params();
    int pos = 0;
    for(const auto& msg : inputs.midi)
    {
      const int n = int(msg.bytes.size());
      if(n < 1)
        continue;
      const int at = std::clamp(int(msg.timestamp), pos, frames);
      if(at > pos)
      {
        synth.render(p, l + pos, r + pos, at - pos);
        pos = at;
      }
      unsigned char bytes[3]{};
      for(int i = 0; i < std::min(n, 3); i++)
        bytes[i] = msg.bytes[std::size_t(i)];
      synth.midi(bytes, std::min(n, 3), p);
    }
    if(pos < frames)
      synth.render(p, l + pos, r + pos, frames - pos);

    if(!send_message)
      return;
    sinceSent = std::min(sinceSent + std::min(frames, sendEvery), sendEvery);
    sinceResent = std::min(sinceResent + std::min(frames, resendEvery), resendEvery);
    if(sinceSent >= sendEvery)
    {
      sinceSent = 0;
      LiveMessage now;
      now.spectrum = synth.liveSpectrum();
      for(int s = 0; s < 2; s++)
      {
        auto& info = now.samples[std::size_t(s)];
        info.state = sampleState(s);
        if(const auto& an = samples[std::size_t(s)].analysis)
        {
          info.root = an->root;
          info.pitched = an->pitched;
          info.seconds = float(an->duration());
        }
      }
      if(now != sent || sinceResent >= resendEvery)
      {
        sent = now;
        sinceResent = 0;
        send_message(now);
      }
    }
  }

  //! An LFO's controls, greyed out while it moves nothing
  static_assert(int(ModTarget::Off) == 0);
  template <auto Target, std::size_t... I>
  static auto lfoOn(std::index_sequence<I...>)
      -> halp::enabled_when<Target, ModTarget(I + 1)...>;
  template <auto Target>
  using lfo_on
      = decltype(lfoOn<Target>(std::make_index_sequence<std::size_t(kModTargetCount - 1)>{}));

  struct ui
  {
    halp_meta(name, "Main")
    halp_meta(layout, halp::layouts::vbox)
    halp_meta(background, halp::colors::background_mid)

    struct
    {
      halp_meta(layout, halp::layouts::hbox)
      struct
      {
        halp_meta(name, "Spectrum")
        halp_meta(layout, halp::layouts::section)
        halp_meta(background, halp::colors::background_dark)
        struct
        {
          halp_meta(layout, halp::layouts::hbox)
          // Each source's harmonics under its Draw port, as a port's widget
          struct
          {
            halp_meta(layout, halp::layouts::vbox)
            halp::item<&ins::a_draw, halp::look{.widget = halp::control_widget::none}> a_draw;
            halp::custom_multi_control<HarmonicsPane<0>, &ins::a_draw, &ins::a_bank, &ins::a_frame>
                a;
            halp::item<&ins::b_draw, halp::look{.widget = halp::control_widget::none}> b_draw;
            halp::custom_multi_control<HarmonicsPane<1>, &ins::b_draw, &ins::b_bank, &ins::b_frame>
                b;
          } harmonics;
          halp::custom_multi_control<
              OutputView, &ins::filter, &ins::cutoff, &ins::resonance, &ins::slope,
              &ins::vowel, &ins::formant_shift, &ins::formant>
              output;
        } panes;
      } spectrum;

      struct
      {
        halp_meta(name, "Sources")
        halp_meta(layout, halp::layouts::section)
        halp_meta(background, halp::colors::background_dark)
        struct
        {
          halp_meta(layout, halp::layouts::grid)
          halp_meta(alignment, halp::alignments::center)
          halp_meta(columns, 2)
          halp::control<&ins::a_bank, dropdown_as("A")> a;
          halp::control<&ins::a_frame, small_knob_as("Frame")> af;
          halp::control<&ins::b_bank, dropdown_as("B")> b;
          halp::control<&ins::b_frame, small_knob_as("Frame")> bf;
          halp::control<&ins::morph, small_knob_as("Morph")> morph;
          halp::control<&ins::scan, small_knob_as("Scan")> scan;
          halp::control<&ins::scan_loop, dropdown_as("Loop")> loop;
        } grid;
      } sources;
    } top;

    struct
    {
      halp_meta(layout, halp::layouts::tabs)
      halp_meta(background, halp::colors::background_dark)

      struct
      {
        halp_meta(name, "Harmonics")
        halp_meta(layout, halp::layouts::grid)
        halp_meta(alignment, halp::alignments::center)
        halp_meta(columns, 9)
        halp::item<&ins::partials> partials;
        halp::control<&ins::parity, small_knob_as("Parity")> parity;
        halp::control<&ins::tilt, small_knob_as("Tilt")> tilt;
        halp::control<&ins::stiffness, small_knob_as("Stiffness")> stiffness;
        halp::control<&ins::warp, small_knob_as("Warp")> warp;
        halp::control<&ins::harmonize, small_knob_as("Harmonize")> harmonize;
        halp::control<&ins::chord, dropdown_as("Chord")> chord;
        halp::control<&ins::phase, dropdown_as("Phase")> phase;
        halp::control<&ins::filter, dropdown_as("Filter")> filter;
        halp::control<&ins::cutoff, small_knob_as("Cutoff")> cutoff;
        halp::control<&ins::resonance, small_knob_as("Reso")> reso;
        halp::control<&ins::slope, small_knob_as("Slope")> slope;
        halp::control<&ins::key_track, small_knob_as("Key")> key;
        halp::control<&ins::vel_cutoff, small_knob_as("Vel")> vel;
        halp::control<&ins::env_cutoff, small_knob_as("Env")> env;
        halp::control<&ins::vowel, small_knob_as("Vowel")> vowel;
        halp::control<&ins::formant_shift, small_knob_as("Shift")> shift;
        halp::control<&ins::formant, small_knob_as("Formant")> formant;
      } harmonics;

      struct
      {
        halp_meta(name, "Envelopes")
        halp_meta(layout, halp::layouts::grid)
        halp_meta(alignment, halp::alignments::center)
        halp_meta(columns, 8)
        halp::control<&ins::a_attack, small_knob_as("Attack")> a;
        halp::control<&ins::a_decay, small_knob_as("Decay")> d;
        halp::control<&ins::a_sustain, small_knob_as("Sustain")> s;
        halp::control<&ins::a_release, small_knob_as("Release")> r;
        halp::control<&ins::attack_tilt, small_knob_as("Atk Tilt")> at;
        halp::control<&ins::decay_tilt, small_knob_as("Dec Tilt")> dt;
        halp::control<&ins::strum, small_knob_as("Strum")> strum;
        halp::control<&ins::blur, small_knob_as("Blur")> blur;
        halp::control<&ins::s_attack, small_knob_as("Spec A")> sa;
        halp::control<&ins::s_decay, small_knob_as("Spec D")> sd;
        halp::control<&ins::s_sustain, small_knob_as("Spec S")> ss;
        halp::control<&ins::s_release, small_knob_as("Spec R")> sr;
        halp::control<&ins::env_morph, small_knob_as("Env Morph")> em;
        halp::control<&ins::transient, small_knob_as("Transient")> tr;
        halp::control<&ins::transient_time, small_knob_as("Tr. Time")> tt;
      } envelopes;

      struct
      {
        halp_meta(name, "Motion")
        halp_meta(layout, halp::layouts::grid)
        halp_meta(alignment, halp::alignments::center)
        halp_meta(columns, 6)
        halp::control<&ins::noise, small_knob_as("Noise")> noise;
        halp::control<&ins::shimmer, small_knob_as("Shimmer")> shimmer;
        halp::item<&ins::unison> unison;
        halp::control<&ins::detune, small_knob_as("Detune")> detune;
        halp::control<&ins::stereo, dropdown_as("Stereo")> stereo;
        halp::control<&ins::width, small_knob_as("Width")> width;
      } motion;

      struct
      {
        halp_meta(name, "Modulation")
        halp_meta(layout, halp::layouts::grid)
        halp_meta(alignment, halp::alignments::center)
        halp_meta(columns, 6)
#define PICOPLUS_LFO_CELL(N, PORT, LOOK)                                                 \
  struct                                                                                \
  {                                                                                     \
    halp_meta(layout, halp::layouts::container)                                         \
    static constexpr auto condition() { return lfo_on<&ins::lfo##N##_target>{}; }       \
    halp::control<&ins::lfo##N##_##PORT, LOOK> PORT;                                    \
  } PORT##N;
#define PICOPLUS_LFO_ROW(N)                                                              \
  halp::control<&ins::lfo##N##_target, dropdown_as("LFO " #N)> target##N;               \
  PICOPLUS_LFO_CELL(N, shape, dropdown_as("Shape"))                                     \
  PICOPLUS_LFO_CELL(N, period, small_knob_as("Period"))                                 \
  PICOPLUS_LFO_CELL(N, depth, small_knob_as("Depth"))                                   \
  PICOPLUS_LFO_CELL(N, phase, small_knob_as("Phase"))                                   \
  PICOPLUS_LFO_CELL(N, delay, small_knob_as("Delay"))
        PICOPLUS_LFO_ROW(1)
        PICOPLUS_LFO_ROW(2)
        PICOPLUS_LFO_ROW(3)
        PICOPLUS_LFO_ROW(4)
#undef PICOPLUS_LFO_ROW
#undef PICOPLUS_LFO_CELL
      } modulation;

      struct
      {
        halp_meta(name, "Play")
        halp_meta(layout, halp::layouts::grid)
        halp_meta(alignment, halp::alignments::center)
        halp_meta(columns, 5)
        halp::control<&ins::play_mode, dropdown_as("Mode")> mode;
        halp::control<&ins::glide, small_knob_as("Glide")> glide;
        halp::item<&ins::octave> octave;
        halp::control<&ins::tune, small_knob_as("Tune")> tune;
        halp::item<&ins::bend_range, halp::label_as("Bend")> bend;
        halp::control<&ins::vel_level, small_knob_as("Vel")> vel;
        halp::control<&ins::pressure_to, dropdown_as("Pressure")> pressure;
        halp::control<&ins::cc74_to, dropdown_as("CC 74")> cc74;
        halp::control<&ins::level, small_knob_as("Level")> level;
        halp::item<&ins::voices> voices;
      } play;

      struct
      {
        halp_meta(name, "Sample")
        halp_meta(layout, halp::layouts::grid)
        halp_meta(alignment, halp::alignments::center)
        halp_meta(columns, 2)
        halp::item<&ins::sample_a> sample_a;
        halp::item<&ins::root_a> root_a;
        halp::item<&ins::sample_b> sample_b;
        halp::item<&ins::root_b> root_b;
        halp::control<&ins::pitch_keep, small_knob_as("Pitch Keep")> keep;
        halp::control<&ins::formant_keep, small_knob_as("Formant Keep")> formant_keep;
      } sample;
    } bottom;

    void reset()
    {
      auto& v = top.spectrum.panes;
      v.harmonics.a.reset();
      v.harmonics.b.reset();
      v.output.reset();
    }

    struct bus
    {
      static void process_message(ui& self, LiveMessage msg)
      {
        auto& v = self.top.spectrum.panes;
        auto show = [](auto& view, const auto& value, auto& shown) {
          if(shown == value)
            return;
          shown = value;
          view.repaint();
        };
        show(v.harmonics.a, msg.samples[0], v.harmonics.a.sample);
        show(v.harmonics.b, msg.samples[1], v.harmonics.b.sample);
        show(v.output, msg.spectrum, v.output.spectrum);
      }
    };
  };
};

inline void SampleResult::operator()(PicoPlus& p)
{
  if(kind == SampleJob::Allocate)
    p.installCapture(slot, gen, std::move(capture));
  else if(kind == SampleJob::Analyse)
    p.installAnalysis(slot, gen, std::move(analysis));
}

inline constexpr int kPresetPorts = 86;
static_assert(avnd::parameter_input_introspection<PicoPlus>::size == kPresetPorts);
}
