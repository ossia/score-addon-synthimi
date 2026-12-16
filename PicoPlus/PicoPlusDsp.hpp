#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

/* PicoPlus: an additive synthesizer. Each voice is a bank of up to 512 sines.
 *
 * Every kCtrl samples, for each voice, its spectrum, on 256 harmonics, eight
 * per SIMD vector:
 *
 *   sources A and B, read at their frames, morphed     (Dsp/Sources.hpp)
 *   -> Partials, Parity          on the harmonic's number
 *   -> the frequencies: pitch, Stiffness, Warp, the source's own deviations,
 *      then Harmonize
 *   -> Tilt, Filter, Formant, and the band limit, in Hz  (Dsp/Shaping.hpp)
 *
 * kept from one period to the next while none of what it depends on moves
 * (HarmonicKey): a held note pays for it once. Then, for each sine:
 *
 *   -> Blur: a one-pole on its target, at least kMinBlur
 *   -> its envelope: the Amp ADSR, its times scaled by Attack Tilt and Decay
 *      Tilt for its frequency, and started late by Strum for its number
 *   -> Noise: its amplitude modulated by narrowband noise (Loris' bandwidth
 *      enhancement, its mean power kept)
 *   -> Unison copies, detuned; Shimmer and Transient move each copy's
 *      frequency; the pan of each
 *
 * and each sine gets a target level per side, reached by a linear ramp over
 * the period. Per sample, only the sines: a complex rotation and two
 * multiply-adds each, eight at a time, two blocks of eight at once so that
 * their rotations overlap; a block of eight silent ones costs nothing.
 *
 * The sines are rotators, z <- z w with w = e^{j omega}: continuous through
 * any pitch change. Every step is an exact multiple of the fundamental's, in
 * double, and each sine keeps its exact phase in double. The float rotation
 * turns a little more or less than its step: that difference is measured and
 * taken back every period. The rotators are renormalised every period, and a
 * few blocks of them set back to their exact phase, so that each is every
 * kBlocks / 2 periods. The phases do not drift: an Aligned saw stays the saw
 * it started as however long the note is held.
 *
 * Nothing allocates after prepare().
 */

#include <PicoPlus/Dsp/Base.hpp>
#include <PicoPlus/Dsp/Shaping.hpp>
#include <PicoPlus/Dsp/Sources.hpp>
#include <Dsp/Adsr.hpp>
#include <Dsp/Denormals.hpp>
#include <Dsp/Mono.hpp>
#include <Dsp/Output.hpp>
#include <Dsp/Stiffness.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>

namespace picoplus
{
using synthimi::Adsr;
using ScopedFlushDenormals = synthimi::ScopedFlushDenormals<>;

//! The LFOs' outputs are smoothed over this, so that a square's step does not
//! click
inline constexpr double kLfoSlew = 0.001;
//! Every change of a partial's target level is smoothed over at least this:
//! a bank, a frame or a filter that jumps does not click
inline constexpr double kMinBlur = 0.002;
//! Under this, a partial is silent and its block of eight may be skipped
inline constexpr float kSilent = 1e-7f;
//! The level of a voice at full velocity, before Level
inline constexpr float kPerVoice = 0.35f;
//! Noise's band around a partial: a one-pole at this corner, under half the
//! control rate from 19.2 kHz up
inline constexpr double kNoiseCorner = 300.;

struct SourceParams
{
  SourceId bank{SourceId::SineSaw};
  float frame{0.f};
};

struct LfoParams
{
  ModTarget target{ModTarget::Off};
  LfoShape shape{LfoShape::Sine};
  float period{2.f}; // seconds
  float depth{0.5f};
  float phase{0.f};  // cycles
  float delay{0.f};  // seconds
};

struct Params
{
  std::array<SourceParams, 2> src{
      {{SourceId::SineSaw, 1.f}, {SourceId::Organ, 0.5f}}};
  std::array<std::array<float, kDrawBars>, 2> draw{};
  float morph{0.f};
  float pitchKeep{0.3f};
  float formantKeep{0.f};
  float scan{0.f};
  ScanLoop scanLoop{ScanLoop::Off};

  int partials{kHarmonics};
  float parity{0.f};
  float tilt{0.f};      // dB per octave
  float stiffness{0.f};
  float warp{0.f};
  float harmonize{0.f};
  Chord chord{Chord::Major};
  PhaseMode phase{PhaseMode::Aligned};

  FilterMode filter{FilterMode::LowPass};
  float cutoff{8000.f};
  float resonance{0.2f};
  float slope{24.f};
  float keyTrack{0.5f};
  float velCutoff{12.f};
  float vowel{0.f};
  float formantShift{0.f};
  float formant{0.f};

  float aA{0.005f}, aD{0.3f}, aS{0.8f}, aR{0.4f};
  float attackTilt{0.f}, decayTilt{0.f};
  float strum{0.f}; // seconds: up from the fundamental, or down to it if negative
  float transient{0.f}, transientTime{0.03f};
  float blur{0.f};
  float sA{0.005f}, sD{0.4f}, sS{0.3f}, sR{0.4f};
  float envCutoff{0.f};
  float envMorph{0.f};

  float noise{0.f};
  float shimmer{0.f};
  int unison{1};
  float detune{15.f};
  StereoMode stereo{StereoMode::Rising};
  float width{0.3f};

  std::array<LfoParams, kLfos> lfos{};

  PlayMode play{PlayMode::Poly};
  float glide{0.f};
  float bendRange{2.f};
  float octave{0.f};
  float tune{0.f};
  float velLevel{0.5f};
  ExprTarget pressureTo{ExprTarget::Off};
  ExprTarget cc74To{ExprTarget::Off};

  float level{0.7f};
  int voices{kMaxVoices};

  //! In the ports' ranges (PicoPlus.hpp); NaN is the port's default
  void sanitize() noexcept
  {
    for(auto& s : src)
    {
      s.bank = saneEnum(s.bank, kSourceCount);
      s.frame = sane(s.frame, 0.f, 1.f, 0.f);
    }
    for(auto& d : draw)
      for(auto& v : d)
        v = sane(v, 0.f, 1.f, 0.f);
    morph = sane(morph, 0.f, 1.f, 0.f);
    pitchKeep = sane(pitchKeep, 0.f, 1.f, 0.3f);
    formantKeep = sane(formantKeep, 0.f, 1.f, 0.f);
    scan = sane(scan, 0.f, 4.f, 0.f);
    scanLoop = saneEnum(scanLoop, kScanLoopCount);
    partials = std::clamp(partials, 1, kHarmonics);
    parity = sane(parity, -1.f, 1.f, 0.f);
    tilt = sane(tilt, -12.f, 12.f, 0.f);
    stiffness = sane(stiffness, 0.f, 1.f, 0.f);
    warp = sane(warp, -1.f, 1.f, 0.f);
    harmonize = sane(harmonize, 0.f, 1.f, 0.f);
    chord = saneEnum(chord, kChordCount);
    phase = saneEnum(phase, kPhaseModeCount);
    filter = saneEnum(filter, kFilterModeCount);
    cutoff = sane(cutoff, 20.f, 20000.f, 8000.f);
    resonance = sane(resonance, 0.f, 1.f, 0.2f);
    slope = sane(slope, 6.f, 96.f, 24.f);
    keyTrack = sane(keyTrack, 0.f, 1.f, 0.5f);
    velCutoff = sane(velCutoff, 0.f, 48.f, 12.f);
    vowel = sane(vowel, 0.f, 1.f, 0.f);
    formantShift = sane(formantShift, -12.f, 12.f, 0.f);
    formant = sane(formant, 0.f, 1.f, 0.f);
    aA = sane(aA, 0.f, 10.f, 0.005f);
    aD = sane(aD, 0.f, 10.f, 0.3f);
    aS = sane(aS, 0.f, 1.f, 0.8f);
    aR = sane(aR, 0.f, 10.f, 0.4f);
    attackTilt = sane(attackTilt, -1.f, 1.f, 0.f);
    decayTilt = sane(decayTilt, -1.f, 1.f, 0.f);
    strum = sane(strum, -4.f, 4.f, 0.f);
    transient = sane(transient, 0.f, 1.f, 0.f);
    transientTime = sane(transientTime, 0.002f, 0.3f, 0.03f);
    blur = sane(blur, 0.f, 4.f, 0.f);
    sA = sane(sA, 0.f, 10.f, 0.005f);
    sD = sane(sD, 0.f, 10.f, 0.4f);
    sS = sane(sS, 0.f, 1.f, 0.3f);
    sR = sane(sR, 0.f, 10.f, 0.4f);
    envCutoff = sane(envCutoff, -72.f, 72.f, 0.f);
    envMorph = sane(envMorph, -1.f, 1.f, 0.f);
    noise = sane(noise, 0.f, 1.f, 0.f);
    shimmer = sane(shimmer, 0.f, 1.f, 0.f);
    unison = std::clamp(unison, 1, kMaxUnison);
    detune = sane(detune, 0.f, 100.f, 15.f);
    stereo = saneEnum(stereo, kStereoModeCount);
    width = sane(width, 0.f, 1.f, 0.3f);
    for(auto& l : lfos)
    {
      l.target = saneEnum(l.target, kModTargetCount);
      l.shape = saneEnum(l.shape, kLfoShapeCount);
      l.period = sane(l.period, 0.02f, 20.f, 2.f);
      l.depth = sane(l.depth, 0.f, 1.f, 0.5f);
      l.phase = sane(l.phase, 0.f, 1.f, 0.f);
      l.delay = sane(l.delay, 0.f, 4.f, 0.f);
    }
    play = saneEnum(play, kPlayModeCount);
    glide = sane(glide, 0.f, 2.f, 0.f);
    bendRange = std::round(sane(bendRange, 0.f, 48.f, 2.f));
    octave = std::round(sane(octave, -3.f, 3.f, 0.f));
    tune = sane(tune, -100.f, 100.f, 0.f);
    velLevel = sane(velLevel, 0.f, 1.f, 0.5f);
    pressureTo = saneEnum(pressureTo, kExprTargetCount);
    cc74To = saneEnum(cc74To, kExprTargetCount);
    level = sane(level, 0.f, 4.f, 0.7f);
    voices = std::clamp(voices, 1, kMaxVoices);
  }
};

//! What a voice's LFOs and expression add, this control period
struct ModAmounts
{
  float pitch{0.f}; // semitones
  float morph{0.f};
  std::array<float, 2> frame{};
  float cutoff{0.f}; // semitones
  float resonance{0.f};
  float warp{0.f};
  float vowel{0.f};
  float tilt{0.f};
  float width{0.f};
  float noise{0.f};
  float shimmer{0.f};
  float harmonize{0.f};
  float level{1.f};

