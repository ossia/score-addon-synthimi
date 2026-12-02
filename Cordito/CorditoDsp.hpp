#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

// Cordito: a physical-modelling string synthesizer.
//
// Four engines over two kinds of string:
//
//  - Pluck, Bow and Buzz share one digital waveguide (Smith, "Physical Audio
//    Signal Processing", CCRMA, 2010): two delay lines meeting at the
//    excitation point, a rigid nut on one side and the loss / dispersion /
//    bridge filters on the other. It is the bowed-string topology of
//    McIntyre, Schumacher & Woodhouse (JASA 1983) as written in STK's Bowed;
//    a pluck is the same string with the bow lifted, so that nothing ever
//    moves the junction of a string that rings (the arrangement of CVfunk's
//    Twang, MIT). Buzz adds an amplitude-dependent bridge contact, the
//    "curved bridge" of Mutable Instruments' Rings (MIT).
//  - Struck is modal: up to 48 partials of a stiff string per course,
//    f_n = n f0 sqrt((1 + B n^2) / (1 + B)), struck by a Hunt-Crossley
//    hammer (Hunt & Crossley 1975; Chaigne & Askenfelt, JASA 1994).
//
// No code is copied from those projects: the algorithms are reimplemented
// from their published descriptions.
//
// Design rules, each of which some open-source string model gets wrong:
//  - Tuning: the delay is fs/f0 minus the exact phase delay, at f0, of every
//    filter in the loop, computed analytically at control rate. Without it a
//    loop with a lowpass and dispersion is tens of cents flat in the upper
//    register.
//  - Decay is a T60 at the fundamental, so it does not depend on pitch, and
//    Brightness the ratio of the T60 at a high reference frequency to it.
//  - Passive by construction: every filter in a loop has |H| <= 1, the bow
//    reflection is at most 0.98 of the velocity difference, the bridge
//    contact only shortens the delay, and the E-Bow injects a bounded signal
//    into a lossy loop. The clamps and the NaN reset are backstops.
//  - Nothing allocates after prepare(): every delay line lives in one buffer
//    sized for the lowest note at the actual sample rate.
//  - Every port value is clamped here: Process::ControlInlet::setValue does
//    not clamp to the declared range, and a preset or an OSC message can hold
//    anything, NaN included.

#include <Cordito/Dsp/Common.hpp>
#include <Cordito/Dsp/Filters.hpp>
#include <Cordito/Dsp/Body.hpp>
#include <Cordito/Dsp/Exciters.hpp>
#include <Cordito/Dsp/Waveguide.hpp>
#include <Cordito/Dsp/Modal.hpp>
#include <Cordito/Dsp/Lfo.hpp>
#include <Cordito/Dsp/Sympathetic.hpp>

#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/pod_vector.hpp>
#include <ossia/detail/small_vector.hpp>

#include <bitset>
#include <limits>
#include <vector>

namespace crd
{
// ---------------------------------------------------------------------------
// MIDI expression, per channel: works for plain MIDI (everything on one
// channel) and for MPE (one channel per note) without any mode switch.
// ---------------------------------------------------------------------------

struct ChannelState
{
  double bend = 0.;      // -1 .. 1
  double pressure = 0.;  // 0 .. 1
  bool hasPressure = false;
  double timbre = 0.5;   // CC74
  bool hasTimbre = false;
  bool sustain = false;
};

// ---------------------------------------------------------------------------
// Voice
// ---------------------------------------------------------------------------

struct Voice
{
  enum class State
  {
    Free,
    Active,
    Stealing
  };
  State state = State::Free;
  int note = -1;
  int channel = 0;
  double velocity = 0.;
  std::uint64_t stamp = 0;
  bool held = false;
  bool sustained = false; // released while the pedal was down
  double polyPressure = 0.;
  bool hasPolyPressure = false;

  Engine engine = Engine::Pluck;
  Exciter exciter = Exciter::Pick;

  double pitch = 60.;  // semitones, after glide
  double target = 60.; // semitones
  //! The interval the glide set out to cover, for Constant time
  double glideSpan = 0.;
  //! The line the voice plays (Mono family, Duophonic), -1 for none
  int line = -1;
  //! When it started or last moved to a note, on the synth's clock: Poly
  //! glide and Poly legato do not pair a note with its own chord
  std::int64_t moved = 0;
  double position = 0.13;
  // The excitation's split between the polarisations: cos and sin of its
  // angle, set once per note rather than computed at every sample
  double split[2]{0.765, 0.644};
  double kick = 0.;    // tension transient, 0 .. 1
  double kickDecay = 1.;

  //! The pressure on the voice, smoothed per sample: MIDI pressure comes in
  //! steps of 1/127, often coarser, and the bow's speed, the E-Bow's drive
  //! and the brightness it drives should not step
  double pressure = 0.;

  // Bow and E-Bow: the envelope at the control rate, and as it is ramped
  // from one control tick to the next, per sample (bowLevel, by bowStep)
  double bowEnv = 0., bowLevel = 0., bowStep = 0.;
  //! The force's share of Schelleng's maximum per unit of bow speed, and the
  //! force and position it was computed for
  double bowShare = 0., bowForce = -1., bowPosition = -1.;
  bool bowing = false;

  // Release: 0 while held, ramps to 1 after note-off
  double damp = 0.;

  ExciteGen exc;
  Hammer hammer;
  std::array<WgPol, 2> pol{};
  bool twoPols = true;
  ModalString modal;
  std::array<double, 11> modalKey{}; // coefficients cache key
  //! What the partials' decays were computed for, and the pitch at the
  //! previous control tick
  std::array<double, 8> decayKey{};
  double decayF = 0., modalLastF = 0.;
  double gain = 1.;     // per-engine output gain
  double excGain = 0.;  // the excitation, heard directly at Exciter 1

  // The bow's rosin, heard through Exciter: a noise of its own, so that the
  // synth's generator draws the same numbers whatever Exciter is
  std::uint32_t hissRng = 1;
  double hissLp = 0.;

  double env = 0.;      // output level follower
  std::int64_t age = 0; // samples since the note started: an int overflows in 12 h
  double stealGain = 1.;

  // A note waiting for this voice to finish fading out
  bool pending = false;
  //! Its key was let go under the pedal: it starts held by the pedal
  bool pendingSustained = false;
  int pendingNote = 0, pendingChannel = 0;
  double pendingVelocity = 0.;
  std::uint64_t pendingStamp = 0;
  //! Poly glide: the pitch it starts from, NaN for its own
  double pendingFrom = 0.;

  // LFOs: each restarted with the note; what they add to each target (in the
  // target's units), ramped per sample for the targets read per sample
  std::array<Lfo, kLfos> lfo{};
  double lfoTime = 0.; // seconds since the note started, for their delays
  std::array<double, kLfoTargetCount> mod{}, modStep{};
  bool modulated = false;
  [[nodiscard]] double modOf(LfoTarget t) const noexcept { return mod[std::size_t(t)]; }

  //! The note to start once this voice has faded out; the newest wins. The
  //! voice belongs to its line from now on.
  void queue(
      int note, int ch, double vel, std::uint64_t stamp, int toLine = -1,
      double from = std::numeric_limits<double>::quiet_NaN()) noexcept
  {
    pending = true;
    pendingSustained = false;
    pendingNote = note;
    pendingChannel = ch;
    pendingVelocity = vel;
    pendingStamp = stamp;
    pendingFrom = from;
    line = toLine;
  }

  bool firstUpdate = true;
};

// ---------------------------------------------------------------------------
// The synth
// ---------------------------------------------------------------------------

class Synth
{
public:
  //! Allocates every buffer for the sample rate: the only allocation. The
  //! host calls it again, on the audio thread, when its buffer size grows:
  //! for the same rate it keeps everything as it is, the keys held, the
  //! pedals and the wheels included, since none of them moved. At another
  //! rate everything starts again from rest.
  void prepare(double rate)
  {
    const double r = (rate > 0. && finite(rate)) ? std::clamp(rate, 8000., 384000.) : 48000.;
    if(prepared && r == fs)
      return;
    fs = r;
    auto pow2 = [](int n) {
      int size = 1;
      while(size < n)
        size <<= 1;
      return size;
    };
    lineSize = pow2(int(fs / kMinF0) + 16);
    // Symp. Bend takes the sympathetic strings down from the lowest note by
    // the widest bend: their lines are long enough for it, and the bend
    // never stops at their end
    sympLineSize = pow2(int(fs / kMinBentF0) + 16);

    const std::size_t delayLines = std::size_t(kMaxVoices) * 4;
    pool.assign(
        delayLines * std::size_t(lineSize) + std::size_t(kMaxSymp) * std::size_t(sympLineSize), 0.f);
    std::size_t k = 0;
    for(auto& v : voices)
    {
      for(auto& p : v.pol)
      {
        p.neck.attach(pool.data() + (k++) * std::size_t(lineSize), lineSize);
        p.bridge.attach(pool.data() + (k++) * std::size_t(lineSize), lineSize);
      }
      v = resetVoice(v);
    }
    for(std::size_t i = 0; i < symp.strings.size(); i++)
      symp.strings[i].line.attach(
          pool.data() + delayLines * std::size_t(lineSize) + i * std::size_t(sympLineSize),
          sympLineSize);
    symp.count = 0;
    symp.tuning = SympTuning::Off;
    symp.root = -1;
    symp.keyCount = 0;
    // The wheels are at rest again (channels, below): so is the bank
    symp.bend = 0.;
    symp.bending = false;
    sympBendChannel = 0;
    symp.clear();

    body.type = Body::None;
    body.size = -1.;
    body.reset();
    outDcL.setCutoff(10., fs);
    outDcR.setCutoff(10., fs);
    limEnv = 0.;
    levelSm = -1.;
    hissHardness = -1.;
    ctrlCount = 0;
    channels = {};
    monoStack.clear();
    monoStack.reserve(128);
    keyDown = {};
    lines = {};
    clock = 0;
    pendingCount = 0;
    hasLastPitch = {};
    prepared = true;
  }

  double sampleRate() const noexcept { return fs; }

  // ---- MIDI -------------------------------------------------------------

  void midi(const unsigned char* bytes, int size, const Params& p) noexcept
  {
    if(size < 1)
      return;
    const int status = bytes[0] & 0xF0;
    const int ch = bytes[0] & 0x0F;
    const int d1 = size > 1 ? (bytes[1] & 0x7F) : 0;
    const int d2 = size > 2 ? (bytes[2] & 0x7F) : 0;
    auto& cs = channels[std::size_t(ch)];
    // A chord whose window closes at this message's sample, before it
    if(chordDue(p))
      flush(p);
    switch(status)
    {
      case 0x90:
        if(size < 3)
          return;
        if(d2 > 0)
          noteOn(d1, ch, d2 / 127., p);
        else
          noteOff(d1, ch, p);
        break;
      case 0x80:
        if(size < 3)
          return;
        noteOff(d1, ch, p);
        break;
      case 0xA0:
        if(size < 3)
          return;
        for(auto& v : voices)
          if(v.state == Voice::State::Active && v.note == d1 && v.channel == ch)
          {
            v.polyPressure = d2 / 127.;
            v.hasPolyPressure = true;
          }
        break;
      case 0xB0:
        if(size < 3)
          return;
        if(d1 == 74)
        {
          cs.timbre = d2 / 127.;
          cs.hasTimbre = true;
        }
        else if(d1 == 64)
        {
          cs.sustain = d2 >= 64;
          if(!cs.sustain)
            pedalUp(ch, p);
        }
        else if(d1 == 120)
        {
          // All sound off: fade everything out now, notes waiting on a voice
          // that fades out included, and the strings and body that ring on
          for(auto& v : voices)
          {
            v.pending = false;
            if(v.state == Voice::State::Active)
              v.state = Voice::State::Stealing;
          }
          monoStack.clear();
          lines = {};
          pendingCount = 0;
          symp.keyCount = 0;
          symp.clear();
          body.reset();
        }
        else if(d1 == 121)
        {
          // Reset all controllers (MIDI RP-015): what the playing moved, the
          // wheel, the pressures and the pedal, as when nothing was received
          // yet. Not Timbre (CC74), a sound controller, which it leaves.
          cs.bend = 0.;
          cs.pressure = 0.;
          cs.hasPressure = false;
          for(auto& v : voices)
            if(v.channel == ch)
            {
              v.polyPressure = 0.;
              v.hasPolyPressure = false;
            }
          cs.sustain = false;
          pedalUp(ch, p);
        }
        else if(d1 == 123)
          allNotesOff(ch, p);
        break;
      case 0xD0:
        if(size < 2)
          return;
        cs.pressure = d1 / 127.;
        cs.hasPressure = true;
        break;
      case 0xE0:
        if(size < 3)
          return;
        cs.bend = std::clamp(((d2 << 7) | d1) / 8192. - 1., -1., 1.);
        sympBendChannel = ch;
        break;
      default:
        break;
    }
  }

