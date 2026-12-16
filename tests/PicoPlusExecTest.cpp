// PicoPlus through score's execution, as the user plays it: controls set on
// the process as the inspector sets them, MIDI into its inlet, audio out of
// its node; a sound file loaded while it plays, analysed by the processor's
// worker on score's thread pool and played back.
#include <PicoPlus/PicoPlus.hpp>

#include <Process/Dataflow/Port.hpp>
#include <Process/Dataflow/WidgetInlets.hpp>
#include <Process/Preset.hpp>
#include <Process/ProcessList.hpp>

#include <Scenario/Document/Interval/IntervalExecution.hpp>
#include <Scenario/Document/Interval/IntervalModel.hpp>

#include <Execution/BaseScenarioComponent.hpp>
#include <Execution/DocumentPlugin.hpp>

#include <score/document/DocumentInterface.hpp>

#include <core/document/Document.hpp>

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/detail/thread.hpp>

#include <QApplication>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>

#include <Crousti/Executor.hpp>
#include <Crousti/ProcessModel.hpp>
#include <catch2/catch_test_macros.hpp>
#include <libremidi/ump_events.hpp>
#include <score_test/App.hpp>
#include <score_test/Document.hpp>
#include <score_test/Project.hpp>

#include <cmath>
#include <vector>

namespace
{
constexpr auto kUuid = "5d0b6b9e-8f3c-4a71-b2e6-3c9a1f7e4d28";
const score::GUIApplicationContext* current{};

Process::ControlInlet& control(Process::ProcessModel& p, const QString& name)
{
  for(auto* port : p.inlets())
    if(auto* c = qobject_cast<Process::ControlInlet*>(port); c && c->name() == name)
      return *c;
  FAIL("no control named " << name.toStdString());
  throw;
}

QString presetDir()
{
  if(auto env = qEnvironmentVariable("PICOPLUS_PRESET_DIR"); !env.isEmpty())
    return env;
  return QDir::homePath() + "/Documents/ossia/score/packages/default/Presets/PicoPlus";
}

void runCommands(Execution::DocumentPlugin& plug)
{
  ossia::set_thread_pinned(ossia::thread_type::Audio, 0);
  plug.runAllCommands();
  ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
}

//! A mono 16-bit WAV, `seconds` long: hz, and its octave at `octave` of it
void writeWav(const QString& path, int rate, double seconds, double hz = 220., double octave = 0.5)
{
  QFile f{path};
  REQUIRE(f.open(QIODevice::WriteOnly));
  QDataStream s{&f};
  s.setByteOrder(QDataStream::LittleEndian);
  const quint32 frames = quint32(rate * seconds);
  f.write("RIFF");
  s << quint32(36 + frames * 2);
  f.write("WAVEfmt ");
  s << quint32(16) << quint16(1) << quint16(1) << quint32(rate) << quint32(rate * 2)
    << quint16(2) << quint16(16);
  f.write("data");
  s << quint32(frames * 2);
  for(quint32 i = 0; i < frames; i++)
  {
    const double t = double(i) / rate;
    s << qint16(10000. * std::sin(2. * M_PI * hz * t)
                + 10000. * octave * std::sin(2. * M_PI * 2. * hz * t));
  }
}

//! The process's node in the document's execution, run block by block
struct Running
{
  Execution::DocumentPlugin& plug;
  std::shared_ptr<ossia::graph_node> node;
  static constexpr int block = 64;
  int64_t frame{};

  picoplus::PicoPlus& object()
  {
    return static_cast<oscr::safe_node<picoplus::PicoPlus>&>(*node).impl.effect;
  }

  ossia::midi_port& midi()
  {
    for(auto* in : node->root_inputs())
      if(auto* m = in->target<ossia::midi_port>())
        return *m;
    FAIL("no MIDI inlet");
    throw;
  }

  void note(int n, int vel)
  {
    libremidi::midi1_to_midi2 conv;
    const uint8_t bytes[3]{uint8_t(vel > 0 ? 0x90 : 0x80), uint8_t(n), uint8_t(vel)};
    conv.convert_packets(bytes, 3, 0, [&](const libremidi::ump& u) {
      midi().messages.push_back(u);
      return std::errc{};
    });
  }