  void add(ModTarget t, float depth, float v) noexcept
  {
    switch(t)
    {
      case ModTarget::Off:
        break;
      case ModTarget::Pitch:
        pitch += kModPitch * depth * depth * v;
        break;
      case ModTarget::Morph:
        morph += depth * v;
        break;
      case ModTarget::FrameA:
        frame[0] += depth * v;
        break;
      case ModTarget::FrameB:
        frame[1] += depth * v;
        break;
      case ModTarget::Cutoff:
        cutoff += kModCutoff * depth * v;
        break;
      case ModTarget::Resonance:
        resonance += 0.5f * depth * v;
        break;
      case ModTarget::Warp:
        warp += depth * v;
        break;
      case ModTarget::Vowel:
        vowel += depth * v;
        break;
      case ModTarget::Tilt:
        tilt += kModTilt * depth * v;
        break;
      case ModTarget::Width:
        width += depth * v;
        break;
      case ModTarget::Level:
        level *= 1.f - depth * 0.5f * (1.f - v);
        break;
      case ModTarget::Harmonize:
        harmonize += depth * v;
        break;
    }
  }

  //! Pressure (0..1) or CC 74 (-1..1 around its centre)
  void expression(ExprTarget t, float v, float full) noexcept
  {
    switch(t)
    {
      case ExprTarget::Off:
        break;
      case ExprTarget::Morph:
        morph += full * v;
        break;
      case ExprTarget::Cutoff:
        cutoff += kModCutoff * full * v;
        break;
      case ExprTarget::Vowel:
        vowel += full * v;
        break;
      case ExprTarget::FrameA:
        frame[0] += full * v;
        break;
      case ExprTarget::Noise:
        noise += full * v;
        break;
      case ExprTarget::Shimmer:
        shimmer += full * v;
        break;
      case ExprTarget::Harmonize:
        harmonize += full * v;
        break;
    }
  }
};

//! What the editor shows of the newest sounding voice: its partials, and
//! the filter and formant as it plays them, its key tracking, envelope and
//! modulation included
struct LiveSpectrum
{
  static constexpr int kShown = kHarmonics;
  int count{0};
  float f0{0.f};
  float cutoff{0.f}; // Hz
  float resonance{0.f};
  float vowel{0.f};
  std::array<float, kShown> hz{};
  std::array<float, kShown> level{}; // linear, both sides

  bool operator==(const LiveSpectrum&) const = default;
};

/*! Where a scan puts a source's position, `t` seconds into the note: from
 *  `start`, at `speed` banks per `length` seconds, held at the end, looped
 *  over what is left, or back and forth over it
 */
[[nodiscard]] inline float scanned(float start, float speed, double t, double length, ScanLoop loop) noexcept
{
  if(speed <= 0.f || length <= 0.)
    return start;
  const double moved = double(speed) * t / length;
  const double span = 1. - double(start);
  switch(loop)
  {
    default:
    case ScanLoop::Off:
      return float(std::min(1., start + moved));
    case ScanLoop::Loop:
      if(span < 1e-4)
        return start;
      return float(start + std::fmod(moved, span));
    case ScanLoop::BackAndForth: {
      if(span < 1e-4)
        return start;
      const double c = std::fmod(moved, 2. * span);
      return float(start + (c < span ? c : 2. * span - c));
    }
  }
}

class Synth
{
public:
  //! The sines of one voice, structure of arrays: what the render loop reads
  //! first, then what the control period works with
  //! What the per-harmonic stage of a voice depends on: while it stays the
  //! same, a period reuses the last one's
  struct HarmonicKey
  {
    float lf0{-1.f}, morph{0.f}, frameA{0.f}, frameB{0.f}, scanAge{0.f}, keep{0.f};
    float formantKeep{0.f};
    float parity{0.f}, tilt{0.f}, warp{0.f}, stiffness{0.f}, harmonize{0.f};
    float cutoff{0.f}, resonance{0.f}, slope{0.f};
    float vowel{0.f}, shift{0.f}, formant{0.f};
    float noise{0.f}, transient{0.f};
    int bankA{-1}, bankB{-1}, partials{0}, filter{0}, harmonics{0}, scanLoop{0}, chord{0};
    std::uint32_t drawn{0};
    std::uint32_t analysis{0};

    bool operator==(const HarmonicKey&) const = default;
  };

  struct alignas(64) Bank
  {
    alignas(64) std::array<float, kSlots> zr{}, zi{}, wr{}, wi{};
    alignas(64) std::array<float, kSlots> aL{}, aR{}, sL{}, sR{};
    alignas(64) std::array<double, kSlots> phase{}, omega{};
    alignas(64) std::array<float, kSlots> omegaF{}; // what w was computed from
    alignas(64) std::array<float, kSlots> drift{};  // how far w turns past omega
    alignas(64) std::array<float, kSlots> env{}, atk{}, dmul{}, rmul{};
    //! Strum: the seconds each sine still waits before its envelope moves
    alignas(64) std::array<float, kSlots> wait{};
    alignas(64) std::array<float, kSlots> blur{};
    alignas(64) std::array<float, kSlots> noise{};
    alignas(64) std::array<std::uint32_t, kSlots> noiseRng{};
    alignas(64) std::array<float, kSlots> scatter{};
    alignas(64) std::array<float, kSlots> shF{}, shFt{}, shA{}, shAt{}, shPhase{}, shRate{};
    //! Each sine's gains to the left and the right, for panMode and panWidth
    alignas(64) std::array<float, kSlots> panL{}, panR{};
    StereoMode panMode{StereoMode::Rising};
    float panWidth{-1.f};
    std::array<bool, kBlocks> live{};
    std::array<bool, kBlocks> precise{}; // its rotation in double, its drift known
    //! The per-harmonic stage, kept from one period to the next
    alignas(64) std::array<float, kHarmonics> lfH{}, relH{}, tgtH{}, bandH{};
    //! n 2^rel: the harmonic's frequency over f0
    alignas(64) std::array<float, kHarmonics> ratioH{};
    //! Noise's two factors: sqrt(1 - k), and sqrt(2 k) times the noise's gain
    alignas(64) std::array<float, kHarmonics> steadyH{}, noisyH{};
    //! Harmonize's offsets, and what they were computed from: the octaves
    //! each harmonic was from n f0 before it. Kept while those stay: they do
    //! not depend on the pitch
    alignas(64) std::array<float, kHarmonics> harmIn{}, harmOff{};
    float harmAmount{-1.f};
    Chord harmChord{Chord::Major};
    HarmonicKey key{};
    int top{0};
    float relSum{0.f}; // a checksum of relH
    bool harmonic{true}, anyNoise{false};
    int blocks{0}; // the blocks the copies take, the resonance's apart
    int pending{0}; // samples rendered since the exact phases moved
    std::uint32_t rng{1u};

    float random() noexcept
    {
      rng ^= rng << 13;
      rng ^= rng >> 17;
      rng ^= rng << 5;
      return float(rng >> 8) / 8388608.f - 1.f;
    }
  };

  struct Voice
  {
    enum State : std::uint8_t
    {
      Free,
      Active,
      Stealing
    } state{Free};
    int note{60};
    int channel{0};
    float velocity{1.f};
    float velGain{1.f};
    bool held{false};
    bool sustained{false};
    bool released{false};
    std::uint64_t stamp{0};
    double pitch{60.};
    float target{60.f};
    double age{0.};
    float pressure{0.f};
    bool hasPressure{false};
    Adsr spec;
    int pendingNote{-1};
    int pendingChannel{0};
    float pendingVelocity{0.f};
    bool pendingSustained{false};
    float fade{1.f};
    std::array<Lfo, kLfos> lfo{};
    std::array<float, kLfos> lfoOut{};
    double vibrato{0.};
    bool primed{false};
    //! The layout of its sines, from its note-on: copies of `harmonics` each
    int copies{1};
    int harmonics{kHarmonics};
    //! The envelope times its multipliers were computed for
    std::array<float, 7> envKey{-1.f, -1.f, -1.f, -1.f, -1.f, -1.f, -1.f};
    float lastF0{0.f};
    //! The filter and the vowel it last played with, for the editor
    float lastCutoff{0.f}, lastResonance{0.f}, lastVowel{0.f};
    //! The longest Strum wait still running, seconds
    float strumLeft{0.f};

    [[nodiscard]] bool gate() const noexcept { return held || sustained; }
  };

  void prepare(double rate)
  {
    const double next = (rate > 0. && finite(rate)) ? rate : 48000.;
    if(prepared && next == fs)
      return;
    prepared = true;
    fs = next;
    (void)builtinBanks(); // built once per process, here: never on audio
    (void)tables();
    if(!banks)
      banks = std::make_unique<std::array<Bank, kMaxVoices>>();
    for(int i = 0; i < kMaxVoices; i++)
      resetVoice(i);
    channels = {};
    monoStack.clear();
    tickLeft = 0;
    counter = 0;
    modWheel = 0.f;
    output.prepare(fs);
    band = shaping::BandLimit::make(fs);
    noisePole = float(1. - std::exp(-kTwoPiD * kNoiseCorner * kCtrl / fs));
    // White, uniform (variance 1/3), through the one-pole (times a / (2 - a)),
    // then ramped linearly between periods (times (2 + rho) / 3, rho = 1 - a,
    // its correlation from one period to the next): to a variance of 1/2
    noiseNorm = float(std::sqrt(
        1.5 * (2. - noisePole) / noisePole * 3. / (3. - noisePole)));
    drawn = {};
    drawnFrom = {};
  }