  // ---- Rendering --------------------------------------------------------

  //! Renders `frames` samples, adding nothing: writes l and r.
  void render(const Params& p, double* l, double* r, int frames) noexcept
  {
    if(!prepared)
    {
      std::fill_n(l, frames, 0.);
      std::fill_n(r, frames, 0.);
      return;
    }
    if(levelSm < 0.)
    {
      // The first block starts at the settings, not fading in to them
      levelSm = p.level;
      spreadSm = p.spread;
      bodyMixSm = p.bodyMix;
      sympLevelSm = p.sympLevel;
      stringLevelSm = p.stringLevel;
      exciterLevelSm = p.exciterLevel;
    }
    for(int i = 0; i < frames; i++, clock++)
    {
      if(chordDue(p))
        flush(p);
      if(ctrlCount == 0)
        control(p);
      ctrlCount = (ctrlCount + 1) % kCtrl;

      exciterLevelSm += levelCoef * (p.exciterLevel - exciterLevelSm);
      const bool heard = exciterLevelSm > 1e-6;
      double sl = 0., sr = 0., xl = 0., xr = 0.;
      for(auto& v : voices)
        if(v.state != Voice::State::Free)
          tickVoice(v, p, heard, sl, sr, xl, xr);

      // Sympathetic strings, driven by the voices whatever String is, as a
      // string muted at the pickup still shakes the bridge
      double yl = 0., yr = 0.;
      sympLevelSm += levelCoef * (p.sympLevel - sympLevelSm);
      if(symp.count > 0)
        symp.tick(0.5 * (sl + sr), sympLevelSm, yl, yr);
      stringLevelSm += levelCoef * (p.stringLevel - stringLevelSm);
      sl = sl * stringLevelSm + yl;
      sr = sr * stringLevelSm + yr;
      if(heard)
      {
        sl += xl * exciterLevelSm;
        sr += xr * exciterLevelSm;
      }

      // Body
      bodyMixSm += levelCoef * (p.bodyMix - bodyMixSm);
      if(body.count > 0 && bodyMixSm > 1e-6)
      {
        double bl = 0., br = 0.;
        body.tick(0.5 * (sl + sr), bl, br);
        const double dry = 1. - 0.65 * bodyMixSm;
        sl = sl * dry + bl * bodyMixSm;
        sr = sr * dry + br * bodyMixSm;
      }

      // Level, after which the limiter: it must never be driven by Level,
      // or turning a synth down would change its timbre.
      levelSm += levelCoef * (p.level - levelSm);
      sl = outDcL.tick(sl) * levelSm;
      sr = outDcR.tick(sr) * levelSm;
      if(!finite(sl) || !finite(sr)) [[unlikely]]
      {
        // A NaN would otherwise stay in the output filters for good
        outDcL = outDcR = DcBlocker{};
        outDcL.setCutoff(10., fs);
        outDcR.setCutoff(10., fs);
        body.reset();
        symp.clear();
        limEnv = 0.;
        sl = sr = 0.;
      }
      preLimiterPeak = std::max({preLimiterPeak, std::abs(sl), std::abs(sr)});

      const double peak = std::max(std::abs(sl), std::abs(sr));
      limEnv = peak > limEnv ? peak : limEnv * limRelease;
      const double g = limEnv > kLimit ? kLimit / limEnv : 1.;
      l[i] = std::clamp(sl * g, -1., 1.);
      r[i] = std::clamp(sr * g, -1., 1.);
    }
  }

  // ---- Introspection, for tests ------------------------------------------

  int activeVoices() const noexcept
  {
    int n = 0;
    for(auto& v : voices)
      n += v.state != Voice::State::Free;
    return n;
  }
  const Voice& voice(int i) const noexcept { return voices[std::size_t(i)]; }
  const SympBank& sympathetic() const noexcept { return symp; }
  double preLimiterPeak = 0.;

private:
  static constexpr double kLimit = 0.97;
  //! String velocity amplitude the E-Bow sustains
  // How a voice moves, in seconds
  static constexpr double kKickTime = 0.12;     //!< decay of the tension kick
  static constexpr double kDampTime = 0.01;     //!< note-off to the damper on
  static constexpr double kStealTime = 0.005;   //!< fade of a stolen voice
  static constexpr double kRetireAge = 0.02;    //!< youngest a voice retires
  static constexpr double kEnvTime = 0.03;      //!< release of its level follower
  static constexpr double kDamperTouch = 0.012; //!< the damper's noise
  // Smoothing of the controls, in seconds
  static constexpr double kLevelTime = 0.02;    //!< Level, Spread, the mixes
  static constexpr double kPressureTime = 0.01; //!< MIDI pressure
  static constexpr double kLimiterTime = 0.1;   //!< the output limiter's release

  // What an LFO at depth 1 moves its target by. Pitch: one semitone.
  static constexpr double kLfoLevelOctaves = 2.; //!< ±12 dB
  static constexpr double kLfoBrightness = 0.5;
  static constexpr double kLfoPosition = 0.25;
  static constexpr double kLfoForce = 0.5;
  static constexpr double kLfoBuzz = 0.5;

  //! What Exciter at 1 hears of each exciter (Pick, Finger, Hammer, Mallet,
  //! Burst, Bow, E-Bow): measured at middle C and the default controls, so
  //! that it peaks as high as the string it sets going, a bow or an E-Bow
  //! too. Struck, the modes take a momentum per sample: it is heard as a
  //! force. The friction law's bow peaks at its attack, before the string
  //! settles into its Helmholtz motion, STK's table at every slip.
  static double exciterGain(Engine e, Exciter x, double fs) noexcept
  {
    if(e == Engine::Struck)
    {
      constexpr std::array<double, kExciterCount> struck{11., 1., 11., 7.9, 13.8, 1., 1.};
      return struck[std::size_t(x)] * fs / 48000.;
    }
    if(x == Exciter::Bow && e == Engine::Friction)
      return 0.51;
    constexpr std::array<double, kExciterCount> waveguide{0.88, 0.91, 0.87, 0.87, 1.35, 1.71, 5.8};
    return waveguide[std::size_t(x)];
  }
  //! The rosin at Noise 1: as loud as the string it bows at the default
  //! controls while the bow slides
  static constexpr double kBowHiss = 5.15;
  //! The rosin's lowpass, from 1.5 kHz (soft) to 7.5 kHz (hard), for this
  //! Hardness, and its gain, so that it is as loud at any rate
  double hissCoef = 1., hissNorm = 1., hissHardness = -1.;

  //! The RMS level of the string an E-Bow holds it at, and its pickup's Q
  static constexpr double kEbowTarget = 0.12;
  static constexpr double kEbowAsym = 0.3;
  static constexpr double kEbowQ = 8.;
  //! Buzz: the bridge allpass's angle per unit of wave, at Buzz 1
  static constexpr double kJawari = 2.;
  //! Velocity-wave heights of a released pick and finger, per unit of force
  static constexpr double kPickAmp = 0.94;
  static constexpr double kFingerAmp = 1.1;

  double fs = 48000.;
  int lineSize = 0, sympLineSize = 0;
  ossia::float_vector pool;
  std::array<Voice, kMaxVoices> voices{};
  std::array<ChannelState, 16> channels{};
  std::array<Biquad, kNotches> notchProto{};
  int notchProtoCount = 0;
  Body notchBody = Body::None;
  double notchSize = -1., notchK = -1.;
  SympBank symp;
  BodyBank body;
  DcBlocker outDcL, outDcR;
  double limEnv = 0., limRelease = 0.9995;
  double levelSm = -1., levelCoef = 0.001, pressCoef = 0.002;
  double spreadSm = -1., bodyMixSm = -1., sympLevelSm = -1.;
  double stringLevelSm = -1., exciterLevelSm = -1.;
  int ctrlCount = 0;
  std::uint64_t stampCounter = 0;
  //! Notes played, for the seeds of their LFOs
  std::uint64_t noteCount = 0;
  Rng rng;
  bool prepared = false;
  //! Lines: 16 for the Mono family (one per channel with Line per channel,
  //! else the first), then two per channel for Duophonic, low and high
  static constexpr int kMonoLines = 16;
  static constexpr int kLines = kMonoLines + 2 * 16;
  struct Line
  {
    int voice = -1;    //!< the voice it plays, if that voice still is its own
    int sounding = -1; //!< the key it plays, -1 for none
  };
  static constexpr int kMaxChord = 64;
  struct PendingNote
  {
    int key;
    double velocity;
  };
  //! Held keys of the Mono family and Duophonic, in the order they were
  //! struck: in place, never allocated. Each key as key(note, channel): a
  //! key returned to is played with its own channel's expression
  ossia::static_vector<int, 128> monoStack;
  //! The keys down, whatever the mode, and the velocity each was struck at
  std::array<std::bitset<128>, 16> keyDown{};
  std::array<double, 16 * 128> keyVelocity{};
  std::array<Line, kLines> lines{};
  //! The synth's clock, in samples
  std::int64_t clock = 0;
  //! Poly glide and Poly legato: the notes waiting for their chord, since
  //! when, and the last note played in each group
  std::array<PendingNote, kMaxChord> pendingNotes{};
  int pendingCount = 0;
  std::int64_t pendingSince = 0;
  std::array<double, 16> lastPitch{};
  std::array<bool, 16> hasLastPitch{};
  //! The pairing's table, here rather than on the audio thread's stack
  std::array<std::array<double, kMaxVoices + 1>, kMaxChord + 1> pairScore{};
  std::array<std::array<std::uint8_t, kMaxVoices + 1>, kMaxChord + 1> pairHow{};
  //! The bank is shared while bends are per channel: it takes the bend of
  //! the channel that last played a note or moved its wheel
  int sympBendChannel = 0;

  //! `to` becomes `from`, its state and what its lines hold, in its own lines
  void copyPolarisation(const WgPol& from, WgPol& to) const noexcept
  {
    float* neck = to.neck.buf;
    float* bridge = to.bridge.buf;
    to = from;
    to.neck.buf = neck;
    to.bridge.buf = bridge;
    std::copy_n(from.neck.buf, lineSize, neck);
    std::copy_n(from.bridge.buf, lineSize, bridge);
  }

  static Voice resetVoice(const Voice& v) noexcept
  {
    Voice n;
    n.pol = v.pol;
    for(auto& p : n.pol)
      p.clear();
    n.modal.clear();
    return n;
  }

  // ---- Notes ------------------------------------------------------------
  //
  // As Deuterium's voice modes, on strings. The Mono family and Duophonic
  // play lines: one string each, playing one of the held keys. A line's
  // string is re-excited by a new key (Mono) or slides to it while it rings,
  // its delay lines gliding, without being excited again (Legato). The poly
  // modes pair each new note with a sounding one by pitch: Poly glide starts
  // a string at that one's pitch, Poly legato moves that string to the note.