  //! `seconds` of the left channel
  std::vector<double> run(double seconds)
  {
    runCommands(plug);
    auto& st = *plug.context().execState;
    std::vector<double> out;
    const int blocks = std::max(1, int(seconds * st.sampleRate / block));
    constexpr double fps = ossia::flicks_per_second<double>;
    for(int b = 0; b < blocks; b++)
    {
      ossia::token_request tk{};
      tk.prev_date = ossia::time_value{int64_t(double(frame) * fps / st.sampleRate)};
      tk.date = ossia::time_value{int64_t(double(frame + block) * fps / st.sampleRate)};
      tk.start_sample = 0;
      tk.length_sample = block;
      tk.speed = 1.;
      ossia::set_thread_pinned(ossia::thread_type::Audio, 0);
      node->run(tk, ossia::exec_state_facade{&st});
      ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
      frame += block;
      midi().messages.clear();
      auto& a = *node->root_outputs()[0]->target<ossia::audio_port>();
      REQUIRE(a.channels() == 2);
      out.insert(out.end(), a.channel(0).begin(), a.channel(0).begin() + block);
    }
    return out;
  }
};

template <typename F>
void withPicoPlus(F&& f)
{
  score::test::run_in_app([&](const score::GUIApplicationContext& ctx) {
    current = &ctx;
    auto* doc = score::test::new_document(ctx);
    REQUIRE(doc);
    auto* proc = score::test::add_process(*doc, kUuid, {});
    if(!proc)
      SKIP("PicoPlus is not built");
    auto& plug = doc->context().plugin<Execution::DocumentPlugin>();
    plug.reload(true, score::test::base_interval(*doc));
    runCommands(plug);
    REQUIRE(plug.context().execState);
    plug.context().execState->bufferSize = Running::block;
    REQUIRE(plug.baseScenario());
    auto& procs = plug.baseScenario()->baseInterval().processes();
    auto it = procs.find(proc->id());
    REQUIRE(it != procs.end());
    REQUIRE(it->second->node);
    Running r{plug, it->second->node};
    f(*proc, r);
  });
}

//! The amplitude of f in x over [t0, t1], Hann-windowed
double amplitude(const std::vector<double>& x, double fs, double f, double t0, double t1)
{
  const auto a = std::size_t(t0 * fs), b = std::min(x.size(), std::size_t(t1 * fs));
  double re = 0., im = 0., ws = 0.;
  for(auto i = a; i < b; i++)
  {
    const double w = 0.5 - 0.5 * std::cos(2. * M_PI * double(i - a) / double(b - a));
    re += w * x[i] * std::cos(2. * M_PI * f * double(i) / fs);
    im -= w * x[i] * std::sin(2. * M_PI * f * double(i) / fs);
    ws += w;
  }
  return 2. * std::hypot(re, im) / ws;
}
}

TEST_CASE("PicoPlus: a note through score, its drawing set from its control",
          "[synthimi][picoplus]")
{
  withPicoPlus([](Process::ProcessModel& proc, Running& r) {
    // The defaults: a saw through a low-pass
    r.note(57, 100);
    auto x = r.run(0.5);
    const double fs = r.object().synth.sampleRate();
    CHECK(amplitude(x, fs, 220., 0.2, 0.5) > 1e-3);
    CHECK(amplitude(x, fs, 440., 0.2, 0.5) > 1e-3);
    r.note(57, 0);
    r.run(1.0);

    // As the inspector sets them: a combo box's index; a drawing's bars, a
    // list of floats: the third harmonic alone
    control(proc, "A Bank").setValue(int(picoplus::SourceId::Draw));
    control(proc, "Filter").setValue(int(picoplus::FilterMode::Off));
    std::vector<ossia::value> bars(picoplus::kDrawBars, ossia::value{0.f});
    bars[2] = 1.f;
    control(proc, "A Draw").setValue(bars);
    r.run(0.01);
    REQUIRE(r.object().inputs.a_bank.value == picoplus::SourceId::Draw);
    REQUIRE(r.object().inputs.a_draw.value.size() == std::size_t(picoplus::kDrawBars));
    r.note(57, 100);
    x = r.run(0.5);
    const double third = amplitude(x, fs, 660., 0.2, 0.5);
    INFO("660 Hz " << third << ", 220 Hz " << amplitude(x, fs, 220., 0.2, 0.5));
    CHECK(third > 1e-3);
    CHECK(amplitude(x, fs, 220., 0.2, 0.5) < third * 1e-3);
    CHECK(amplitude(x, fs, 440., 0.2, 0.5) < third * 1e-3);
  });
}