  [[nodiscard]] double sampleRate() const noexcept { return fs; }
  [[nodiscard]] int activeVoices() const noexcept
  {
    int n = 0;
    for(auto& v : voices)
      n += v.state != Voice::Free;
    return n;
  }

  //! The sound file's analysis the Sample bank of source s (A: 0, B: 1)
  //! plays, or none; the caller keeps it alive while it is set
  void setAnalysis(int s, const Analysis* a) noexcept
  {
    analysis[std::size_t(s & 1)] = a;
    analysisGen++;
  }
  [[nodiscard]] const Analysis* currentAnalysis(int s) const noexcept
  {
    return analysis[std::size_t(s & 1)];
  }

  void midi(const unsigned char* m, int n, const Params& p) noexcept
  {
    if(n < 1 || !banks) // not prepared yet
      return;
    follow(p);
    const int status = m[0] & 0xF0;
    const int ch = m[0] & 0x0F;
    const int d1 = n > 1 ? (m[1] & 0x7F) : 0;
    const int d2 = n > 2 ? (m[2] & 0x7F) : 0;
    auto& cs = channels[std::size_t(ch)];
    switch(status)
    {
      case 0x90:
        if(n < 3)
          return;
        if(d2 > 0)
          noteOn(d1, ch, float(d2) / 127.f, p);
        else
          noteOff(d1, ch, p);
        break;
      case 0x80:
        if(n >= 2)
          noteOff(d1, ch, p);
        break;
      case 0xA0:
        for(auto& v : voices)
          if(v.state != Voice::Free && v.note == d1 && v.channel == ch)
          {
            v.pressure = float(d2) / 127.f;
            v.hasPressure = true;
          }
        break;
      case 0xB0:
        switch(d1)
        {
          case 1:
            modWheel = float(d2) / 127.f;
            break;
          case 74:
            cs.timbre = float(d2) / 127.f;
            break;
          case 64:
            if(d2 >= 64)
              cs.sustain = true;
            else
              sustainOff(ch);
            break;
          case 120:
          case 123:
            allOff(ch, d1 == 120);
            break;
          case 121:
            resetControllers(ch);
            break;
          default:
            break;
        }
        break;
      case 0xD0:
        cs.pressure = float(d1) / 127.f;
        break;
      case 0xE0:
        if(n >= 3)
          cs.bend = float((d2 << 7 | d1) - 8192) / 8192.f;
        break;
      default:
        break;
    }
  }

  void render(const Params& p, float* l, float* r, int frames) noexcept
  {
    if(!banks) // not prepared yet
    {
      std::fill_n(l, frames, 0.f);
      std::fill_n(r, frames, 0.f);
      return;
    }
    ScopedFlushDenormals ftz;
    follow(p);
    output.flushDenormals();
    int done = 0;
    while(done < frames)
    {
      if(tickLeft == 0)
      {
        control(p, kCtrl);
        tickLeft = kCtrl;
      }
      const int n = std::min(frames - done, tickLeft);
      std::fill_n(bufL.begin(), n, 0.f);
      std::fill_n(bufR.begin(), n, 0.f);
      for(int i = 0; i < kMaxVoices; i++)
        if(voices[std::size_t(i)].state != Voice::Free)
          renderVoice(i, n);
      for(int i = 0; i < n; i++)
      {
        float sl = bufL[std::size_t(i)], sr = bufR[std::size_t(i)];
        output.blockDc(sl, sr);
        float ol = sl * p.level, or_ = sr * p.level;
        if(!finite(ol) || !finite(or_))
        {
          panic();
          ol = or_ = 0.f;
        }
        output.limit(ol, or_);
        l[done + i] = ol;
        r[done + i] = or_;
      }
      done += n;
      tickLeft -= n;
    }
  }

  void panic() noexcept
  {
    for(int i = 0; i < kMaxVoices; i++)
      resetVoice(i);
    output.reset();
    monoStack.clear();
  }

  //! The newest sounding voice's partials, its first copy, for the editor
  [[nodiscard]] LiveSpectrum liveSpectrum() const noexcept
  {
    LiveSpectrum out;
    int newest = -1;
    for(int i = 0; i < kMaxVoices; i++)
    {
      const auto& v = voices[std::size_t(i)];
      if(v.state == Voice::Active
         && (newest < 0 || v.stamp > voices[std::size_t(newest)].stamp))
        newest = i;
    }
    if(newest < 0 || !banks)
      return out;
    const auto& v = voices[std::size_t(newest)];
    const auto& b = (*banks)[std::size_t(newest)];
    const int shown = std::min(v.harmonics, LiveSpectrum::kShown);
    out.count = shown;
    out.f0 = v.lastF0;
    out.cutoff = v.lastCutoff;
    out.resonance = v.lastResonance;
    out.vowel = v.lastVowel;
    for(int k = 0; k < shown; k++)
    {
      const auto s = std::size_t(k);
      out.hz[s] = float(b.omega[s] * fs / kTwoPiD);
      out.level[s] = std::hypot(b.aL[s], b.aR[s]);
    }
    return out;
  }

  std::array<Voice, kMaxVoices> voices{};
  //! The sines; on the heap, made in prepare(): 16 banks of 69 kB
  std::unique_ptr<std::array<Bank, kMaxVoices>> banks;

private:
  struct ChannelState
  {
    float bend{0.f};
    float pressure{0.f};
    float timbre{0.5f};
    bool sustain{false};
  };

  Voice& voice(int i) noexcept { return voices[std::size_t(i)]; }
  Bank& bank(int i) noexcept { return (*banks)[std::size_t(i)]; }

  //! What changes with the parameters, before a voice uses them
  void follow(const Params& p) noexcept
  {
    if(p.play != play)
    {
      play = p.play;
      monoStack.clear();
    }
    for(int s = 0; s < 2; s++)
      if(p.draw[std::size_t(s)] != drawnFrom[std::size_t(s)])
      {
        drawnFrom[std::size_t(s)] = p.draw[std::size_t(s)];
        decodeDraw(drawnFrom[std::size_t(s)], drawn[std::size_t(s)]);
        drawnGen++;
      }
  }

  // ---- voices -------------------------------------------------------------
  void resetVoice(int i) noexcept
  {
    voice(i) = Voice{};
    if(!banks)
      return;
    auto& b = bank(i);
    const std::uint32_t seed = 0x9E3779B9u * std::uint32_t(i + 1);
    // In place: a Bank{} assigned would be a 70 kB temporary on the stack
    static_assert(std::is_trivially_destructible_v<Bank>);
    std::construct_at(&b);
    b.rng = seed | 1u;
    for(int s = 0; s < kSlots; s++)
      b.noiseRng[std::size_t(s)] = (0x9E3779B9u * std::uint32_t(s + 1) ^ seed) | 1u;
  }

  //! The phase each sine starts a note at
  void startPhases(int i, const Params& p) noexcept
  {
    auto& v = voice(i);
    auto& b = bank(i);
    const int h = v.harmonics;
    for(int u = 0; u < v.copies; u++)
      for(int n = 1; n <= h; n++)
      {
        const auto s = std::size_t(u * h + n - 1);
        double ph = 0.;
        if(u > 0 || p.phase == PhaseMode::Random)
          ph = kTwoPiD * (0.5 + 0.5 * double(b.random()));
        else if(p.phase == PhaseMode::Spread)
          ph = std::fmod(std::numbers::pi * double(n) * double(n) / double(kHarmonics), kTwoPiD);
        // The rotators follow when their block wakes (resync)
        b.phase[s] = ph;
      }
    for(int s = kResoSlot; s < kSlots; s++)
      b.phase[std::size_t(s)] = 0.;
  }

  void startVoice(int i, int note, int ch, float vel, const Params& p, bool fresh) noexcept
  {
    auto& v = voice(i);
    if(fresh)
    {
      resetVoice(i);
      v.copies = p.unison;
      v.harmonics = p.unison <= 2 ? kHarmonics : (kCopySlots / p.unison) / kW * kW;
      bank(i).blocks = (v.copies * v.harmonics + kW - 1) / kW;
      startPhases(i, p);
      // Each partial's random place, for Transient and Shimmer
      auto& b = bank(i);
      for(int s = 0; s < kCopySlots; s++)
      {
        b.scatter[std::size_t(s)] = b.random();
        b.shRate[std::size_t(s)] = 0.6f + 0.5f * (b.random() + 1.f);
        b.shPhase[std::size_t(s)] = 0.5f + 0.5f * b.random();
        b.shFt[std::size_t(s)] = b.random();
        b.shAt[std::size_t(s)] = b.random();
        b.shF[std::size_t(s)] = b.shFt[std::size_t(s)];
        b.shA[std::size_t(s)] = b.shAt[std::size_t(s)];
      }
    }
    v.state = Voice::Active;
    v.note = note;
    v.channel = ch;
    v.velocity = vel;
    v.velGain = float(std::exp(-std::numbers::ln10 / 20. * 40. * p.velLevel * (1. - vel)));
    v.held = true;
    v.sustained = false;
    v.released = false;
    v.stamp = ++stamp;
    v.target = float(note);
    if(fresh || p.play == PlayMode::Poly || p.glide <= 0.f)
      v.pitch = note;
    v.age = 0.;
    v.pendingNote = -1;
    v.pendingSustained = false;
    v.fade = 1.f;
    v.spec.on();
    for(int k = 0; k < kLfos; k++)
      v.lfo[std::size_t(k)].start(
          p.lfos[std::size_t(k)].phase,
          0x9E3779B9u * std::uint32_t(1 + k + kLfos * i) + std::uint32_t(stamp));
    v.vibrato = 0.;
    // Every partial attacks again, from where it is
    v.envKey.fill(-1.f);
    {
      auto& b = bank(i);
      for(auto& a : b.atk)
        a = 1.f; // set to its step at the next control period
    }
    startStrum(i, p);
    if(tickLeft > 0)
      controlVoice(i, p, tick(p, tickLeft), fresh);
  }