  static constexpr int key(int note, int ch) noexcept { return ch * 128 + note; }
  static constexpr int keyNote(int k) noexcept { return k % 128; }
  static constexpr int keyChannel(int k) noexcept { return k / 128; }
  bool keyHeld(int k) const noexcept
  {
    return keyDown[std::size_t(keyChannel(k))].test(std::size_t(keyNote(k)));
  }

  static int group(int ch, const Params& p) noexcept { return p.linePerChannel ? ch : 0; }
  //! The Mono family on one line plays the first voice, as it always has
  static bool firstVoiceLine(int l, const Params& p) noexcept
  {
    return l == 0 && monoFamily(p.playMode) && !p.linePerChannel;
  }

  //! The voice a line plays, or none
  Voice* voiceOf(int l, const Params& p) noexcept
  {
    if(firstVoiceLine(l, p))
      return &voices[0];
    const int i = lines[std::size_t(l)].voice;
    if(i < 0)
      return nullptr;
    auto& v = voices[std::size_t(i)];
    return v.line == l && v.state != Voice::State::Free ? &v : nullptr;
  }

  //! The voice a line plays, else one for it: free, or stolen as Poly
  //! steals
  Voice* lineVoice(int l, const Params& p) noexcept
  {
    if(auto* v = voiceOf(l, p))
      return v;
    Voice* v = allocate(p.voices);
    if(v)
      lines[std::size_t(l)].voice = int(v - voices.data());
    return v;
  }

  //! Whether a key of the group is held, and which one the line plays by the
  //! note priority: -1 for none
  bool anyHeld(int g, const Params& p) const noexcept
  {
    for(int k : monoStack)
      if(group(keyChannel(k), p) == g)
        return true;
    return false;
  }
  int pickHeld(int g, const Params& p) const noexcept
  {
    int best = -1;
    for(int k : monoStack)
    {
      if(group(keyChannel(k), p) != g)
        continue;
      switch(p.notePriority)
      {
        case NotePriority::Highest:
          if(best < 0 || keyNote(k) >= keyNote(best))
            best = k;
          break;
        case NotePriority::Lowest:
          if(best < 0 || keyNote(k) <= keyNote(best))
            best = k;
          break;
        default:
          best = k;
          break;
      }
    }
    return best;
  }

  //! Moves the target of a voice; without a glide the pitch jumps there
  static void retarget(Voice& v, int note, bool glide) noexcept
  {
    v.target = note;
    if(!glide)
      v.pitch = note;
    v.glideSpan = std::abs(v.target - v.pitch);
  }

  void noteOn(int note, int ch, double vel, const Params& p) noexcept
  {
    if(p.sympTuning == SympTuning::Follow)
      symp.noteOn(note);
    // Whatever the tuning: one chosen while keys are down builds on them
    symp.keyOn(note, ch);
    sympBendChannel = ch;

    // Struck again while it waits for its chord: the first strike first
    if(pendingCount > 0 && isPending(key(note, ch)))
      flush(p);
    keyDown[std::size_t(ch)].set(std::size_t(note));
    keyVelocity[std::size_t(key(note, ch))] = vel;
    play(note, ch, vel, p);
  }

  //! A key down, into the play mode
  void play(int note, int ch, double vel, const Params& p) noexcept
  {
    if(pairing(p.playMode))
      gather(note, ch, vel, p);
    else if(monoFamily(p.playMode))
      monoNoteOn(note, ch, vel, p);
    else if(p.playMode == PlayMode::Duophonic)
    {
      pushKey(key(note, ch));
      updateDuo(group(ch, p), p);
    }
    else
      polyNoteOn(note, ch, vel, p, std::numeric_limits<double>::quiet_NaN());
  }

  void pushKey(int k) noexcept
  {
    ossia::remove_erase(monoStack, k);
    if(monoStack.size() < monoStack.capacity())
      monoStack.push_back(k);
  }

  //! A free voice, else the quietest released one, else the quietest, which
  //! is set fading out. When every voice is already fading out: one with no
  //! note waiting yet, else the one whose note has waited longest. The
  //! newest notes are the ones that sound.
  Voice* allocate(int cap) noexcept
  {
    for(int i = 0; i < cap; i++)
    {
      auto& v = voices[std::size_t(i)];
      if(v.state == Voice::State::Free)
        return &v;
    }
    Voice* best = nullptr;
    for(int pass = 0; pass < 2 && !best; pass++)
    {
      for(int i = 0; i < cap; i++)
      {
        auto& v = voices[std::size_t(i)];
        if(v.state != Voice::State::Active)
          continue;
        if(pass == 0 && v.held)
          continue;
        if(!best || v.env < best->env)
          best = &v;
      }
    }
    if(!best)
    {
      for(int i = 0; i < cap; i++)
      {
        auto& v = voices[std::size_t(i)];
        if(!v.pending)
        {
          best = &v;
          break;
        }
        if(!best || v.pendingStamp < best->pendingStamp)
          best = &v;
      }
    }
    // Fade the stolen voice out over a few ms rather than cutting it
    if(best)
      best->state = Voice::State::Stealing;
    return best;
  }

  //! from: the pitch the note glides from, NaN for its own
  void polyNoteOn(int note, int ch, double vel, const Params& p, double from) noexcept
  {
    const int cap = p.voices;
    // 1. The same key: excite the string again, adding to what rings. Only if
    // it is the same string: a voice keeps the engine and exciter it started
    // with, and one left ringing by another preset (Release at its maximum)
    // would otherwise play this note with that preset's engine. That one
    // rings out with its own sound, and the note gets a voice of its own.
    // All voices: one beyond a lowered Voices still rings.
    for(int i = 0; i < kMaxVoices; i++)
    {
      auto& v = voices[std::size_t(i)];
      if(v.state == Voice::State::Active && v.note == note && v.channel == ch)
      {
        if(!sameString(v, p))
        {
          release(v, p);
          v.note = -1;
          continue;
        }
        v.held = true;
        v.sustained = false;
        v.damp = 0.;
        excite(v, vel, p, false);
        return;
      }
    }
    // 2. A free voice, 3. a stolen one
    if(Voice* v = allocate(cap))
    {
      if(v->state == Voice::State::Free)
        start(*v, note, ch, vel, p, from);
      else
        v->queue(note, ch, vel, ++stampCounter, -1, from);
    }
  }

  void monoNoteOn(int note, int ch, double vel, const Params& p) noexcept
  {
    const int g = group(ch, p);
    const bool wasHeld = anyHeld(g, p);
    pushKey(key(note, ch));
    // A key the note priority does not pick only joins the held ones
    if(pickHeld(g, p) != key(note, ch))
      return;
    playLine(g, note, ch, vel, p, wasHeld);
  }

  //! Plays a key on a line. connected: another key of the line was held,
  //! the legato modes slide to it then; the fingered modes only glide then.
  void playLine(int l, int note, int ch, double vel, const Params& p, bool connected) noexcept
  {
    const bool legato = p.playMode == PlayMode::Legato
                        || p.playMode == PlayMode::LegatoFingered
                        || p.playMode == PlayMode::Duophonic;
    const bool slide = connected
                       || (p.playMode != PlayMode::MonoFingered
                           && p.playMode != PlayMode::LegatoFingered
                           && p.playMode != PlayMode::Duophonic);
    Voice* vp = lineVoice(l, p);
    if(!vp)
      return;
    auto& v = *vp;
    lines[std::size_t(l)].sounding = key(note, ch);
    if(v.state == Voice::State::Active && !sameString(v, p))
    {
      // Another engine or exciter since: fade it out, start this one fresh
      v.state = Voice::State::Stealing;
      v.queue(note, ch, vel, ++stampCounter, l);
    }
    else if(v.state == Voice::State::Active)
    {
      v.note = note;
      v.channel = ch;
      v.line = l;
      v.moved = clock;
      retarget(v, note, slide);
      v.held = true;
      v.sustained = false;
      v.damp = 0.;
      // Legato: slide without exciting the string again; the bow keeps on
      if(legato && connected)
        return;
      excite(v, vel, p, false);
    }
    else if(v.state == Voice::State::Free)
    {
      start(v, note, ch, vel, p);
      v.line = l;
    }
    else
    {
      v.queue(note, ch, vel, ++stampCounter, l);
    }
  }

  //! Whether a sounding voice is the string the current settings would start
  static bool sameString(const Voice& v, const Params& p) noexcept
  {
    return v.engine == p.engine && v.exciter == resolveExciter(p.engine, p.exciter);
  }

  void noteOff(int note, int ch, const Params& p) noexcept
  {
    // Let go while it waits for its chord: it sounds first, then stops
    if(pendingCount > 0 && isPending(key(note, ch)))
      flush(p);
    keyDown[std::size_t(ch)].reset(std::size_t(note));
    const bool pedal = channels[std::size_t(ch)].sustain;
    // Always: a note-off arriving after a switch from Mono must not let a
    // later one glide back to a key that is not held any more
    ossia::remove_erase(monoStack, key(note, ch));
    symp.keyOff(note, ch, pedal);

    // Lines move on first: a voice that moves to another key is not released
    const Voice* moved = nullptr;
    if(monoFamily(p.playMode))
    {
      const int l = group(ch, p);
      if(Voice* v = voiceOf(l, p);
         v && v->state == Voice::State::Active && v->note == note && v->channel == ch)
      {
        moved = v;
        leaveLine(l, *v, p);
      }
    }
    else if(p.playMode == PlayMode::Duophonic)
      updateDuo(group(ch, p), p);

    // Poly legato gathering a chord: the strings of the keys let go now are
    // what its notes may continue. Released once it is paired, if none does.
    const bool defer = p.playMode == PlayMode::PolyLegato && pendingCount > 0;

    // Whatever the mode: notes played before a switch of mode are on other
    // voices, and were never released (a held bow went on bowing forever)
    for(auto& v : voices)
    {
      if(&v == moved)
        continue;
      if(v.state == Voice::State::Stealing && v.pending && v.pendingNote == note
         && v.pendingChannel == ch)
      {
        // Released before it even started: the pedal holds it, else it
        // never starts
        if(pedal)
          v.pendingSustained = true;
        else
          v.pending = false;
        continue;
      }
      if(v.state != Voice::State::Active || v.note != note || v.channel != ch
         || !v.held)
        continue;
      if(defer && v.line < 0)
        continue;
      letGo(v, p);
    }
  }

  //! The key of a voice let go: the pedal of its channel holds it, or it is
  //! released
  void letGo(Voice& v, const Params& p) noexcept
  {
    if(channels[std::size_t(v.channel)].sustain)
      v.sustained = true;
    else
      release(v, p);
  }

  //! The key a Mono line plays let go: to the held key the note priority
  //! picks, with its channel, or let go. Mono strikes it, Legato slides.
  void leaveLine(int l, Voice& v, const Params& p) noexcept
  {
    const int back = pickHeld(l, p);
    if(back < 0)
    {
      lines[std::size_t(l)].sounding = -1;
      return letGo(v, p);
    }
    lines[std::size_t(l)].sounding = back;
    v.note = keyNote(back);
    v.channel = keyChannel(back);
    v.moved = clock;
    retarget(v, v.note, true);
    if(p.playMode == PlayMode::Mono || p.playMode == PlayMode::MonoFingered)
      excite(v, v.velocity, p, false);
  }