TEST_CASE("PicoPlus: a sound file loaded while it plays is analysed and played",
          "[synthimi][picoplus]")
{
  QTemporaryDir dir;
  const QString wav = dir.filePath("a3.wav");
  writeWav(wav, 44100, 1.5);
  withPicoPlus([&](Process::ProcessModel& proc, Running& r) {
    control(proc, "A Bank").setValue(int(picoplus::SourceId::Sample));
    control(proc, "Filter").setValue(int(picoplus::FilterMode::Off));
    control(proc, "Pitch Keep").setValue(0.f);
    // Both harmonics in the middle: the left channel alone is measured
    control(proc, "Width").setValue(0.f);
    r.run(0.05);
    CHECK(r.object().sampleState(0) == picoplus::LiveMessage::None);

    control(proc, "Sample A").setValue(wav.toStdString());
    QElapsedTimer t;
    t.start();
    while(r.object().sampleState(0) != picoplus::LiveMessage::Ready && t.elapsed() < 20000)
    {
      QApplication::processEvents();
      r.run(0.01);
      QThread::msleep(1);
    }
    REQUIRE(r.object().sampleState(0) == picoplus::LiveMessage::Ready);
    const auto* an = r.object().synth.currentAnalysis(0);
    REQUIRE(an);
    CHECK(an->root == 57);
    CHECK(an->pitched);
    CHECK(an->frames == int(std::floor((1.5 * 44100 - 1) / 441.)) + 1);

    // Played an octave up: its two harmonics, the second at half the first
    r.note(69, 100);
    const auto x = r.run(0.6);
    const double fs = r.object().synth.sampleRate();
    const double h1 = amplitude(x, fs, 440., 0.3, 0.6), h2 = amplitude(x, fs, 880., 0.3, 0.6);
    INFO("440 Hz " << h1 << ", 880 Hz " << h2);
    CHECK(h1 > 1e-3);
    CHECK(std::abs(20. * std::log10(h2 / h1) - 20. * std::log10(0.5)) < 0.5);
  });
}

TEST_CASE("PicoPlus: a preset from the library sets its controls and plays",
          "[synthimi][picoplus]")
{
  withPicoPlus([](Process::ProcessModel& proc, Running& r) {
    auto& processes = current->interfaces<Process::ProcessFactoryList>();
    QFile f{presetDir() + "/Risset Bell.scp"};
    if(!f.open(QIODevice::ReadOnly))
      SKIP("no preset Risset Bell in " << presetDir().toStdString());
    const auto preset = Process::Preset::fromJson(processes, f.readAll());
    REQUIRE(preset);
    proc.loadPreset(*preset);
    r.run(0.01);
    auto& in = r.object().inputs;
    CHECK(in.a_bank.value == picoplus::SourceId::Bell);
    CHECK(in.phase.value == picoplus::PhaseMode::Random);
    CHECK(std::abs(in.decay_tilt.value - 0.6f) < 1e-4f);
    CHECK(std::abs(in.a_decay.value - 6.f) < 1e-4f);
    // Risset's bell at A3: its partial at 0.56 f0, ringing
    r.note(57, 100);
    const auto x = r.run(1.0);
    const double fs = r.object().synth.sampleRate();
    CHECK(amplitude(x, fs, 220. * 0.56, 0.5, 1.0) > 1e-3);
  });
}

TEST_CASE("PicoPlus: two sound files, one per source, morphed", "[synthimi][picoplus]")
{
  // A: A3 and its octave at half; B: A4 alone. Each plays at the note.
  QTemporaryDir dir;
  const QString a = dir.filePath("a.wav"), b = dir.filePath("b.wav");
  writeWav(a, 44100, 1.5, 220., 0.5);
  writeWav(b, 48000, 1.0, 440., 0.);
  withPicoPlus([&](Process::ProcessModel& proc, Running& r) {
    control(proc, "A Bank").setValue(int(picoplus::SourceId::Sample));
    control(proc, "B Bank").setValue(int(picoplus::SourceId::Sample));
    control(proc, "Filter").setValue(int(picoplus::FilterMode::Off));
    control(proc, "Pitch Keep").setValue(0.f);
    control(proc, "Width").setValue(0.f);
    control(proc, "Morph").setValue(0.5f);
    // Both read in their middle: Frame is the place in a file
    control(proc, "A Frame").setValue(0.5f);
    control(proc, "B Frame").setValue(0.5f);
    control(proc, "Sample A").setValue(a.toStdString());
    control(proc, "Sample B").setValue(b.toStdString());
    QElapsedTimer t;
    t.start();
    auto ready = [&] {
      return r.object().sampleState(0) == picoplus::LiveMessage::Ready
             && r.object().sampleState(1) == picoplus::LiveMessage::Ready;
    };
    while(!ready() && t.elapsed() < 20000)
    {
      QApplication::processEvents();
      r.run(0.01);
      QThread::msleep(1);
    }
    REQUIRE(ready());
    CHECK(r.object().synth.currentAnalysis(0)->root == 57);
    CHECK(r.object().synth.currentAnalysis(1)->root == 69);

    // Half of each: the fundamentals add, A's octave is halved. Each file at
    // the banks' level: A's two harmonics 1 and 1/2 of 0.632, B's 0.707
    r.note(57, 100);
    const auto x = r.run(0.6);
    const double fs = r.object().synth.sampleRate();
    const double h1 = amplitude(x, fs, 220., 0.3, 0.6), h2 = amplitude(x, fs, 440., 0.3, 0.6);
    const double want = 20. * std::log10(0.5 * 0.3162 / (0.5 * 0.6325 + 0.5 * 0.7071));
    INFO("220 Hz " << h1 << ", 440 Hz " << h2 << ": " << 20. * std::log10(h2 / h1)
                   << " dB, want " << want);
    CHECK(std::abs(20. * std::log10(h2 / h1) - want) < 0.5);
  });
}