  /*! Strum: when each sine starts its attack. Spread over the octaves of
   *  the partials the note can sound, from the fundamental up, or from the
   *  top down; every unison copy of a partial with it. Until then, its
   *  envelope does not move: a new note's partial stays silent, a played
   *  one where it is.
   */
  void startStrum(int i, const Params& p) noexcept
  {
    auto& v = voice(i);
    auto& b = bank(i);
    const int used = v.copies * v.harmonics;
    if(p.strum == 0.f)
    {
      std::fill_n(b.wait.begin(), used, 0.f);
      v.strumLeft = 0.f;
      return;
    }
    const double f0 = mtof(v.target + 12. * p.octave + 0.01 * p.tune);
    const int sounding = std::clamp(
        std::min(p.partials, int(double(band.hi) / std::max(f0, 1.))), 2, v.harmonics);
    const float octaves = std::log2(float(sounding));
    const float time = std::abs(p.strum);
    const bool up = p.strum > 0.f;
    const auto& tab = tables();
    for(int u = 0; u < v.copies; u++)
      for(int k = 0; k < v.harmonics; k++)
      {
        const float at = std::min(tab.log2n[std::size_t(k)] / octaves, 1.f);
        b.wait[std::size_t(u * v.harmonics + k)] = time * (up ? at : 1.f - at);
      }
    v.strumLeft = time;
  }

  void releaseVoice(Voice& v) noexcept
  {
    if(v.state != Voice::Active)
      return;
    v.released = true;
    v.spec.off();
  }

  void sustainOff(int ch) noexcept
  {
    channels[std::size_t(ch)].sustain = false;
    for(auto& v : voices)
    {
      if(v.state == Voice::Stealing && v.pendingChannel == ch && v.pendingSustained)
        v.pendingNote = -1;
      if(v.channel == ch && v.sustained)
      {
        v.sustained = false;
        if(!v.held)
          releaseVoice(v);
      }
    }
  }

  void allOff(int ch, bool silence) noexcept
  {
    channels[std::size_t(ch)].sustain = false;
    for(int i = 0; i < kMaxVoices; i++)
    {
      auto& v = voice(i);
      if(v.state == Voice::Stealing && v.pendingChannel == ch)
        v.pendingNote = -1;
      if(v.state == Voice::Free || v.channel != ch)
        continue;
      if(silence)
        resetVoice(i);
      else
      {
        v.held = v.sustained = false;
        releaseVoice(v);
      }
    }
    monoStack.removeChannel(ch);
  }

  void resetControllers(int ch) noexcept
  {
    auto& cs = channels[std::size_t(ch)];
    cs.bend = 0.f;
    cs.pressure = 0.f;
    cs.timbre = ChannelState{}.timbre;
    modWheel = 0.f;
    for(auto& v : voices)
      if(v.channel == ch)
      {
        v.pressure = 0.f;
        v.hasPressure = false;
      }
    sustainOff(ch);
  }

  void noteOn(int note, int ch, float vel, const Params& p) noexcept
  {
    if(p.play != PlayMode::Poly)
    {
      monoNoteOn(note, ch, vel, p);
      return;
    }
    for(int i = 0; i < kMaxVoices; i++)
    {
      auto& v = voice(i);
      if(v.state == Voice::Active && v.note == note && v.channel == ch)
      {
        startVoice(i, note, ch, vel, p, false);
        return;
      }
    }
    int freeIdx = -1, releasedIdx = -1, oldestIdx = -1, sounding = 0;
    for(int i = 0; i < kMaxVoices; i++)
    {
      auto& v = voice(i);
      if(v.state == Voice::Free)
      {
        if(freeIdx < 0)
          freeIdx = i;
        continue;
      }
      sounding++;
      if(v.state != Voice::Active)
        continue;
      if(!v.gate() && (releasedIdx < 0 || v.stamp < voice(releasedIdx).stamp))
        releasedIdx = i;
      if(oldestIdx < 0 || v.stamp < voice(oldestIdx).stamp)
        oldestIdx = i;
    }
    if(freeIdx >= 0 && sounding < p.voices)
    {
      startVoice(freeIdx, note, ch, vel, p, true);
      return;
    }
    int steal = releasedIdx >= 0 ? releasedIdx : oldestIdx;
    if(steal < 0)
    {
      for(int i = 0; i < kMaxVoices; i++)
        if(voice(i).state == Voice::Stealing
           && (steal < 0 || voice(i).stamp > voice(steal).stamp))
          steal = i;
      if(steal < 0)
        return;
    }
    auto& v = voice(steal);
    v.state = Voice::Stealing;
    v.pendingNote = note;
    v.pendingChannel = ch;
    v.pendingVelocity = vel;
    v.pendingSustained = false;
    v.stamp = ++stamp;
  }

  void noteOff(int note, int ch, const Params& p) noexcept
  {
    monoStack.remove(note, ch);
    const bool pedal = channels[std::size_t(ch)].sustain;
    for(auto& v : voices)
      if(v.state == Voice::Stealing && v.pendingNote == note && v.pendingChannel == ch)
      {
        if(pedal)
          v.pendingSustained = true;
        else
          v.pendingNote = -1;
      }
    if(p.play != PlayMode::Poly)
    {
      monoNoteOff(note, ch);
      return;
    }
    for(auto& v : voices)
    {
      if(v.state == Voice::Active && v.note == note && v.channel == ch && v.held)
      {
        v.held = false;
        if(pedal)
          v.sustained = true;
        else
          releaseVoice(v);
      }
    }
  }

  struct MonoStack
  {
    std::array<std::pair<int, int>, 16> notes{};
    int size{0};
    void clear() noexcept { size = 0; }
    void push(int n, int c) noexcept
    {
      remove(n, c);
      if(size == int(notes.size()))
      {
        std::copy(notes.begin() + 1, notes.end(), notes.begin());
        size--;
      }
      notes[std::size_t(size++)] = {n, c};
    }
    void remove(int n, int c) noexcept
    {
      for(int i = 0; i < size; i++)
        if(notes[std::size_t(i)] == std::pair{n, c})
        {
          std::copy(notes.begin() + i + 1, notes.begin() + size, notes.begin() + i);
          size--;
          return;
        }
    }
    void removeChannel(int c) noexcept
    {
      size = int(std::remove_if(notes.begin(), notes.begin() + size,
                                [c](const auto& e) { return e.second == c; })
                 - notes.begin());
    }
  } monoStack;

  void monoNoteOn(int note, int ch, float vel, const Params& p) noexcept
  {
    const bool wasHeld = monoStack.size > 0;
    monoStack.push(note, ch);
    for(int i = 1; i < kMaxVoices; i++)
      if(voice(i).state == Voice::Active && voice(i).held)
      {
        voice(i).held = false;
        releaseVoice(voice(i));
      }
    auto& v = voice(0);
    if(v.state == Voice::Free)
    {
      startVoice(0, note, ch, vel, p, true);
      return;
    }
    if(v.state == Voice::Stealing)
    {
      v.pendingNote = note;
      v.pendingChannel = ch;
      v.pendingVelocity = vel;
      v.pendingSustained = false;
      return;
    }
    if(p.play == PlayMode::Legato && wasHeld && v.state == Voice::Active)
    {
      v.note = note;
      v.channel = ch;
      v.target = float(note);
      if(p.glide <= 0.f)
        v.pitch = v.target;
      v.held = true;
      return;
    }
    startVoice(0, note, ch, vel, p, false);
  }

  void monoNoteOff(int note, int ch) noexcept
  {
    synthimi::monoNoteOff(
        voices, monoStack, channels[std::size_t(ch)].sustain, note, ch,
        [this](Voice& v) { releaseVoice(v); });
  }

  // ---- control rate -------------------------------------------------------
  struct Tick
  {
    int n;
    double dt;
    Adsr::Rates spec;
    double glide;
    float slew;
    float fade;
  };

  [[nodiscard]] Tick tick(const Params& p, int n) const noexcept
  {
    const double dt = double(n) / fs;
    return {
        n,
        dt,
        Adsr::Rates::make(p.sA, p.sD, p.sS, p.sR, n, fs),
        p.glide > 0.f && p.play != PlayMode::Poly
            ? 1. - std::exp(-dt / (double(p.glide) / 3.))
            : 0.,
        float(1. - std::exp(-dt / kLfoSlew)),
        float(n / (0.005 * fs))};
  }

  void control(const Params& p, int n) noexcept
  {
    counter++;
    const Tick t = tick(p, n);
    for(int i = 0; i < kMaxVoices; i++)
    {
      auto& v = voice(i);
      if(v.state == Voice::Stealing && v.fade <= 0.f)
      {
        const int pn = v.pendingNote, pc = v.pendingChannel;
        const float pv = v.pendingVelocity;
        const bool sustained = v.pendingSustained;
        if(pn >= 0)
        {
          startVoice(i, pn, pc, pv, p, true);
          if(sustained)
          {
            v.held = false;
            v.sustained = true;
          }
        }
        else
          resetVoice(i);
      }
      if(v.state != Voice::Free)
        controlVoice(i, p, t, true);
    }
  }