  //! Duophonic: the low line plays the lowest key held, the high line the
  //! highest; a single key sounds once, on the low line. A line that moves
  //! while its string still holds a key slides to its new key; from
  //! silence, it plays a new note.
  void updateDuo(int g, const Params& p) noexcept
  {
    const int lo = kMonoLines + 2 * g, hi = lo + 1;
    int kLo = -1, kHi = -1;
    for(int k : monoStack)
    {
      if(group(keyChannel(k), p) != g)
        continue;
      if(kLo < 0 || keyNote(k) < keyNote(kLo))
        kLo = k;
      if(kHi < 0 || keyNote(k) > keyNote(kHi))
        kHi = k;
    }
    if(kHi >= 0 && kLo >= 0 && keyNote(kHi) == keyNote(kLo))
      kHi = -1;

    // A line already playing a key keeps it, the lines changing sides
    auto& a = lines[std::size_t(lo)];
    auto& b = lines[std::size_t(hi)];
    if((kLo >= 0 && b.sounding == kLo && a.sounding != kLo)
       || (kHi >= 0 && a.sounding == kHi && b.sounding != kHi))
    {
      Voice* va = voiceOf(lo, p);
      Voice* vb = voiceOf(hi, p);
      std::swap(a, b);
      if(va)
        va->line = hi;
      if(vb)
        vb->line = lo;
    }

    const auto follow = [&](int l, int k) {
      auto& line = lines[std::size_t(l)];
      Voice* v = voiceOf(l, p);
      if(k < 0)
      {
        // Nothing for this side: its key is let go below, as any other, or
        // it is held and belongs to the other side
        if(line.sounding >= 0 && keyHeld(line.sounding) && v && v->held)
          letGo(*v, p);
        line.sounding = -1;
        return;
      }
      if(line.sounding == k)
        return;
      const bool moving
          = line.sounding >= 0 && v && v->state == Voice::State::Active && v->held;
      playLine(
          l, keyNote(k), keyChannel(k), keyVelocity[std::size_t(k)], p, moving);
    };
    follow(lo, kLo);
    follow(hi, kHi);
  }

  // ---- Poly glide and Poly legato: chords and their pairing ---------------

  //! Poly glide and Poly legato with no Chord Window: a voice younger than
  //! this is one of the chord being played, not a note to pair it with
  static constexpr double kChordGuard = 0.025;

  bool isPending(int k) const noexcept
  {
    for(int i = 0; i < pendingCount; i++)
      if(pendingNotes[std::size_t(i)].key == k)
        return true;
    return false;
  }

  void gather(int note, int ch, double vel, const Params& p) noexcept
  {
    if(pendingCount == 0)
      pendingSince = clock;
    if(pendingCount < kMaxChord)
      pendingNotes[std::size_t(pendingCount++)] = {key(note, ch), vel};
    if(p.chordWindow <= 0.)
      flush(p);
  }

  //! Whether the chord gathered is due
  bool chordDue(const Params& p) const noexcept
  {
    return pendingCount > 0 && clock - pendingSince >= std::int64_t(p.chordWindow * fs);
  }

  //! Pairs the sorted new notes with the sorted sounding ones without
  //! crossing: the most pairs, then the smallest total distance, never
  //! further apart than the max interval. out[i]: the source of note i, -1
  //! for none.
  void pairByPitch(
      const double* notes, int n, const double* sources, int m, double maxInterval,
      int* out) noexcept
  {
    static constexpr double big = 1e6;
    for(int i = 0; i <= n; i++)
      for(int j = 0; j <= m; j++)
      {
        auto& d = pairScore[std::size_t(i)][std::size_t(j)];
        auto& h = pairHow[std::size_t(i)][std::size_t(j)];
        if(i == 0 || j == 0)
        {
          d = 0.;
          h = i == 0 ? 1 : 0;
          continue;
        }
        double best = pairScore[std::size_t(i - 1)][std::size_t(j)];
        std::uint8_t how = 0;
        if(pairScore[std::size_t(i)][std::size_t(j - 1)] > best)
        {
          best = pairScore[std::size_t(i)][std::size_t(j - 1)];
          how = 1;
        }
        const double dist = std::abs(notes[i - 1] - sources[j - 1]);
        const double paired = pairScore[std::size_t(i - 1)][std::size_t(j - 1)] + big - dist;
        if(dist <= maxInterval && paired > best)
        {
          best = paired;
          how = 2;
        }
        d = best;
        h = how;
      }
    for(int i = 0; i < n; i++)
      out[i] = -1;
    int i = n, j = m;
    while(i > 0 && j > 0)
    {
      const auto how = pairHow[std::size_t(i)][std::size_t(j)];
      if(how == 2)
      {
        out[i - 1] = j - 1;
        i--;
        j--;
      }
      else if(how == 1)
        j--;
      else
        i--;
    }
  }

  //! The chord gathered, paired and played
  void flush(const Params& p) noexcept
  {
    const int n = pendingCount;
    pendingCount = 0;
    if(n == 0)
      return;
    std::array<PendingNote, kMaxChord> chord;
    std::copy_n(pendingNotes.begin(), n, chord.begin());

    if(!pairing(p.playMode))
    {
      // The mode changed while the chord gathered: played as it is now
      for(int i = 0; i < n; i++)
        if(keyHeld(chord[std::size_t(i)].key))
          play(
              keyNote(chord[std::size_t(i)].key), keyChannel(chord[std::size_t(i)].key),
              chord[std::size_t(i)].velocity, p);
      releaseKeysUp(p);
      return;
    }
    const bool legato = p.playMode == PlayMode::PolyLegato;
    const bool fromLast = !legato && p.glideFrom == GlideFrom::Last;
    const double nan = std::numeric_limits<double>::quiet_NaN();

    // The last key struck in each group, before the chord is sorted
    std::array<int, 16> lastStruck;
    lastStruck.fill(-1);
    for(int i = 0; i < n; i++)
    {
      const int k = chord[std::size_t(i)].key;
      lastStruck[std::size_t(group(keyChannel(k), p))] = keyNote(k);
    }

    // A key whose string already sounds is struck again, as in Poly: one
    // string per key
    int m = 0;
    for(int i = 0; i < n; i++)
    {
      const auto c = chord[std::size_t(i)];
      bool sounds = false;
      for(auto& v : voices)
        sounds = sounds
                 || (v.state == Voice::State::Active && v.note == keyNote(c.key)
                     && v.channel == keyChannel(c.key) && sameString(v, p));
      if(sounds)
        polyNoteOn(keyNote(c.key), keyChannel(c.key), c.velocity, p, nan);
      else
        chord[std::size_t(m++)] = c;
    }
    const int count = m;
    std::sort(chord.begin(), chord.begin() + count, [](const auto& a, const auto& b) {
      return keyNote(a.key) < keyNote(b.key);
    });

    // What the notes pair with: the last note of each group (Poly glide from
    // the last note), else the sounding strings, by pitch. Poly legato: only
    // those whose key is held, or held by the pedal, and of the same string.
    struct Source
    {
      int voice;
      int group;
      double pitch;
    };
    std::array<Source, kMaxVoices> sources;
    int ns = 0;
    if(fromLast)
    {
      for(int g = 0; g < 16 && ns < kMaxVoices; g++)
        if(hasLastPitch[std::size_t(g)])
          sources[std::size_t(ns++)] = {-1, g, lastPitch[std::size_t(g)]};
    }
    else
    {
      const auto guard
          = p.chordWindow > 0. ? std::int64_t(0) : std::int64_t(kChordGuard * fs);
      for(int i = 0; i < kMaxVoices; i++)
      {
        const auto& v = voices[std::size_t(i)];
        if(v.state != Voice::State::Active || clock - v.moved < guard)
          continue;
        if(legato && (!v.held || !sameString(v, p)))
          continue;
        sources[std::size_t(ns++)] = {i, group(v.channel, p), v.pitch};
      }
      std::sort(sources.begin(), sources.begin() + ns, [](const auto& a, const auto& b) {
        return a.pitch < b.pitch;
      });
    }

    std::array<int, kMaxChord> pair;
    pair.fill(-1);
    const double maxInterval = p.maxInterval;
    if(fromLast)
    {
      for(int i = 0; i < count; i++)
      {
        const int k = chord[std::size_t(i)].key;
        for(int s = 0; s < ns; s++)
          if(sources[std::size_t(s)].group == group(keyChannel(k), p)
             && std::abs(keyNote(k) - sources[std::size_t(s)].pitch) <= maxInterval)
            pair[std::size_t(i)] = s;
      }
    }
    else
    {
      for(int g = 0; g < (p.linePerChannel ? 16 : 1); g++)
      {
        std::array<double, kMaxChord> np;
        std::array<double, kMaxVoices> sp;
        std::array<int, kMaxChord> ni, out;
        std::array<int, kMaxVoices> si;
        int nn = 0, mm = 0;
        for(int i = 0; i < count; i++)
          if(group(keyChannel(chord[std::size_t(i)].key), p) == g)
          {
            np[std::size_t(nn)] = keyNote(chord[std::size_t(i)].key);
            ni[std::size_t(nn++)] = i;
          }
        for(int s = 0; s < ns; s++)
          if(sources[std::size_t(s)].group == g)
          {
            sp[std::size_t(mm)] = sources[std::size_t(s)].pitch;
            si[std::size_t(mm++)] = s;
          }
        if(nn == 0 || mm == 0)
          continue;
        pairByPitch(np.data(), nn, sp.data(), mm, maxInterval, out.data());
        for(int i = 0; i < nn; i++)
          if(out[std::size_t(i)] >= 0)
            pair[std::size_t(ni[std::size_t(i)])] = si[std::size_t(out[std::size_t(i)])];
      }
    }

    for(int i = 0; i < count; i++)
    {
      const auto c = chord[std::size_t(i)];
      const int note = keyNote(c.key), ch = keyChannel(c.key);
      const int s = pair[std::size_t(i)];
      if(s >= 0 && legato)
      {
        // The held string slides to this note, without a new attack
        auto& v = voices[std::size_t(sources[std::size_t(s)].voice)];
        v.note = note;
        v.channel = ch;
        v.moved = clock;
        retarget(v, note, true);
        v.held = true;
        v.sustained = false;
        v.damp = 0.;
        continue;
      }
      polyNoteOn(note, ch, c.velocity, p, s >= 0 ? sources[std::size_t(s)].pitch : nan);
    }
    for(std::size_t g = 0; g < lastStruck.size(); g++)
      if(lastStruck[g] >= 0)
      {
        lastPitch[g] = lastStruck[g];
        hasLastPitch[g] = true;
      }
    releaseKeysUp(p);
  }

  //! The strings whose key went up while a chord gathered, which no note
  //! took over
  void releaseKeysUp(const Params& p) noexcept
  {
    for(auto& v : voices)
      if(v.state == Voice::State::Active && v.held && !v.sustained && v.line < 0
         && !keyHeld(key(v.note, v.channel)))
        letGo(v, p);
  }

  //! All notes off: every key of the channel let go, as by its note-off.
  //! What the pedal holds sounds on until the pedal is up, as MIDI asks.
  void allNotesOff(int ch, const Params& p) noexcept
  {
    const bool pedal = channels[std::size_t(ch)].sustain;
    // Its notes gathered for a chord never sound
    int w = 0;
    for(int i = 0; i < pendingCount; i++)
      if(keyChannel(pendingNotes[std::size_t(i)].key) != ch)
        pendingNotes[std::size_t(w++)] = pendingNotes[std::size_t(i)];
    pendingCount = w;
    keyDown[std::size_t(ch)].reset();
    monoStack.erase(
        std::remove_if(
            monoStack.begin(), monoStack.end(), [ch](int k) { return keyChannel(k) == ch; }),
        monoStack.end());
    symp.keysOff(ch, pedal);
    if(p.playMode == PlayMode::Duophonic)
      for(int g = 0; g < (p.linePerChannel ? 16 : 1); g++)
        updateDuo(g, p);
    for(std::size_t i = 0; i < voices.size(); i++)
    {
      auto& v = voices[i];
      if(v.pending && v.pendingChannel == ch)
      {
        if(pedal)
          v.pendingSustained = true;
        else
          v.pending = false;
      }
      if(v.channel != ch || !v.held)
        continue;
      const int l = monoFamily(p.playMode) ? group(ch, p) : -1;
      if(l >= 0 && voiceOf(l, p) == &v && v.state == Voice::State::Active)
        leaveLine(l, v, p);
      else
        letGo(v, p);
    }
  }

  void pedalUp(int ch, const Params& p) noexcept
  {
    symp.pedalUp(ch);
    for(auto& v : voices)
    {
      // Let go under the pedal before its voice was free: it never starts
      if(v.pending && v.pendingSustained && v.pendingChannel == ch)
        v.pending = false;
      if(v.channel == ch && v.sustained)
      {
        v.sustained = false;
        release(v, p);
      }
    }
  }

  void release(Voice& v, const Params& p) noexcept
  {
    if(!v.held)
      return;
    v.held = false;
    // The damper's touch
    if(p.damperNoise > 0. && !bowed(v.engine))
    {
      v.exc = {};
      v.exc.kind = ExciteGen::Noise;
      v.exc.total = v.exc.noiseLen = std::max(8, int(kDamperTouch * fs));
      v.exc.noise(
          0.08 * p.damperNoise * (0.3 + 0.7 * v.velocity)
              * (v.engine == Engine::Struck ? 48000. / fs : 1.),
          1240., fs);
    }
  }

  //! from: the pitch it glides from (Poly glide), NaN for its own
  void start(
      Voice& v, int note, int ch, double vel, const Params& p,
      double from = std::numeric_limits<double>::quiet_NaN()) noexcept
  {
    v = resetVoice(v);
    v.state = Voice::State::Active;
    v.note = note;
    v.channel = ch;
    v.stamp = ++stampCounter;
    v.moved = clock;
    // A note starts at the pressure its channel already has
    v.pressure = rawPressure(v);
    v.held = true;
    v.engine = p.engine;
    v.exciter = resolveExciter(p.engine, p.exciter);
    v.pitch = v.target = note;
    // Excited at the pitch it starts from, as a string would be
    if(finite(from) && glides(p.playMode) && p.glide > 0.)
    {
      v.pitch = from;
      v.glideSpan = std::abs(note - from);
    }
    v.firstUpdate = true;
    excite(v, vel, p, true);
    // The string needs its length before its first sample, not at the next
    // control tick
    controlVoice(v, p);
  }

  //! Excites the string, adding to whatever already rings in it
  void excite(Voice& v, double vel, const Params& p, bool fresh) noexcept
  {
    v.velocity = vel;
    v.age = 0;
    // Every note restarts its LFOs and their delays: a key played again on
    // a ringing string and each note of Mono too. Only a Legato slide, which
    // does not come here, keeps them going. Seeded from a count of the
    // notes, not from the synth's generator: drawing from it would change
    // every note's random variance, LFOs on or off.
    ++noteCount;
    for(std::size_t i = 0; i < v.lfo.size(); i++)
      v.lfo[i].start(std::uint32_t(noteCount * 2654435761u + i * 40503u));
    v.lfoTime = 0.;
    v.hissRng = std::uint32_t(noteCount * 2246822519u) | 1u;
    v.excGain = exciterGain(v.engine, v.exciter, fs);
    const auto& cs = channels[std::size_t(v.channel)];

    // A little variance per note, as hands have: the attack of every note of
    // a string model being identical is a common complaint.
    v.position = std::clamp(
        p.position * (1. + 0.04 * rng.bipolar())
            + (cs.hasTimbre ? (cs.timbre - 0.5) * 0.3 : 0.) + kLfoPosition * v.modOf(LfoTarget::Position),
        0.02, 0.5);
    const double hard = std::clamp(p.hardness + 0.04 * rng.bipolar(), 0., 1.);
    if(fresh)
    {
      const double angle = 0.45 + 0.35 * rng.uniform();
      v.split[0] = std::cos(angle);
      v.split[1] = std::sin(angle);
    }

    const double force = std::clamp(
        p.force * (1. - p.velForce + p.velForce * vel) + kLfoForce * v.modOf(LfoTarget::Force), 0.,
        1.);
    // As voicePitch() bounds it
    const double f0 = std::clamp(midiToHz(v.pitch + p.tune), kMinF0, fs / 10.);
    const double period = fs / f0;
    // A bow builds up its note: it has no hard attack to start sharp
    const bool bowed = v.exciter == Exciter::Bow || v.exciter == Exciter::EBow;
    v.kick = bowed ? 0. : std::min(1., force * 1.6);
    v.kickDecay = std::exp(-double(kCtrl) / (kKickTime * fs));
    // Jaffe and Smith's dynamics: a softer note is a darker one, not only a
    // quieter one
    const double dyn = 0.12 + 0.88 * vel * std::sqrt(vel);
    // A released string sounds about as loud at any pitch, a little louder
    // up high (1 dB per octave), as a fixed displacement would
    const double tilt = std::pow(f0 / 261.63, 1. / 6.);
    // The modes take a momentum per sample: noise for them scales as 1 / fs
    const double perSample = v.engine == Engine::Struck ? 48000. / fs : 1.;

    v.exc = {};
    v.hammer.active = false;
    switch(v.exciter)
    {
      case Exciter::Pick: {
        if(v.engine == Engine::Struck)
        {
          // A force pulse whose area is the momentum given
          // A softer pick stays on the string longer
          const int len = std::clamp(
              int((0.001 - 0.0009 * hard) / (0.4 + 0.6 * dyn) * fs), 2,
              std::max(2, int(0.5 * period)));
          v.exc.kind = ExciteGen::Pulse;
          v.exc.len = v.exc.total = len;
          v.exc.amp = force * 2. / len;
          v.exc.noiseLen = int(period);
          v.exc.noise(
              p.noise * force * 0.5 / std::max(1., period * 0.25),
              2725. * std::pow(6.45, hard) * dyn, fs);
          break;
        }
        // The plectrum: from 700 Hz (soft) to 12.6 kHz (hard), at velocity 1
        const double fast = std::clamp(700. * std::pow(18., hard) * dyn, 3. * f0, 0.4 * fs);
        v.exc.step(force * kPickAmp * tilt, 0.5 * f0, fast, false, fs);
        v.exc.noiseLen = std::max(2, int(period));
        v.exc.noise(p.noise * force * 0.5, 1705. * std::pow(10.3, hard) * dyn, fs);
        v.exc.total = std::max(v.exc.total, v.exc.noiseLen);
        break;
      }
      case Exciter::Finger: {
        // Flesh: from 250 Hz to 3 kHz, and a steeper roll-off than a pick's
        const double fast = std::clamp(250. * std::pow(12., hard) * dyn, 3. * f0, 0.4 * fs);
        v.exc.step(force * kFingerAmp * tilt, 0.5 * f0, fast, true, fs);
        v.exc.noiseLen = std::max(2, int(period));
        v.exc.noise(p.noise * force * 0.15, 805. * std::pow(6.6, hard) * dyn, fs);
        v.exc.total = std::max(v.exc.total, v.exc.noiseLen);
        break;
      }
      case Exciter::Hammer:
      case Exciter::Mallet: {
        const bool mallet = v.exciter == Exciter::Mallet;
        const double h = std::clamp(hard + (mallet ? 0.3 : 0.), 0., 1.);
        if(v.engine == Engine::Struck)
        {
          // Contact time 4 ms (soft felt) to 0.25 ms (hard), at velocity 1,
          // and at most about half a period: a contact longer than the
          // period filters out the fundamental, and the top octave was 40 dB
          // quieter than the middle. Piano hammers are smaller up there.
          const double tc0 = 0.004 * std::pow(0.0625, h);
          const double tcMax = 0.5 / f0;
          const double tc = tc0 / std::sqrt(std::sqrt(1. + std::pow(tc0 / tcMax, 4.)));
          v.hammer.strike(force, tc, (mallet ? 2.8 : 2.2) + 1.2 * h, fs);
          v.exc.noiseLen = std::max(2, int(0.004 * fs));
          v.exc.kind = ExciteGen::Noise;
          v.exc.total = v.exc.noiseLen;
          v.exc.noise(p.noise * force * 0.02 * perSample, 1705., fs);
        }
        else
        {
          const int len = std::clamp(
              int((0.003 - 0.00275 * h) * (1.15 - 0.3 * vel) * fs), 2,
              std::max(2, int(0.5 * period)));
          v.exc.kind = ExciteGen::Pulse;
          v.exc.len = v.exc.total = len;
          v.exc.amp = force;
          v.exc.noiseLen = std::max(2, int(0.003 * fs));
          v.exc.noise(p.noise * force * 0.1, 2725., fs);
        }
        break;
      }
      case Exciter::Burst: {
        const int len = std::max(2, int(period));
        v.exc.kind = ExciteGen::Noise;
        v.exc.total = v.exc.noiseLen = len;
        v.exc.noise(
            v.engine == Engine::Struck
                ? force * 0.6 / std::sqrt(double(len)) * std::sqrt(perSample)
                : force * 1.2,
            390. * std::pow(58., hard) * dyn, fs);
        {
          // Darker, not quieter: the power of lowpassed white noise is
          // a / (2 - a) for a one-pole of coefficient a
          const double a0 = 1. - std::exp(-kTwoPi * std::min(390. * std::pow(58., hard), kTopFreq * fs) / fs);
          const double a1 = v.exc.lpA;
          v.exc.noiseAmp *= std::sqrt((a0 / (2. - a0)) / (a1 / (2. - a1)));
        }
        break;
      }
      case Exciter::Bow:
      case Exciter::EBow: {
        v.bowing = true;
        if(fresh)
          v.bowEnv = v.bowLevel = v.bowStep = 0.;
        // A seed for the E-Bow's feedback to grow from, and the bow's
        // first scratch
        v.exc.kind = ExciteGen::Noise;
        v.exc.total = v.exc.noiseLen = std::max(2, int(0.01 * fs));
        v.exc.noise(
            (v.exciter == Exciter::EBow ? 0.02 : 0.004 + 0.02 * p.noise) * force, 2725., fs);
        break;
      }
    }
  }

  // ---- Control rate -----------------------------------------------------

  void control(const Params& p) noexcept
  {
    if(p.hardness != hissHardness)
    {
      hissHardness = p.hardness;
      hissCoef = 1.
                 - std::exp(
                     -kTwoPi * std::min(1500. * std::pow(5., p.hardness), kTopFreq * fs) / fs);
      hissNorm = kBowHiss * std::sqrt(fs / 48000.);
    }
    body.configure(p.body, p.bodySize, fs);
    if(p.sympLevel > 0. || sympLevelSm > 1e-4)
      symp.configure(p.sympTuning, p.sympRoot, p.sympDecay, fs);
    else if(symp.count > 0)
    {
      // Off: forget what rang, or turning it on again resumes it
      symp.configure(SympTuning::Off, p.sympRoot, p.sympDecay, fs);
      symp.clear();
      symp.count = 0;
    }
    symp.bendTo(p.sympBend ? bendOf(sympBendChannel, p) : 0.);
    spreadSm += 16. * levelCoef * (p.spread - spreadSm);

    // Filters that only decay settle into subnormals where nothing flushes
    // them (WebAssembly): snap them to 0
    auto snap = [](double& x) {
      if(std::abs(x) < 1e-30)
        x = 0.;
    };
    for(auto& q : body.bp)
    {
      snap(q.s1);
      snap(q.s2);
    }
    for(auto& st : symp.strings)
    {
      snap(st.loss.y);
      snap(st.dc.y1);
    }
    snap(outDcL.y1);
    snap(outDcR.y1);
    levelCoef = 1. - std::exp(-1. / (kLevelTime * fs));
    pressCoef = 1. - std::exp(-1. / (kPressureTime * fs));
    limRelease = std::exp(-1. / (kLimiterTime * fs));

    // Bridge coupling: the first body modes as partial notches in each loop.
    // k <= 0.7 keeps the notches shallow, as CVfunk's Twang measured.
    const double k = 0.7 * p.coupling;
    if(p.body != notchBody || p.bodySize != notchSize || k != notchK)
    {
      notchBody = p.body;
      notchSize = p.bodySize;
      notchK = k;
      notchProtoCount = 0;
      if(k > 0.)
      {
        const auto t = bodyTable(p.body);
        for(int i = 0; i < t.count && notchProtoCount < kNotches; i++)
        {
          const double f = t.modes[std::size_t(i)].f / p.bodySize;
          if(f >= kTopFreq * fs)
            continue;
          notchProto[std::size_t(notchProtoCount++)] = Biquad::partialNotch(
              f, t.modes[std::size_t(i)].q, k * t.modes[std::size_t(i)].gain, fs);
        }
      }
    }

    for(auto& v : voices)
      if(v.state != Voice::State::Free)
        controlVoice(v, p);
  }