  //! A source's spectrum for a voice, `t` seconds into its note
  void readSource(int s, const Params& p, float framePos, double t, float lf0, Spec& out) noexcept
  {
    const auto& sp = p.src[std::size_t(s)];
    switch(sp.bank)
    {
      case SourceId::Draw:
        out.amp = drawn[std::size_t(s)];
        out.loct.fill(0.f);
        out.kappa.fill(0.f);
        out.inharmonic = false;
        out.noisy = false;
        return;
      case SourceId::Sample:
        if(const Analysis* an = analysis[std::size_t(s)]; an && an->frames > 0)
        {
          const float pos = scanned(framePos, p.scan, t, an->duration(), p.scanLoop);
          read(*an, pos, p.pitchKeep, p.formantKeep, lf0, out);
          return;
        }
        // Until a file is analysed: a saw
        read(builtinBanks()[std::size_t(SourceId::SineSaw)], 1.f, out);
        return;
      default: {
        const float pos = scanned(framePos, p.scan, t, 1., p.scanLoop);
        read(builtinBanks()[std::size_t(sp.bank)], pos, out);
        return;
      }
    }
  }

  void controlVoice(int i, const Params& p, const Tick& t, bool advanceGlide) noexcept
  {
    auto& v = voice(i);
    auto& b = bank(i);
    const auto& cs = channels[std::size_t(v.channel)];
    const float nf = float(t.n);
    v.age += t.dt;
    advancePhases(b);

    if(advanceGlide)
    {
      if(t.glide > 0.)
      {
        v.pitch += (v.target - v.pitch) * t.glide;
        if(std::abs(v.target - v.pitch) < 1e-4)
          v.pitch = v.target;
      }
      else
        v.pitch = v.target;
    }
    v.spec.advance(t.spec);
    const bool steal = v.state == Voice::Stealing;
    if(steal)
      v.fade = std::max(0.f, v.fade - t.fade);

    // The LFOs: each still for its Delay, then rising over half of it
    ModAmounts mod;
    for(int k = 0; k < kLfos; k++)
    {
      const auto ki = std::size_t(k);
      const auto& lp = p.lfos[ki];
      if(lp.target == ModTarget::Off || lp.depth <= 0.f || v.age < lp.delay)
        continue;
      const float fadeIn
          = lp.delay > 0.f ? std::min(1.f, float((v.age - lp.delay) / (0.5 * lp.delay))) : 1.f;
      const float raw = v.lfo[ki].tick(lp.shape, t.dt / double(lp.period));
      float& out = v.lfoOut[ki];
      out = v.primed ? out + (raw - out) * t.slew : raw;
      mod.add(lp.target, lp.depth * fadeIn, out);
    }
    float wheel = 0.f;
    if(modWheel > 0.f)
    {
      v.vibrato += 5. * t.dt;
      v.vibrato -= std::floor(v.vibrato);
      wheel = 0.5f * modWheel * std::sin(2.f * kPi * float(v.vibrato));
    }
    const float pressure = v.hasPressure ? v.pressure : cs.pressure;
    mod.expression(p.pressureTo, pressure, 1.f);
    mod.expression(p.cc74To, 2.f * (cs.timbre - 0.5f), 0.5f);

    // ---- the voice's scalars ----
    const float semis = float(v.pitch) + 12.f * p.octave + 0.01f * p.tune
                        + cs.bend * p.bendRange + mod.pitch + wheel;
    const double f0d = mtof(std::clamp(semis, -24.f, 140.f));
    const float f0 = float(f0d);
    const float lf0 = std::log2(f0);
    // The fundamental's step per sample: every sine's is a multiple of it, in
    // double, so that the harmonics of a harmonic spectrum are exact
    // multiples and their phases keep their relation however long they turn
    const double omega0 = kTwoPiD * f0d / fs;
    v.lastF0 = f0;
    const float specEnv = v.spec.value;
    const float morph = std::clamp(p.morph + p.envMorph * specEnv + mod.morph, 0.f, 1.f);
    const float warp = std::clamp(p.warp + mod.warp, -1.f, 1.f);
    const float tilt = std::clamp(p.tilt + mod.tilt, -24.f, 24.f);
    const float width = std::clamp(p.width + mod.width, 0.f, 1.f);
    const float noiseAmt = std::clamp(p.noise + mod.noise, 0.f, 1.f);
    const float shimmer = std::clamp(p.shimmer + mod.shimmer, 0.f, 1.f);
    const float harmonize = std::clamp(p.harmonize + mod.harmonize, 0.f, 1.f);
    const float B = float(synthimi::inharmonicity(p.stiffness, f0));
    const float cutSemis = 12.f * std::log2(p.cutoff) + p.keyTrack * (float(v.pitch) - 60.f)
                           + p.velCutoff * (v.velocity - 1.f) + p.envCutoff * specEnv
                           + mod.cutoff;
    const float cutoffHz = std::clamp(std::exp2(cutSemis / 12.f), 10.f, 24000.f);
    const float resonance = std::clamp(p.resonance + mod.resonance, 0.f, 1.f);
    const auto filter = shaping::Filter::make(p.filter, cutoffHz, resonance, p.slope);
    v.lastCutoff = cutoffHz;
    v.lastResonance = resonance;
    v.lastVowel = std::clamp(p.vowel + mod.vowel, 0.f, 1.f);
    const auto formant = shaping::Formant::make(
        std::clamp(p.vowel + mod.vowel, 0.f, 1.f), p.formantShift, p.formant);
    const float common = kPerVoice * v.velGain * v.fade * mod.level / std::sqrt(float(v.copies));

    // ---- the sources and the per-harmonic stage, if what they depend on moved ----
    const float fa = std::clamp(p.src[0].frame + mod.frame[0], 0.f, 1.f);
    const float fb = std::clamp(p.src[1].frame + mod.frame[1], 0.f, 1.f);
    const float vowelNow = std::clamp(p.vowel + mod.vowel, 0.f, 1.f);
    const float trAmt = p.transient * v.velocity;
    const float trTime = std::max(p.transientTime, 0.002f);
    const float trNow = trAmt > 0.f ? float(std::exp(-v.age / trTime)) : 0.f;
    const bool transient = trNow > 1e-3f;
    HarmonicKey key;
    key.lf0 = lf0;
    key.morph = morph;
    key.frameA = fa;
    key.frameB = fb;
    key.scanAge = p.scan > 0.f ? float(v.age) : 0.f;
    key.keep = p.pitchKeep;
    key.formantKeep = p.formantKeep;
    key.parity = p.parity;
    key.tilt = tilt;
    key.warp = warp;
    key.harmonize = harmonize;
    key.chord = int(p.chord);
    key.stiffness = p.stiffness;
    key.cutoff = cutoffHz;
    key.resonance = resonance;
    key.slope = p.slope;
    key.vowel = vowelNow;
    key.shift = p.formantShift;
    key.formant = p.formant;
    key.noise = noiseAmt;
    key.transient = transient ? trNow : 0.f;
    key.bankA = morph < 1.f ? int(p.src[0].bank) : -1;
    key.bankB = morph > 0.f ? int(p.src[1].bank) : -1;
    key.partials = p.partials;
    key.filter = int(p.filter);
    key.harmonics = v.harmonics;
    key.scanLoop = int(p.scanLoop);
    key.drawn = drawnGen;
    key.analysis = analysisGen;
    const bool recompute = !v.primed || key != b.key;
    b.key = key;
    const auto& tab = tables();
    const int H = v.harmonics;
    const float warpExp = 1.f + 0.5f * warp;
    if(recompute)
    {
    // ---- the sources, morphed ----
    {
      if(morph < 1.f)
        readSource(0, p, fa, v.age, lf0, specA);
      if(morph > 0.f)
        readSource(1, p, fb, v.age, lf0, specB);
      if(morph > 0.f && morph < 1.f)
      {
        for(int n = 0; n < kHarmonics; n++)
        {
          const auto k = std::size_t(n);
          mix.amp[k] = specA.amp[k] + morph * (specB.amp[k] - specA.amp[k]);
          mix.loct[k] = specA.loct[k] + morph * (specB.loct[k] - specA.loct[k]);
          mix.kappa[k] = blendNoise(
              specA.amp[k], specA.kappa[k], specB.amp[k], specB.kappa[k], morph);
        }
        mix.inharmonic = specA.inharmonic || specB.inharmonic;
        mix.noisy = specA.noisy || specB.noisy;
      }
    }
    const Spec& sp = morph <= 0.f ? specA : morph >= 1.f ? specB : mix;

    // ---- per harmonic, eight at a time ----
    const float edge = std::max(1.f, 0.1f * float(p.partials));
    const float evenGain = std::clamp(1.f + p.parity, 0.f, 1.f);
    const float oddGain = std::clamp(1.f - p.parity, 0.f, 1.f);
    const float bTerm = std::log2(1.f + B);
    const float tiltK = tilt / shaping::kDbPerOct;
    const float limit = std::log2(band.hi);
    const float bandFrom = std::log2(band.lo);
    const float lowFrom = std::log2(20.f);
    //! Every partial exactly at n f0: no octave offset to compute
    b.harmonic = !sp.inharmonic && warpExp == 1.f && !(B > 0.f) && !(harmonize > 0.f);
    const bool sameHarmonizer = b.harmAmount == harmonize && b.harmChord == p.chord;
    const auto harmonizer = harmonize > 0.f ? shaping::Harmonizer::make(p.chord, harmonize)
                                            : shaping::Harmonizer{};
    b.anyNoise = noiseAmt > 0.f || transient || sp.noisy;
    const bool harmonic = b.harmonic;
    const bool anyNoise = b.anyNoise;
    const float trBoost = 12.f / shaping::kDbPerOct * trAmt * trNow;
    int top = 0; // the highest harmonic that sounds
    float relSum = 0.f;
    for(int n0 = 0; n0 < H; n0 += kW)
    {
      const vf nv = kfr::read<kW, true>(tab.n.data() + n0);
      const vf ln = kfr::read<kW, true>(tab.log2n.data() + n0);
      // Octaves away from n f0: Warp, Stiffness, the source's own
      vf rel = vf(0.f);
      if(!harmonic)
      {
        rel = kfr::read<kW>(sp.loct.data() + n0);
        if(warpExp != 1.f)
          rel += (warpExp - 1.f) * ln;
        if(B > 0.f)
          rel += 0.5f * (kfr::log2(1.f + B * nv * nv) - bTerm);
        if(harmonize > 0.f)
        {
          const vf was = kfr::read<kW, true>(b.harmIn.data() + n0);
          if(sameHarmonizer && kfr::hmax(kfr::abs(rel - was)) == 0.f)
            rel += kfr::read<kW, true>(b.harmOff.data() + n0);
          else
          {
            const vf off = harmonizer.offset(ln + rel);
            kfr::write<true>(b.harmIn.data() + n0, rel);
            kfr::write<true>(b.harmOff.data() + n0, off);
            rel += off;
          }
        }
      }
      kfr::write<true>(b.relH.data() + n0, rel);
      relSum += kfr::hadd(rel * nv);
      kfr::write<true>(b.ratioH.data() + n0, harmonic ? nv : nv * shaping::exp2c(rel));
      const vf lf = lf0 + ln + rel;
      kfr::write<true>(b.lfH.data() + n0, lf);
      // Every frequency, sounding or not, for the phases; the levels only
      // under the band limit: a block wholly above it is silent
      if(kfr::hmin(lf) > limit)
      {
        kfr::write<true>(b.tgtH.data() + n0, vf(0.f));
        kfr::write<true>(b.bandH.data() + n0, vf(0.f));
        continue;
      }
      vf g = kfr::read<kW>(sp.amp.data() + n0);
      // Partials, then the edge above it
      if(n0 + kW > p.partials)
        g *= kfr::min(kfr::max(1.f - (nv - float(p.partials)) / edge, vf(0.f)), vf(1.f));
      // Parity: odd and even numbers
      if(evenGain != 1.f || oddGain != 1.f)
        g *= kfr::select(kfr::read<kW, true>(tab.odd.data() + n0) > 0.5f, vf(oddGain), vf(evenGain));
      if(tiltK != 0.f)
        g *= shaping::exp2c(tiltK * (ln + rel));
      if(filter.mode != FilterMode::Off)
        g *= filter.gain(lf);
      if(formant.depth > 0.f)
        g *= formant.gain(lf);
      if(transient)
        g *= shaping::exp2c(trBoost * kfr::read<kW, true>(tab.octs.data() + n0));
      kfr::write<true>(b.tgtH.data() + n0, g);
      // The band limit apart: it applies after Blur, so that nothing lingers
      // above it
      vf bg = vf(1.f);
      if(kfr::hmax(lf) > bandFrom || kfr::hmin(lf) < lowFrom)
        bg = band.gain(shaping::exp2c(lf));
      kfr::write<true>(b.bandH.data() + n0, bg);
      // Noisiness: Noise, more on the upper partials; the source's own;
      // the transient's
      if(anyNoise)
      {
        const vf high = kfr::read<kW, true>(tab.high.data() + n0);
        vf kap = kfr::read<kW>(sp.kappa.data() + n0) + (noiseAmt + trAmt * trNow) * high;
        kap = kfr::min(kfr::max(kap, vf(0.f)), vf(1.f));
        kfr::write<true>(b.steadyH.data() + n0, kfr::sqrt(1.f - kap));
        kfr::write<true>(b.noisyH.data() + n0, kfr::sqrt(2.f * kap) * noiseNorm);
      }
      const vf heard = g * bg;
      if(kfr::hmax(heard) > kSilent)
        for(int k = kW - 1; k >= 0; k--)
          if(heard[std::size_t(k)] > kSilent)
          {
            top = n0 + k + 1;
            break;
          }
    }
    b.top = top;
    b.relSum = relSum;
    b.harmAmount = harmonize > 0.f ? harmonize : -1.f;
    b.harmChord = p.chord;
    }

    // ---- the envelopes' rates, when their times or the partials moved ----
    {
      // With a tilt, the rates depend on each partial's octave above f0:
      // b.relSum moves when any of them does (Warp, Stiffness, the source)
      const bool tilted = p.attackTilt != 0.f || p.decayTilt != 0.f;
      const std::array<float, 7> key{
          p.aA, p.aD, p.aR, p.attackTilt, p.decayTilt, nf, tilted ? b.relSum : 0.f};
      if(key != v.envKey)
      {
        v.envKey = key;
        envelopeRates(i, p, nf);
      }
    }

    // ---- where each sine is, when the stereo moved ----
    const int copies = v.copies;
    if(b.panMode != p.stereo || b.panWidth != width)
    {
      b.panMode = p.stereo;
      b.panWidth = width;
      panning(b, v, p.stereo, width);
    }

    // ---- per sine ----
    const float blurTime = std::max(float(kMinBlur), p.blur);
    const float blurC = float(1. - std::exp(-double(nf) / (double(blurTime) * fs)));
    const bool noisy = b.anyNoise;
    const int top = b.top;
    const float shimRate = float(t.dt);
    const float sustain = p.aS;
    const bool released = v.released;
    const bool jump = !v.primed;
    const float invN = 1.f / nf;
    const float detune = p.detune;
    const bool moves = shimmer > 0.f || transient;
    const bool strumming = v.strumLeft > 0.f && !released;
    const float waited = float(t.dt);
    v.strumLeft = std::max(0.f, v.strumLeft - waited);
    //! Each sine's frequency is n f0 exactly
    const bool exact = b.harmonic && copies == 1 && !moves;
    for(int u = 0; u < copies; u++)
    {
      const float place = copies == 1 ? 0.f : -1.f + 2.f * float(u) / float(copies - 1);
      const float detOct = place * 0.5f * detune / 1200.f;
      for(int n0 = 0; n0 < H; n0 += kW)
      {
        const int s0 = u * H + n0;
        const int blk = s0 / kW;

        // The frequency: n f0, 2^rel away. rel: the harmonic's, the copy's
        // detune, and for each sine its shimmer and its transient scatter.
        vf ratio = kfr::read<kW, true>(b.ratioH.data() + n0);
        if(!exact)
        {
          vf own = vf(detOct);
          if(moves)
          {
            if(shimmer > 0.f)
              stepShimmer(b, s0, shimRate);
            const vf shF = kfr::read<kW, true>(b.shF.data() + s0);
            const vf scat = kfr::read<kW, true>(b.scatter.data() + s0);
            own += (shimmer * 30.f * shF + trAmt * trNow * 50.f * scat)
                   * kfr::read<kW, true>(tab.sqrt16.data() + n0) * (1.f / 1200.f);
          }
          // A few tens of cents at most
          ratio *= shaping::exp2Small(own);
        }
        using vd = kfr::vec<double, kW / 2>;
        const vd pi = vd(std::numbers::pi);
        const vd wlo = kfr::min(omega0 * kfr::cast<double>(kfr::low(ratio)), pi);
        const vd whi = kfr::min(omega0 * kfr::cast<double>(kfr::high(ratio)), pi);
        const vf omega = kfr::concat(kfr::cast<float>(wlo), kfr::cast<float>(whi));
        const vf old = kfr::read<kW, true>(b.omegaF.data() + s0);
        if(jump || kfr::hmax(kfr::abs(omega - old)) != 0.f)
        {
          kfr::write<true>(b.omegaF.data() + s0, omega);
          kfr::write<true>(b.omega.data() + s0, wlo);
          kfr::write<true>(b.omega.data() + s0 + kW / 2, whi);
          // The rotation, where it turns: a silent block gets it when it
          // wakes (resync). While it moves, in float: the next resync
          // takes back what that drifts; once it stops, in double.
          if(b.live[std::size_t(blk)])
            fastRotation(b, s0);
          b.precise[std::size_t(blk)] = false;
        }
        else if(!b.precise[std::size_t(blk)] && b.live[std::size_t(blk)])
        {
          rotation(b, s0);
          b.precise[std::size_t(blk)] = true;
        }

        // The level: the target, blurred
        vf tgt = kfr::read<kW, true>(b.tgtH.data() + n0);
        if(shimmer > 0.f)
          tgt *= shaping::exp2Small(shimmer * 0.5f * kfr::read<kW, true>(b.shA.data() + s0));
        vf bl = kfr::read<kW, true>(b.blur.data() + s0);
        bl = jump ? tgt : bl + (tgt - bl) * blurC;
        kfr::write<true>(b.blur.data() + s0, bl);
        // Under the highest target, or still fading out of one: Blur, and
        // kMinBlur, apply to a partial going as to one coming
        const bool audible = n0 < top || kfr::hmax(bl) > kSilent;

        // The envelope
        vf e = kfr::read<kW, true>(b.env.data() + s0);
        vf atk = kfr::read<kW, true>(b.atk.data() + s0);
        if(released)
        {
          e *= kfr::read<kW, true>(b.rmul.data() + s0);
          atk = vf(0.f);
        }
        else
        {
          const vf up = kfr::min(e + atk, vf(1.f));
          const vf down
              = sustain + (e - sustain) * kfr::read<kW, true>(b.dmul.data() + s0);
          vf next = kfr::select(atk > 0.f, up, down);
          vf nextAtk = kfr::select(up >= 1.f, vf(0.f), atk);
          if(strumming)
          {
            // Strum: a sine still waiting keeps its envelope as it is
            const vf w = kfr::read<kW, true>(b.wait.data() + s0);
            const auto waiting = w > 0.f;
            next = kfr::select(waiting, e, next);
            nextAtk = kfr::select(waiting, atk, nextAtk);
            kfr::write<true>(b.wait.data() + s0, kfr::max(w - waited, vf(0.f)));
          }
          e = next;
          atk = nextAtk;
        }
        kfr::write<true>(b.env.data() + s0, e);
        kfr::write<true>(b.atk.data() + s0, atk);

        vf tL = vf(0.f), tR = vf(0.f);
        if(audible)
        {
          vf amp = bl * kfr::read<kW, true>(b.bandH.data() + n0) * e * common;
          // Noise: sqrt(1 - k) + sqrt(2 k) z, z narrowband of variance 1/2
          if(noisy)
          {
            vf z = kfr::read<kW, true>(b.noise.data() + s0);
            using vu = kfr::vec<std::uint32_t, kW>;
            vu x = kfr::read<kW, true>(b.noiseRng.data() + s0);
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            kfr::write<true>(b.noiseRng.data() + s0, x);
            // Under 2^24: exact as a signed integer, whose conversion is native
            const vf white
                = kfr::cast<float>(kfr::bitcast<std::int32_t>(x >> 8)) * (1.f / 8388608.f) - 1.f;
            z += (white - z) * noisePole;
            kfr::write<true>(b.noise.data() + s0, z);
            amp *= kfr::read<kW, true>(b.steadyH.data() + n0)
                   + kfr::read<kW, true>(b.noisyH.data() + n0) * z;
          }
          tL = amp * kfr::read<kW, true>(b.panL.data() + s0);
          tR = amp * kfr::read<kW, true>(b.panR.data() + s0);
        }
        vf aL = kfr::read<kW, true>(b.aL.data() + s0);
        vf aR = kfr::read<kW, true>(b.aR.data() + s0);
        if(jump)
        {
          // A new voice starts at its first period's levels' ramp from 0
          aL = vf(0.f);
          aR = vf(0.f);
          kfr::write<true>(b.aL.data() + s0, aL);
          kfr::write<true>(b.aR.data() + s0, aR);
        }
        kfr::write<true>(b.sL.data() + s0, (tL - aL) * invN);
        kfr::write<true>(b.sR.data() + s0, (tR - aR) * invN);
        const bool live
            = kfr::hmax(kfr::max(kfr::abs(tL) + kfr::abs(tR), kfr::abs(aL) + kfr::abs(aR)))
              > kSilent;
        if(live && !b.live[std::size_t(blk)])
          resync(b, s0);
        b.live[std::size_t(blk)] = live;
      }
    }

    // ---- the resonance's sine ----
    {
      const bool sings = (p.filter == FilterMode::LowPass || p.filter == FilterMode::HighPass
                          || p.filter == FilterMode::BandPass)
                         && resonance > 0.75f;
      const float q = sings ? (resonance - 0.75f) / 0.25f : 0.f;
      const float fr = std::min(cutoffHz, band.hi * 0.95f);
      const float amp = 0.25f * q * q * b.env[0] * common * std::sqrt(float(v.copies));
      const auto s = std::size_t(kResoSlot);
      const float omega = std::min(float(kTwoPiD * fr / fs), float(std::numbers::pi));
      if(omega != b.omegaF[s] || jump)
      {
        b.omegaF[s] = omega;
        b.omega[s] = omega;
        rotation(b, kResoSlot);
      }
      const float t0 = amp * 0.70710678f;
      if(jump)
        b.aL[s] = b.aR[s] = 0.f;
      b.sL[s] = (t0 - b.aL[s]) * invN;
      b.sR[s] = (t0 - b.aR[s]) * invN;
      const bool live = t0 > kSilent || b.aL[s] > kSilent;
      if(live && !b.live[std::size_t(kResoSlot / kW)])
        resync(b, kResoSlot);
      b.live[std::size_t(kResoSlot / kW)] = live;
    }

    // ---- the rotators back on the unit circle, and a few on their phase ----
    for(int blk = 0; blk < b.blocks; blk++)
      if(b.live[std::size_t(blk)])
        renormalise(b, blk * kW);
    {
      const int all = b.blocks + 1;
      for(int k = 0; k < 2; k++)
      {
        int blk = int((counter * 2 + std::uint64_t(k)) % std::uint64_t(all));
        if(blk == b.blocks)
          blk = kResoSlot / kW;
        if(b.live[std::size_t(blk)])
          resync(b, blk * kW);
      }
    }

    v.primed = true;

    // ---- the end of the note ----
    if(!steal && released)
    {
      float loudest = 0.f;
      for(int s = 0; s < b.blocks * kW; s++)
        loudest = std::max(loudest, b.env[std::size_t(s)]);
      if(loudest < 1e-4f && !v.gate())
        resetVoice(i);
    }
  }