  //! Brightness after Material, Mute and pressure, and the matching T60
  //! ratio at the high reference frequency.
  struct Tone
  {
    double t60;
    double ratio;
    double stiffness;
  };

  //! The pressure on a voice: its polyphonic aftertouch, else its channel's.
  //! False when neither was ever received: a keyboard without aftertouch
  //! must not read as zero pressure.
  bool pressureOf(const Voice& v, double& press) const noexcept
  {
    const auto& cs = channels[std::size_t(v.channel)];
    press = v.pressure;
    return v.hasPolyPressure || cs.hasPressure;
  }

  //! What the pressure on a voice is heading to
  double rawPressure(const Voice& v) const noexcept
  {
    const auto& cs = channels[std::size_t(v.channel)];
    return v.hasPolyPressure ? v.polyPressure : cs.hasPressure ? cs.pressure : 0.;
  }

  //! Where pressure goes. Auto: bow speed for a bow, the drive of an E-Bow,
  //! brightness otherwise.
  static Pressure pressureDestination(const Voice& v, const Params& p) noexcept
  {
    if(p.pressure != Pressure::Auto)
      return p.pressure;
    if(bowed(v.engine))
      return v.exciter == Exciter::EBow ? Pressure::Force : Pressure::BowSpeed;
    return Pressure::Brightness;
  }

  Tone tone(const Voice& v, const Params& p) noexcept
  {
    double press = 0.;
    const bool hasPress = pressureOf(v, press);
    const Pressure dest = pressureDestination(v, p);

    // Material: below 0.5 wood and gut, whose upper partials die fast; above,
    // metal, whose upper partials ring and whose stiffness grows. The tilt of
    // RipplerX's material control, applied through the loop's HF loss.
    const double m = p.material - 0.5;
    double bright = p.brightness + 0.6 * m;
    double mute = p.mute;
    if(hasPress && dest == Pressure::Brightness)
      bright += 0.5 * press;
    bright += kLfoBrightness * v.modOf(LfoTarget::Brightness);
    if(hasPress && dest == Pressure::Mute)
      mute = std::max(mute, press);
    bright -= 0.5 * mute;
    bright = std::clamp(bright, 0., 1.);

    double rate = kLn1000 / p.decay;
    // A palm on the string: T60 down to 80 ms
    rate += mute * mute * kLn1000 / 0.08;
    // After note-off, the damper: the string dies within Release
    if(p.release < Params::kReleaseFree)
    {
      const double target = kLn1000 / std::min(p.release, p.decay);
      rate += v.damp * std::max(0., target - kLn1000 / p.decay);
    }
    Tone t;
    t.t60 = kLn1000 / rate;
    t.ratio = std::pow(10., -2.5 * (1. - bright));
    t.stiffness = std::clamp(p.stiffness + std::max(0., m) * 0.3, 0., 1.);
    return t;
  }

  //! How far the notes of a channel are bent, in semitones. Under MPE the
  //! first channel is the lower zone's manager: its bend moves every note
  //! of the zone, on top of each note's own. Without MPE every note is on
  //! one channel, bent by its wheel alone.
  double bendOf(int ch, const Params& p) const noexcept
  {
    double st = channels[std::size_t(ch)].bend * p.bendRange;
    if(ch != 0)
      st += channels[0].bend * kManagerBendRange;
    return st;
  }

  double voicePitch(const Voice& v, const Params& p) const noexcept
  {
    double st = v.pitch + p.tune + p.fine / 100. + bendOf(v.channel, p);
    // Tension modulation, as a transient only: a hard pluck starts sharp and
    // settles to the pitch it is tuned to.
    st += 1.5 * p.tension * v.kick;
    st += v.modOf(LfoTarget::Pitch);
    return std::clamp(midiToHz(st), kMinF0, fs / 10.);
  }

  //! Advances a voice's LFOs by one control period and sets what they add
  //! to each target: directly for those read at the control rate, as a
  //! ramp for those read per sample (stepped every 16 samples, a tremolo or
  //! a bow speed would click)
  void modulate(Voice& v, const Params& p) noexcept
  {
    std::array<double, kLfoTargetCount> target{};
    bool active = false;
    for(int i = 0; i < kLfos; i++)
    {
      const auto& l = p.lfos[std::size_t(i)];
      if(l.target == LfoTarget::Off || l.depth <= 0.)
        continue;
      active = true;
      // Still for its Delay, then rising over half of it, from the start of
      // its cycle: a vibrato that arrives once the note has spoken
      if(v.lfoTime < l.delay)
        continue;
      const double fade
          = l.delay > 0. ? std::min(1., (v.lfoTime - l.delay) / (0.5 * l.delay)) : 1.;
      target[std::size_t(l.target)]
          += l.depth * fade * v.lfo[std::size_t(i)].tick(l.shape, kCtrl / (l.period * fs));
    }
    v.lfoTime += kCtrl / fs;
    if(!active && !v.modulated)
      return;
    // Brightness in steps of 1/64: each step redesigns the loop's filters
    auto& b = target[std::size_t(LfoTarget::Brightness)];
    b = std::round(b * 64.) / 64.;
    bool moving = active;
    for(std::size_t t = 0; t < target.size(); t++)
    {
      switch(LfoTarget(t))
      {
        case LfoTarget::Level:
        case LfoTarget::Pan:
        case LfoTarget::BowSpeed:
        case LfoTarget::Force:
        case LfoTarget::Buzz:
          v.modStep[t] = (target[t] - v.mod[t]) / kCtrl;
          break;
        default:
          v.mod[t] = target[t];
          v.modStep[t] = 0.;
          break;
      }
      moving = moving || v.mod[t] != 0. || v.modStep[t] != 0.;
    }
    // All off: once the ramps are back at 0, nothing to do per sample
    v.modulated = moving;
  }

  //! The pitch of a voice towards its note, by one control period. The
  //! delay lines follow it sample by sample.
  void glideStep(Voice& v, const Params& p) const noexcept
  {
    if(!glides(p.playMode) || p.glide <= 0.)
    {
      v.pitch = v.target;
      return;
    }
    if(p.glideType == GlideType::Exponential)
    {
      const double a = std::exp(-double(kCtrl) / (fs * std::max(1e-3, p.glide / 3.)));
      v.pitch = v.target + (v.pitch - v.target) * a;
      return;
    }
    // Semitones per Glide: an octave, a whole tone, or the whole interval
    const double span = p.glideType == GlideType::RateTone ? 2.
                        : p.glideType == GlideType::Time   ? v.glideSpan
                                                           : 12.;
    const double step = span * double(kCtrl) / (p.glide * fs);
    const double d = v.target - v.pitch;
    v.pitch = std::abs(d) <= step || step <= 0. ? v.target : v.pitch + std::copysign(step, d);
  }

  void controlVoice(Voice& v, const Params& p) noexcept
  {
    modulate(v, p);
    glideStep(v, p);
    // Snapped to 0 at the end: an exponential never gets there, and every
    // coefficient cache would miss for the rest of the note
    v.kick = v.kick > 1e-4 ? v.kick * v.kickDecay : 0.;

    // Release ramp: about 10 ms
    const double dTarget = v.held || v.sustained ? 0. : 1.;
    const double dStep = double(kCtrl) / (kDampTime * fs);
    v.damp = v.damp < dTarget ? std::min(dTarget, v.damp + dStep)
                              : std::max(dTarget, v.damp - dStep);

    // Bow envelope: up over Bow Attack while held, down over Bow Lift
    // after: the bow's speed and its grip on the string together. It used to
    // fall with a fixed 30 ms time constant, reaching zero 0.28 s later.
    // The bow is off the string once the ramp has reached zero, not as soon
    // as its target does.
    if(v.bowing)
    {
      if(v.held || v.sustained)
        v.bowEnv = std::min(1., v.bowEnv + double(kCtrl) / (p.bowAttack * fs));
      else if(v.bowEnv > 0.)
        v.bowEnv = std::max(0., v.bowEnv - double(kCtrl) / (p.bowLift * fs));
      else if(v.bowLevel <= 0.)
        v.bowing = false;
      // Ramped per sample: in steps every control tick, a 20 ms Bow Attack
      // pushed the string 60 times, a click train at fs / 16 that bass
      // notes did not mask
      v.bowStep = (v.bowEnv - v.bowLevel) / kCtrl;
    }

    const double f0 = voicePitch(v, p);
    const Tone t = tone(v, p);
    if(v.engine == Engine::Struck)
      controlModal(v, p, f0, t);
    else
      controlWaveguide(v, p, f0, t);
  }

  void controlWaveguide(Voice& v, const Params& p, double f0, const Tone& t) noexcept
  {
    // The second polarisation, once it plays, plays to the end of the note:
    // dropped, what it held would leave the sound in one step. Started
    // during a note, it starts as a copy of the first, which leaves the
    // sound as it was until Detune and Spread move them apart; as it was
    // left at the note's start, it would hold nothing, or an older note.
    const bool two = p.detune > 0.01 || p.spread > 0.;
    if(v.firstUpdate)
      v.twoPols = two;
    else if(two && !v.twoPols)
    {
      copyPolarisation(v.pol[0], v.pol[1]);
      v.twoPols = true;
    }
    const double detuneRatio = std::exp2(p.detune / 1200.);
    const auto& cs = channels[std::size_t(v.channel)];
    const bool bowLive = bowed(v.engine);
    double beta = v.position;
    if(bowLive)
    {
      // The bow can move along the string while it plays
      beta = std::clamp(
          p.position + (cs.hasTimbre ? (cs.timbre - 0.5) * 0.3 : 0.)
              + kLfoPosition * v.modOf(LfoTarget::Position),
          0.02, 0.5);
      v.position = std::abs(beta - v.position) > 1e-5 ? v.position + 0.2 * (beta - v.position)
                                                      : beta;
      beta = v.position;
    }

    for(int k = 0; k < (v.twoPols ? 2 : 1); k++)
    {
      auto& pol = v.pol[std::size_t(k)];
      const double f = k == 0 ? f0 : f0 * detuneRatio;
      const double period = fs / f;
      const double w = kTwoPi * f / fs;

      // Nothing moved: the delays are where they should be
      const std::array<double, 10> ctrlKey{
          f,    t.t60, t.ratio, t.stiffness, p.couplingDetune,
          notchK, double(int(notchBody)), notchSize, beta, p.hardness};
      // Nor once the pitch has settled where the designs were not made for
      const bool settled = f == pol.lastF && beta == pol.lastBeta;
      pol.lastF = f;
      pol.lastBeta = beta;
      bool same = !v.firstUpdate && std::abs(ctrlKey[0] / pol.ctrlKey[0] - 1.) < 3e-5
                  && !(settled && f != pol.designF);
      for(std::size_t i = 1; i < ctrlKey.size() && same; i++)
        same = ctrlKey[i] == pol.ctrlKey[i];
      if(same)
      {
        pol.dBStep = pol.dNStep = 0.;
        continue;
      }
      pol.ctrlKey = ctrlKey;

      // The filters and the delay they add follow the pitch from afar while
      // it moves (the tension kick, a bend, a glide): within 3.5 cents, a T60
      // off by 0.2 % and a pitch off by less than half a cent, for a moment.
      // Designed at every control tick of the kick, they took three quarters
      // of a plucked voice's time. Once the pitch holds still, they are
      // designed for it exactly. The delay lines always follow it exactly.
      const std::array<double, 8> designKey{
          t.t60, t.ratio, t.stiffness, p.couplingDetune,
          notchK, double(int(notchBody)), notchSize, p.hardness};
      const bool redesign
          = v.firstUpdate || designKey != pol.designKey
            || (settled ? f != pol.designF : std::abs(f / pol.designF - 1.) > 2e-3);
      if(redesign)
      {
        pol.designF = f;
        pol.designKey = designKey;
        // The bow's corner: 15 (soft hair, Hardness 0) to 60 (hard) times
        // the pitch, as a bow's width is a share of the string's length
        pol.roundA = 1.
                     - std::exp(
                         -kTwoPi * std::min(15. * std::pow(4., p.hardness) * f, 0.4 * fs) / fs);
        if(v.exciter == Exciter::EBow)
        {
          const double s1 = pol.ebowRes.s1, s2 = pol.ebowRes.s2;
          pol.ebowRes = Biquad::bandpass(f, kEbowQ, fs);
          pol.ebowRes.s1 = s1;
          pol.ebowRes.s2 = s2;
          // Over four periods, or 30 ms: a level, not a waveform
          pol.ebowCoef = std::exp(-1. / (std::max(0.03, 4. / f) * fs));
        }

        // Loss, net of what the interpolating reads lose. The bridge side of
        // a plucked string is a whole number of samples: the excitation point
        // does not move while it rings. A bow does.
        const double fhi = std::min(kTopFreq * fs, std::max(4000., 4. * f));
        const double w1 = kTwoPi * fhi / fs;
        pol.wholeBridge = !bowLive;
        double droop0 = lagrangeGain(pol.dN - std::floor(pol.dN), w);
        double droop1 = lagrangeGain(pol.dN - std::floor(pol.dN), w1);
        if(!pol.wholeBridge)
        {
          droop0 *= lagrangeGain(pol.dB - std::floor(pol.dB), w);
          droop1 *= lagrangeGain(pol.dB - std::floor(pol.dB), w1);
        }
        const double lp = pol.loss.lp, lp2 = pol.loss.lp2, lpl = pol.loss.lpl;
        pol.loss = designLossShelf(f, fs, t.t60, t.ratio, fhi, droop0, droop1);
        pol.loss.lp = lp;
        pol.loss.lp2 = lp2;
        pol.loss.lpl = lpl;

        // Dispersion: up to four first-order allpasses, fewer when they would
        // take more than half the loop's delay at f0 (a short loop, a high B).
        // A positive coefficient would compress the partials instead: it only
        // comes out of the fit where the stretch is negligible anyway.
        pol.dispCount = 0;
        // A bowed string a tenth as stiff: the stretch of a plucked one
        // keeps a bow from locking to the fundamental (at the default
        // Stiffness, the bow at 48 kHz sounded around the octave)
        const bool bowedHelmholtz = bowLive && v.exciter == Exciter::Bow;
        if(const double B = inharmonicity(t.stiffness, f) * (bowedHelmholtz ? 0.1 : 1.); B > 1e-6)
        {
          for(int m = kDispStages; m >= 1; m--)
          {
            double a = dispersionCoef(B, f, m, fs);
            if(a >= 0.)
              break;
            Allpass1 ap;
            ap.a = a;
            const double per = ap.phaseDelay(w);
            if(m * per > 0.5 * period)
            {
              if(m > 1)
                continue;
              // One stage, at most half the loop at DC
              const double maxDc = 0.5 * period;
              a = std::max(a, (1. - maxDc) / (1. + maxDc));
            }
            pol.dispCount = m;
            for(auto& d : pol.disp)
              d.a = a;
            break;
          }
        }

        // Bridge coupling
        pol.notchCount = notchProtoCount;
        for(int i = 0; i < notchProtoCount; i++)
        {
          auto& q = pol.notch[std::size_t(i)];
          const double s1 = q.s1, s2 = q.s2;
          q = notchProto[std::size_t(i)];
          q.s1 = s1;
          q.s2 = s2;
        }

        // The pitch is heard in the partials, and a bow locks to all of them
        // at once: compensate the loss where the partials are, weighted as a
        // plucked string's amplitudes are, rather than at f0 alone, which put
        // them up to 25 cents off when the loss's corner sits near f0.
        // A bowed string's Helmholtz motion has a sawtooth's 1/n amplitudes,
        // further up: weighted as a pluck's, bows were up to 14 cents sharp at
        // mid Brightness, 8 now.
        double tau = 0., wsum = 0.;
        // An E-Bow drives the fundamental: weighted as a pluck.
        const bool helmholtz = bowLive && v.exciter == Exciter::Bow;
        const int nMax = helmholtz ? 12 : 6;
        for(int n = 1; n <= nMax && n * f < kTopFreq * fs; n++)
        {
          const double wn = helmholtz ? 1. / n : 1. / (n * n);
          tau += wn * pol.lossDelay(n * w);
          // A bow locks the partials to one period: their stretch too is
          // compensated where they are, or it pushed the bow off the
          // fundamental
          if(helmholtz)
            tau += wn * pol.dispersionDelay(n * w);
          wsum += wn;
        }
        tau /= wsum;
        // Plucked and struck, the dispersion at f0: a stiff string is tuned
        // by its fundamental, its partials above it stretched
        if(!helmholtz)
          tau += pol.dispersionDelay(w);
        // The bridge's allpass at rest
        if(v.engine == Engine::Buzz)
          tau += 1.;
        // The coupling notches. At full Coupling Detune they are compensated
        // at f0 alone: near a body mode that moves every harmonic, its
        // detuning. At 0, not at all: each partial is pulled by the body's
        // loading where it is, most near a resonance, as on a real instrument.
        tau += p.couplingDetune * pol.notchDelay(w);
        pol.tau = tau;
      }
      const double total = std::max(8., period - pol.tau);
      // Each line at least 4 samples: the 8-point reads look 3 back
      const double b = std::clamp(beta, 4. / total, 1. - 4. / total);
      double tB = b * total;
      if(pol.wholeBridge)
      {
        // Set at the note's start; a bend or a slide moves the neck side,
        // as a finger does, unless the string becomes too short for it
        tB = v.firstUpdate ? std::round(tB) : pol.dB;
        tB = std::clamp(tB, 4., std::max(4., std::floor(total - 4.)));
      }
      const double tN = std::max(4., total - tB);
      if(v.firstUpdate)
      {
        pol.dB = tB;
        pol.dN = tN;
        pol.dBStep = pol.dNStep = 0.;
      }
      else
      {
        pol.dBStep = (tB - pol.dB) / kCtrl;
        pol.dNStep = (tN - pol.dN) / kCtrl;
      }
    }
    v.firstUpdate = false;
    // A bowed note as loud as a plucked one at its loudest, at the default
    // controls and the same velocity: it sustains where a pluck decays, and
    // at 0.7 it was 5 dB above it. The E-Bow holds its string at a level of
    // its own, already there.
    v.gain = !bowed(v.engine) ? 0.9 : v.exciter == Exciter::Bow ? 0.4 : 0.7;
  }

  void controlModal(Voice& v, const Params& p, double f0, const Tone& t) noexcept
  {
    // Recompute only when something moved: a bend of less than 0.05 cent,
    // or nothing at all, costs nothing
    const std::array<double, 11> key{
        f0,       t.t60,  t.ratio,
        t.stiffness, p.detune, double(p.modes),
        notchK,   double(int(notchBody)), notchSize,
        v.position, spreadSm};
    // Nor once the pitch has settled where the decays were not computed for
    const bool settled = f0 == v.modalLastF;
    v.modalLastF = f0;
    bool same = !v.firstUpdate && !(settled && f0 != v.decayF);
    for(std::size_t i = 0; i < key.size() && same; i++)
    {
      const double a = key[i], b = v.modalKey[i];
      same = i == 0 ? std::abs(a / b - 1.) < 3e-5 : a == b;
    }
    if(same)
      return;
    v.modalKey = key;
    // The decays follow the pitch within 3.5 cents while it moves, as the
    // waveguide's loss does, and exactly once it settles: an exp per partial
    // at every control tick of the tension kick. The frequencies always
    // follow it exactly.
    const std::array<double, 8> decayKey{
        t.t60, t.ratio, t.stiffness, p.detune, double(p.modes),
        notchK, double(int(notchBody)), notchSize};
    const bool decays
        = v.firstUpdate || decayKey != v.decayKey
          || (settled ? f0 != v.decayF : std::abs(f0 / v.decayF - 1.) > 2e-3);
    if(decays)
    {
      v.decayKey = decayKey;
      v.decayF = f0;
    }
    v.firstUpdate = false;
    // A hammer of a given contact time excites more partials of a low string
    // than of a high one: without this the bass is 25 dB louder than the
    // treble.
    // Above middle C the contact time shrinks with the period, and less is
    // needed.
    v.gain = 0.25 * std::pow(f0 / 261.63, f0 < 261.63 ? 0.8 : 0.5);

    const double B = inharmonicity(t.stiffness, f0);
    const double s0 = kLn1000 / t.t60;
    const double fhi = std::max(4000., 4. * f0);
    const double shi = kLn1000 / (t.t60 * t.ratio);
    const double c3 = fhi > f0 ? (shi - s0) / (fhi * fhi - f0 * f0) : 0.;
    const auto bt = bodyTable(notchBody);
    const bool couple = notchK > 0.;
    const int courses = p.detune > 0.01 ? 2 : 1;
    const double spread = 0.6 * spreadSm;

    auto& m = v.modal;
    int slot = 0;
    for(int c = 0; c < courses; c++)
    {
      const double fc = c == 0 ? f0 : f0 * std::exp2(p.detune / 1200.);
      // Recurrences instead of three sin or cos per partial, which during
      // the tension kick took half of a struck voice's time: e^{j n w1} by
      // repeated rotation, then the stretch's small extra angle by its
      // series; sin(n pi position) by Chebyshev's recurrence
      const double w1 = kTwoPi * fc / fs;
      const double c1 = std::cos(w1), s1 = std::sin(w1);
      double rc = 1., rs = 0.;
      const double twoCosPick = 2. * std::cos(kPi * v.position);
      double pickPrev = 0., pick = std::sin(kPi * v.position);
      for(int n = 1; n <= p.modes; n++)
      {
        if(n > 1)
        {
          const double next = twoCosPick * pick - pickPrev;
          pickPrev = pick;
          pick = next;
        }
        const double r0 = rc;
        rc = r0 * c1 - rs * s1;
        rs = r0 * s1 + rs * c1;
        const double fn = n * fc * std::sqrt((1. + B * n * n) / (1. + B));
        if(fn >= kTopFreq * fs)
          break;
        const std::size_t k = std::size_t(slot);
        if(decays)
        {
          double sigma = s0 + c3 * std::max(0., fn * fn - f0 * f0);
          if(couple)
          {
            // Partials near a body mode lose energy into it
            for(int i = 0; i < std::min(bt.count, kNotches); i++)
            {
              const double fb = bt.modes[std::size_t(i)].f / notchSize;
              const double bw = fb / bt.modes[std::size_t(i)].q;
              const double x = (fn - fb) / bw;
              sigma += notchK * bt.modes[std::size_t(i)].gain * 20. / (1. + x * x);
            }
          }
          m.rad[k] = std::exp(-sigma / fs);
        }
        const double rad = m.rad[k];
        const double w = kTwoPi * fn / fs;
        double cw, sw;
        if(const double x = w - n * w1; std::abs(x) < 0.25)
        {
          // To 1e-11 at |x| = 0.25
          const double x2 = x * x;
          const double sx = x * (1. - x2 / 6. * (1. - x2 / 20. * (1. - x2 / 42.)));
          const double cx = 1. - x2 / 2. * (1. - x2 / 12. * (1. - x2 / 30. * (1. - x2 / 56.)));
          cw = rc * cx - rs * sx;
          sw = rs * cx + rc * sx;
        }
        else
        {
          cw = std::cos(w);
          sw = std::sin(w);
        }
        // Keep the state when the partial already rings: a bend glides it
        m.cr[k] = rad * cw;
        m.ci[k] = rad * sw;
        // Plaits' attenuation towards Nyquist, at 48 kHz: the same partials
        // at any rate
        const double nyq = std::max(0., 1. - fn / 24000.);
        m.ex[k] = pick * nyq;
        // Odd and even partials to either side, as two pickups would
        const double side = (n % 2 ? 1. : -1.) * (c == 0 ? 1. : -1.);
        m.wl[k] = 0.5 * (1. + spread * side);
        m.wr[k] = 0.5 * (1. - spread * side);
        slot++;
      }
    }
    for(int k = slot; k < m.count; k++)
      m.zr[std::size_t(k)] = m.zi[std::size_t(k)] = 0.;
    m.count = slot;
  }