  //! Each sine's attack step and decay and release factors, for times scaled
  //! by its frequency over the fundamental: (f / f0)^(1.5 tilt)
  void envelopeRates(int i, const Params& p, float nf) noexcept
  {
    auto& v = voice(i);
    auto& b = bank(i);
    const int H = v.harmonics;
    const float lf0 = std::log2(std::max(v.lastF0, 1.f));
    const float a = float(std::max(double(p.aA), synthimi::kMinAttack));
    const float d = std::max(p.aD, 1e-4f), r = std::max(p.aR, 1e-4f);
    const float ta = 1.5f * p.attackTilt, td = -1.5f * p.decayTilt;
    const float fsf = float(fs);
    for(int u = 0; u < v.copies; u++)
      for(int n0 = 0; n0 < H; n0 += kW)
      {
        const int s0 = u * H + n0;
        // How many octaves above the fundamental, from a quarter of it to
        // six octaves up
        const vf oct = kfr::min(
            kfr::max(kfr::read<kW>(b.lfH.data() + n0) - lf0, vf(-2.f)), vf(6.f));
        const vf at = kfr::max(a * shaping::exp2c(ta * oct), vf(float(synthimi::kMinAttack)));
        const vf dt = d * shaping::exp2c(td * oct);
        const vf rt = r * shaping::exp2c(td * oct);
        const vf atkStep = nf / (at * fsf);
        const vf atk = kfr::read<kW, true>(b.atk.data() + s0);
        // Only the partials still attacking get the new step
        kfr::write<true>(b.atk.data() + s0, kfr::select(atk > 0.f, atkStep, vf(0.f)));
        kfr::write<true>(b.dmul.data() + s0, kfr::exp(-4.6f * nf / (dt * fsf)));
        kfr::write<true>(b.rmul.data() + s0, kfr::exp(-4.6f * nf / (rt * fsf)));
      }
  }