  // ---- Audio rate -------------------------------------------------------

  //! The voice's string into outL / outR; with `heard`, its excitation into
  //! excL / excR
  void tickVoice(
      Voice& v, const Params& p, bool heard, double& outL, double& outR, double& excL,
      double& excR) noexcept
  {
    v.pressure += pressCoef * (rawPressure(v) - v.pressure);
    if(v.modulated)
      for(std::size_t t = 0; t < v.mod.size(); t++)
        v.mod[t] += v.modStep[t];
    double l = 0., r = 0., x = 0.;
    if(v.engine == Engine::Struck)
      tickModal(v, l, r, x);
    else
      tickWaveguide(v, p, heard, l, r, x);

    l *= v.gain;
    r *= v.gain;
    x *= v.excGain;

    // Safety: a voice that blew up is silenced and reset, alone
    if(!finite(l) || !finite(r) || std::abs(l) >= 50. || std::abs(r) >= 50.
       || !finite(x) || std::abs(x) >= 50.) [[unlikely]]
    {
      v = resetVoice(v);
      return;
    }

    if(v.state == Voice::State::Stealing)
    {
      v.stealGain -= 1. / (kStealTime * fs);
      if(v.stealGain <= 0.)
      {
        const bool pend = v.pending, sustained = v.pendingSustained;
        const int n = v.pendingNote, c = v.pendingChannel, line = v.line;
        const double vel = v.pendingVelocity, from = v.pendingFrom;
        v = resetVoice(v);
        if(pend)
        {
          start(v, n, c, vel, p, from);
          v.sustained = sustained;
          v.line = line;
        }
        return;
      }
      l *= v.stealGain;
      r *= v.stealGain;
      x *= v.stealGain;
    }

    const double a = std::max(std::abs(l), std::abs(r));
    v.env = a > v.env ? a : v.env * envRelease();
    v.age++;

    // Retire a voice nothing excites any more once it is inaudible
    if(v.state == Voice::State::Active && !v.bowing && !v.exc.active()
       && !v.hammer.active && v.env < 1e-5 && v.age > std::int64_t(kRetireAge * fs))
    {
      v = resetVoice(v);
      return;
    }

    // After the level follower: a tremolo's troughs must not retire a voice
    double xl = x, xr = x;
    if(v.modulated)
    {
      if(const double lv = v.modOf(LfoTarget::Level); lv != 0.)
      {
        const double g = std::exp2(kLfoLevelOctaves * lv);
        l *= g;
        r *= g;
        xl = xr = x * g;
      }
      if(const double pan = std::clamp(v.modOf(LfoTarget::Pan), -1., 1.); pan != 0.)
      {
        l *= std::min(1., 1. - pan);
        r *= std::min(1., 1. + pan);
        xl *= std::min(1., 1. - pan);
        xr *= std::min(1., 1. + pan);
      }
    }

    outL += l;
    outR += r;
    excL += xl;
    excR += xr;
  }

  double envRelease() const noexcept { return 1. - 1. / (kEnvTime * fs); }

  void tickModal(Voice& v, double& l, double& r, double& x) noexcept
  {
    double in = v.exc.tick(rng);
    in += v.hammer.tick();
    x = in;
    v.modal.tick(in, l, r);
    if((v.age & 1023) == 0)
      v.modal.flushDenormals();
  }

  void tickWaveguide(
      Voice& v, const Params& p, bool heard, double& l, double& r, double& x) noexcept
  {
    const double e = v.exc.tick(rng);
    x = e;
    const bool ebow = v.exciter == Exciter::EBow;

    // Bow: speed, pressure and rosin
    double vBow = 0., fn = 0., v0 = 0., drive = 0., slope = 0., offset = 0., rosin = 0.;
    // What the bow or the E-Bow gives the string, summed over the
    // polarisations, and how much of the time the bow slides on it
    double bowIn = 0., sliding = 0.;
    // Bow is STK's table, Friction the friction law
    const bool classic = v.engine == Engine::Bow;
    if(v.bowing)
    {
      v.bowLevel = std::clamp(v.bowLevel + v.bowStep, 0., 1.);
      double press = 0.;
      const bool hasPress = pressureOf(v, press);
      const Pressure dest = pressureDestination(v, p);
      double speed = p.bowSpeed * std::max(0., 1. + v.modOf(LfoTarget::BowSpeed));
      double force = std::clamp(
          p.force * (1. - p.velForce + p.velForce * v.velocity)
              + kLfoForce * v.modOf(LfoTarget::Force),
          0., 1.);
      if(hasPress && dest == Pressure::BowSpeed)
        speed *= 0.2 + 1.6 * press;
      if(hasPress && dest == Pressure::Force)
        force = std::clamp(force * (0.3 + 1.4 * press), 0., 1.);
      if(ebow)
        drive = (0.024 + 0.18 * force) * v.bowLevel;
      else if(classic)
      {
        vBow = (0.03 + 0.22 * speed) * v.bowLevel;
        slope = 5. - 4. * force;
        offset = 0.9 - 0.3 * p.hardness;
      }
      else
      {
        // Force through Schelleng's window: the most a bow can press at this
        // speed and position before the string stops returning to it,
        // vb / ((mus - mud) beta); the knob spans 15 to 80 % of it: from a
        // light, airy surface sound through the Helmholtz motion, in its
        // middle at any speed, position and pitch, to a raucous crunch at
        // the top. Bow Speed sets the loudness, Force the timbre.
        const double vbFull = 0.03 + 0.22 * speed;
        vBow = vbFull * v.bowLevel;
        if(force != v.bowForce || v.position != v.bowPosition)
        {
          // A pow and a division: only when the force or the bow moves
          v.bowForce = force;
          v.bowPosition = v.position;
          v.bowShare = 0.15 * std::pow(0.8 / 0.15, force)
                       / ((BowFriction::kMuS - BowFriction::kMuD) * v.position);
        }
        fn = vbFull * v.bowShare;
        // A bow lifting off takes its pressure away with its speed: at full
        // grip, a slowing bow clamped the string where it touched it, and
        // let go at once when it stopped, a detuned swell after the note
        if(!(v.held || v.sustained))
          fn *= v.bowLevel;
        // Hardness is the rosin: how sharply friction falls as the string
        // slides, from smooth to gritty
        v0 = vbFull * (0.4 - 0.3 * p.hardness);
      }
      // The rosin, heard on the slip: louder as the bow is fast and pressed
      // and as Noise rises, brighter as it is harder. An E-Bow touches
      // nothing.
      if(heard && !ebow)
      {
        v.hissRng = v.hissRng * 1664525u + 1013904223u;
        const double white = double(v.hissRng >> 8) * (2. / 16777216.) - 1.;
        v.hissLp += hissCoef * (white - v.hissLp);
        rosin = hissNorm * p.noise * (0.03 + 0.22 * speed) * v.bowLevel * (0.3 + 0.7 * force)
                * v.hissLp;
      }
    }

    const double buzz = v.engine == Engine::Buzz
                            ? std::clamp(p.buzz + kLfoBuzz * v.modOf(LfoTarget::Buzz), 0., 1.)
                            : 0.;
    const int npol = v.twoPols ? 2 : 1;
    double out[2]{0., 0.};
    for(int k = 0; k < npol; k++)
    {
      auto& pol = v.pol[std::size_t(k)];
      pol.dB += pol.dBStep;
      pol.dN += pol.dNStep;

      const double bridgeOut = pol.bridge.read(pol.dB, pol.bridgeRead);
      const double nutOut = pol.neck.read(pol.dN, pol.neckRead);
      double atBridge = bridgeOut;
      if(v.engine == Engine::Buzz)
      {
        // Buzz: the string wraps onto a curved bridge as it swings, which
        // changes its length with its amplitude: the jawari of a sitar or a
        // tanpura. As a first-order allpass whose angle follows the wave
        // (Pierce and Van Duyne, JASA 1997; Faust's allpassnn, as Tambura
        // uses it): a rotation of the input and the state, lossless whatever
        // the angle does, so the bridge moves energy up the spectrum and
        // takes none. Shortening the delay line's read instead, by up to 17
        // samples from one sample to the next, damped the string by 13 to
        // 25 dB in 0.3 s. At rest, one sample of delay. Driven by a
        // displacement estimate, whose offset after a pluck held it off
        // rest, it detuned the note by up to a semitone.
        const double th = std::clamp(buzz * kJawari * bridgeOut, -1.2, 1.2);
        const double sn = th - th * th * th / 6.;
        const double cs = std::sqrt(1. - sn * sn);
        const double w = cs * atBridge - sn * pol.jaw;
        atBridge = sn * atBridge + cs * pol.jaw;
        pol.jaw = w;
      }
      const double bridgeRefl = -pol.filters(atBridge);
      const double nutRefl = -nutOut;
      const double vString = bridgeRefl + nutRefl;

      double newVel = e * (npol == 2 ? v.split[k] * 1.25 : 1.);
      if(vBow > 0.)
      {
        if(classic)
        {
          // Its grip fades as the bow lifts
          const double dv = vBow - vString;
          const double grip = v.held || v.sustained ? 1. : v.bowLevel;
          const double refl = bowTable(dv, slope, offset);
          bowIn += grip * dv * refl;
          newVel += grip * dv * refl;
          // The table's reflection is at its top while the bow holds the
          // string, falls as it lets it slide
          sliding += 1. - refl / 0.98;
        }
        else
        {
          const double push = pol.friction.tick(vBow, vString, fn, v0);
          pol.bowRound += pol.roundA * (push - pol.bowRound);
          bowIn += pol.bowRound;
          newVel += pol.bowRound;
          sliding += pol.friction.slipping ? 1. : 0.;
        }
      }
      if(drive > 0.)
      {
        // What an E-Bow's pickup coil hears is the string near its
        // fundamental, and that is what its driver pushes back: fed back
        // whole, through a saturating gain, the string locked to its 3rd to
        // 5th partials, 20 to 60 dB above the fundamental. A real E-Bow also
        // regulates its drive on the string's level: without that, the
        // feedback grows until the loop's backstop clamp.
        const double y = 30. * pol.ebowRes.tick(vString);
        const double sq = vString * vString;
        pol.ebowEnv = sq + pol.ebowCoef * (pol.ebowEnv - sq);
        const double agc = std::clamp(1. - std::sqrt(pol.ebowEnv) / kEbowTarget, 0., 1.);
        // Its driver is a magnet: it pulls harder than it lets go, which
        // gives the sustained tone even partials as well as odd ones
        const double sat = y / (1. + std::abs(y));
        const double pull = drive * agc * (sat + kEbowAsym * sat * sat);
        bowIn += pull;
        newVel += pull;
      }

      pol.neck.write(std::clamp(bridgeRefl + newVel, -8., 8.));
      pol.bridge.write(std::clamp(nutRefl + newVel, -8., 8.));
      out[k] = bridgeOut;
    }
    if(npol == 1)
      out[1] = out[0];
    // A bow is heard as what it does to the string: the slip once a period,
    // a pitched buzz, and the rosin's noise while it slides (Chafe's pulsed
    // noise), not a steady hiss
    if(heard)
      x += (bowIn + rosin * sliding) / npol;

    const double s = spreadSm;
    l = out[0] * (1. + s) * 0.5 + out[1] * (1. - s) * 0.5;
    r = out[1] * (1. + s) * 0.5 + out[0] * (1. - s) * 0.5;
  }
};
}