  //! What every control period reads per harmonic: n, log2 n, and what
  //! derives from it
  struct Tables
  {
    alignas(64) std::array<float, kHarmonics> n{}, log2n{}, odd{}, sqrt16{}, octs{}, high{};
  };
  static const Tables& tables()
  {
    static const Tables t = [] {
      Tables t;
      for(int k = 0; k < kHarmonics; k++)
      {
        const auto i = std::size_t(k);
        const double n = k + 1;
        t.n[i] = float(n);
        t.log2n[i] = float(std::log2(n));
        t.odd[i] = (k + 1) % 2 ? 1.f : 0.f;
        t.sqrt16[i] = float(std::sqrt(n) / 16.);
        t.octs[i] = float(std::min(1., std::log2(n) / 8.));
        t.high[i] = float(0.3 + 0.7 * std::min(1., std::log2(n) / 6.));
      }
      return t;
    }();
    return t;
  }

  //! Each sine's place, -1 left to 1 right, as equal-power gains
  static void panning(Bank& b, const Voice& v, StereoMode mode, float width) noexcept
  {
    const int H = v.harmonics;
    for(int u = 0; u < v.copies; u++)
    {
      const float place = v.copies == 1 ? 0.f : -1.f + 2.f * float(u) / float(v.copies - 1);
      for(int k = 0; k < H; k++)
      {
        const auto s = std::size_t(u * H + k);
        const int n = k + 1;
        const float side = n % 2 ? -1.f : 1.f;
        float x = 0.f;
        switch(mode)
        {
          default:
          case StereoMode::OddEven:
            x = n == 1 ? 0.f : side;
            break;
          case StereoMode::Random:
            x = b.scatter[s];
            break;
          case StereoMode::Rising:
            x = side * std::min(std::log2(float(n)) * 0.2f, 1.f);
            break;
          case StereoMode::Unison:
            x = place;
            break;
        }
        const float ang = 0.25f * kPi * (1.f + width * x);
        b.panL[s] = std::cos(ang);
        b.panR[s] = std::sin(ang);
      }
    }
  }

  //! Shimmer's random walk: each sine heads for a new random place a few
  //! times a second, smoothly
  static void stepShimmer(Bank& b, int s0, float dt) noexcept
  {
    const vf rate = kfr::read<kW, true>(b.shRate.data() + s0);
    vf ph = kfr::read<kW, true>(b.shPhase.data() + s0) + rate * dt;
    if(kfr::hmax(ph) >= 1.f)
      for(int k = 0; k < kW; k++)
        if(ph[std::size_t(k)] >= 1.f)
        {
          const auto s = std::size_t(s0 + k);
          ph[std::size_t(k)] -= 1.f;
          b.shFt[s] = b.random();
          b.shAt[s] = b.random();
        }
    kfr::write<true>(b.shPhase.data() + s0, ph);
    const vf c = kfr::min(4.f * rate * dt, vf(1.f));
    const vf f = kfr::read<kW, true>(b.shF.data() + s0);
    const vf a = kfr::read<kW, true>(b.shA.data() + s0);
    kfr::write<true>(b.shF.data() + s0, f + (kfr::read<kW, true>(b.shFt.data() + s0) - f) * c);
    kfr::write<true>(b.shA.data() + s0, a + (kfr::read<kW, true>(b.shAt.data() + s0) - a) * c);
  }


  //! A block of rotators set to their exact phase, and their rotation to
  //! their frequency
  static void resync(Bank& b, int s0) noexcept
  {
    using vd = kfr::vec<double, kW / 2>;
    for(int h = 0; h < kW; h += kW / 2)
    {
      const vd ph = kfr::read<kW / 2, true>(b.phase.data() + s0 + h);
      kfr::write<true>(b.zr.data() + s0 + h, kfr::cast<float>(kfr::cos(ph)));
      kfr::write<true>(b.zi.data() + s0 + h, kfr::cast<float>(kfr::sin(ph)));
    }
    rotation(b, s0);
    b.precise[std::size_t(s0 / kW)] = true;
  }

  /*! A block's rotations, from its exact steps: in double, then rounded. The
   *  float rotation turns by a slightly different angle than the step; that
   *  difference is kept, and taken back each period (advancePhases), so that
   *  the rotators follow their exact phases between resyncs instead of
   *  drifting from them and jumping back.
   */
  //! A block's rotations in float, for a step that will move again soon:
  //! their drift unknown, left to the resyncs
  static void fastRotation(Bank& b, int s0) noexcept
  {
    const vf w = kfr::read<kW, true>(b.omegaF.data() + s0);
    kfr::write<true>(b.wr.data() + s0, kfr::cos(w));
    kfr::write<true>(b.wi.data() + s0, kfr::sin(w));
    kfr::write<true>(b.drift.data() + s0, vf(0.f));
  }

  static void rotation(Bank& b, int s0) noexcept
  {
    using vd = kfr::vec<double, kW / 2>;
    for(int h = 0; h < kW; h += kW / 2)
    {
      const int s = s0 + h;
      const vd w = kfr::read<kW / 2, true>(b.omega.data() + s);
      const vd c = kfr::cos(w), sn = kfr::sin(w);
      const auto cr = kfr::cast<float>(c), ci = kfr::cast<float>(sn);
      kfr::write<true>(b.wr.data() + s, cr);
      kfr::write<true>(b.wi.data() + s, ci);
      // sin(angle of the rounded rotation - the step), the angles both small
      const vd drift = kfr::cast<double>(ci) * c - kfr::cast<double>(cr) * sn;
      kfr::write<true>(b.drift.data() + s, kfr::cast<float>(drift));
    }
  }

  //! A block of rotators back on the unit circle: one Newton step
  static void renormalise(Bank& b, int s0) noexcept
  {
    const vf zr = kfr::read<kW, true>(b.zr.data() + s0);
    const vf zi = kfr::read<kW, true>(b.zi.data() + s0);
    const vf g = 1.5f - 0.5f * (zr * zr + zi * zi);
    kfr::write<true>(b.zr.data() + s0, zr * g);
    kfr::write<true>(b.zi.data() + s0, zi * g);
  }

  // ---- audio rate ---------------------------------------------------------
  void renderVoice(int i, int n) noexcept
  {
    auto& b = bank(i);
    alignas(32) std::array<vf, kCtrl> accL, accR;
    for(int k = 0; k < n; k++)
    {
      accL[std::size_t(k)] = vf(0.f);
      accR[std::size_t(k)] = vf(0.f);
    }
    // Two blocks at a time: each one's rotation waits for its last sample,
    // the other's goes on meanwhile
    auto run2 = [&](int ba, int bb) {
      const int s0 = ba * kW, s1 = bb * kW;
      vf zr0 = kfr::read<kW, true>(b.zr.data() + s0);
      vf zi0 = kfr::read<kW, true>(b.zi.data() + s0);
      vf zr1 = kfr::read<kW, true>(b.zr.data() + s1);
      vf zi1 = kfr::read<kW, true>(b.zi.data() + s1);
      vf aL0 = kfr::read<kW, true>(b.aL.data() + s0);
      vf aR0 = kfr::read<kW, true>(b.aR.data() + s0);
      vf aL1 = kfr::read<kW, true>(b.aL.data() + s1);
      vf aR1 = kfr::read<kW, true>(b.aR.data() + s1);
      const vf wr0 = kfr::read<kW, true>(b.wr.data() + s0);
      const vf wi0 = kfr::read<kW, true>(b.wi.data() + s0);
      const vf wr1 = kfr::read<kW, true>(b.wr.data() + s1);
      const vf wi1 = kfr::read<kW, true>(b.wi.data() + s1);
      const vf sL0 = kfr::read<kW, true>(b.sL.data() + s0);
      const vf sR0 = kfr::read<kW, true>(b.sR.data() + s0);
      const vf sL1 = kfr::read<kW, true>(b.sL.data() + s1);
      const vf sR1 = kfr::read<kW, true>(b.sR.data() + s1);
      for(int k = 0; k < n; k++)
      {
        accL[std::size_t(k)] += zi0 * aL0 + zi1 * aL1;
        accR[std::size_t(k)] += zi0 * aR0 + zi1 * aR1;
        const vf nr0 = zr0 * wr0 - zi0 * wi0;
        const vf nr1 = zr1 * wr1 - zi1 * wi1;
        zi0 = zr0 * wi0 + zi0 * wr0;
        zi1 = zr1 * wi1 + zi1 * wr1;
        zr0 = nr0;
        zr1 = nr1;
        aL0 += sL0;
        aR0 += sR0;
        aL1 += sL1;
        aR1 += sR1;
      }
      kfr::write<true>(b.zr.data() + s0, zr0);
      kfr::write<true>(b.zi.data() + s0, zi0);
      kfr::write<true>(b.zr.data() + s1, zr1);
      kfr::write<true>(b.zi.data() + s1, zi1);
      kfr::write<true>(b.aL.data() + s0, aL0);
      kfr::write<true>(b.aR.data() + s0, aR0);
      kfr::write<true>(b.aL.data() + s1, aL1);
      kfr::write<true>(b.aR.data() + s1, aR1);
    };
    auto run = [&](int blk) {
      const int s0 = blk * kW;
      vf zr = kfr::read<kW, true>(b.zr.data() + s0);
      vf zi = kfr::read<kW, true>(b.zi.data() + s0);
      const vf wr = kfr::read<kW, true>(b.wr.data() + s0);
      const vf wi = kfr::read<kW, true>(b.wi.data() + s0);
      vf aL = kfr::read<kW, true>(b.aL.data() + s0);
      vf aR = kfr::read<kW, true>(b.aR.data() + s0);
      const vf sL = kfr::read<kW, true>(b.sL.data() + s0);
      const vf sR = kfr::read<kW, true>(b.sR.data() + s0);
      for(int k = 0; k < n; k++)
      {
        accL[std::size_t(k)] += zi * aL;
        accR[std::size_t(k)] += zi * aR;
        const vf nr = zr * wr - zi * wi;
        zi = zr * wi + zi * wr;
        zr = nr;
        aL += sL;
        aR += sR;
      }
      kfr::write<true>(b.zr.data() + s0, zr);
      kfr::write<true>(b.zi.data() + s0, zi);
      kfr::write<true>(b.aL.data() + s0, aL);
      kfr::write<true>(b.aR.data() + s0, aR);
    };
    std::array<int, kBlocks> live;
    int count = 0;
    for(int blk = 0; blk < b.blocks; blk++)
      if(b.live[std::size_t(blk)])
        live[std::size_t(count++)] = blk;
    if(b.live[std::size_t(kResoSlot / kW)])
      live[std::size_t(count++)] = kResoSlot / kW;
    int k = 0;
    for(; k + 1 < count; k += 2)
      run2(live[std::size_t(k)], live[std::size_t(k + 1)]);
    if(k < count)
      run(live[std::size_t(k)]);
    for(int k = 0; k < n; k++)
    {
      bufL[std::size_t(k)] += kfr::hadd(accL[std::size_t(k)]);
      bufR[std::size_t(k)] += kfr::hadd(accR[std::size_t(k)]);
    }
    b.pending += n;
  }

  //! The exact phases go on by what was rendered since, sounding or not: at
  //! each control period, so that how a host splits its buffers changes
  //! nothing
  static void advancePhases(Bank& b) noexcept
  {
    if(b.pending == 0)
      return;
    const double dn = double(b.pending);
    auto advance = [&](int s0, int s1) {
      using vd = kfr::vec<double, kW / 2>;
      for(int s = s0; s < s1; s += kW / 2)
      {
        vd ph = kfr::read<kW / 2, true>(b.phase.data() + s)
                + dn * kfr::read<kW / 2, true>(b.omega.data() + s);
        ph -= kTwoPiD * kfr::floor(ph * (1. / kTwoPiD));
        kfr::write<true>(b.phase.data() + s, ph);
      }
    };
    advance(0, b.blocks * kW);
    advance(kResoSlot, kSlots);
    // The rotators back by what their rotation turned too far meanwhile
    auto back = [&](int s0) {
      const vf x = -float(dn) * kfr::read<kW, true>(b.drift.data() + s0);
      const vf c = 1.f - 0.5f * x * x;
      const vf zr = kfr::read<kW, true>(b.zr.data() + s0);
      const vf zi = kfr::read<kW, true>(b.zi.data() + s0);
      kfr::write<true>(b.zr.data() + s0, zr * c - zi * x);
      kfr::write<true>(b.zi.data() + s0, zr * x + zi * c);
    };
    for(int blk = 0; blk < b.blocks; blk++)
      if(b.live[std::size_t(blk)])
        back(blk * kW);
    if(b.live[std::size_t(kResoSlot / kW)])
      back(kResoSlot);
    b.pending = 0;
  }

  double fs{48000.};
  bool prepared{false};
  std::uint64_t stamp{0};
  std::uint64_t counter{0};
  int tickLeft{0};
  float modWheel{0.f};
  PlayMode play{PlayMode::Poly};
  std::array<ChannelState, 16> channels{};
  synthimi::OutputStage output;
  shaping::BandLimit band;
  float noisePole{0.1f};
  float noiseNorm{1.f};
  std::array<const Analysis*, 2> analysis{};
  std::uint32_t analysisGen{0};

  // The drawings, decoded when they change
  std::array<std::array<float, kDrawBars>, 2> drawnFrom{};
  std::array<std::array<float, kHarmonics>, 2> drawn{};
  std::uint32_t drawnGen{0};

  // Scratch for the control period, one voice at a time
  Spec specA, specB, mix;
  alignas(32) std::array<float, kCtrl> bufL{}, bufR{};
};
}
