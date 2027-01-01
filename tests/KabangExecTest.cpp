// Kabang through score's execution: a sample loaded with the document or
// while it plays gets the stretchers of its voices off the audio thread, from
// prepare() or from the processor's worker, and plays pitched.
#include <Kabang/Kabang.hpp>
#include <Kabang/Minibang.hpp>

#include <Process/Dataflow/Port.hpp>
#include <Process/Dataflow/WidgetInlets.hpp>

#include <Scenario/Document/Interval/IntervalExecution.hpp>
#include <Scenario/Document/Interval/IntervalModel.hpp>

#include <Execution/BaseScenarioComponent.hpp>
#include <Execution/DocumentPlugin.hpp>

#include <score/document/DocumentInterface.hpp>

#include <core/document/Document.hpp>

#include <ossia/dataflow/data_copy.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/detail/thread.hpp>

#include <QApplication>
#include <QDataStream>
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
constexpr auto kMinibang = "686cb911-42ad-4bc6-a058-1962e746367f";
constexpr auto kKabang = "d6cd303e-c851-4655-806e-6c344cade2ae";

//! A mono 16-bit WAV: one second of a 500 Hz sine
void writeWav(const QString& path, int rate)
{
  QFile f{path};
  REQUIRE(f.open(QIODevice::WriteOnly));
  QDataStream s{&f};
  s.setByteOrder(QDataStream::LittleEndian);
  const quint32 frames = quint32(rate);
  f.write("RIFF");
  s << quint32(36 + frames * 2);
  f.write("WAVEfmt ");
  s << quint32(16) << quint16(1) << quint16(1) << quint32(rate) << quint32(rate * 2)
    << quint16(2) << quint16(16);
  f.write("data");
  s << quint32(frames * 2);
  for(quint32 i = 0; i < frames; i++)
    s << qint16(8000. * std::sin(2. * M_PI * 500. * i / rate));
}

//! The first control of that name: the first drum's
Process::ControlInlet& control(Process::ProcessModel& p, const QString& name)
{
  for(auto* port : p.inlets())
    if(auto* c = qobject_cast<Process::ControlInlet*>(port); c && c->name() == name)
      return *c;
  FAIL("no control named " << name.toStdString());
  throw;
}

void runCommands(Execution::DocumentPlugin& plug)
{
  ossia::set_thread_pinned(ossia::thread_type::Audio, 0);
  plug.runAllCommands();
  ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
}

struct Running
{
  Execution::DocumentPlugin& plug;
  std::shared_ptr<ossia::graph_node> node;
  static constexpr int block = 64;
  int64_t frame{};

  template <typename Synth = kbng::Kabang>
  Synth& object()
  {
    return static_cast<oscr::safe_node<Synth>&>(*node).impl.effect;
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

  void note2(int n, uint16_t vel)
  {
    midi().messages.push_back(libremidi::ump_events::note_on(0, 0, uint8_t(n), vel));
  }

  //! `blocks` blocks; the peak of the left channel
  double run(int blocks)
  {
    runCommands(plug);
    auto& st = *plug.context().execState;
    constexpr double fps = ossia::flicks_per_second<double>;
    double peak = 0.;
    for(int b = 0; b < blocks; b++)
    {
      ossia::token_request tk{};
      tk.prev_date = ossia::time_value{int64_t(double(frame) * fps / st.sampleRate)};
      tk.date = ossia::time_value{int64_t(double(frame + block) * fps / st.sampleRate)};
      tk.start_sample = 0;
      tk.length_sample = block;
      tk.speed = 1.;
      for(auto* out : node->root_outputs())
        out->visit(ossia::clear_data{});
      ossia::set_thread_pinned(ossia::thread_type::Audio, 0);
      node->run(tk, ossia::exec_state_facade{&st});
      ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
      frame += block;
      midi().messages.clear();
      auto& a = *node->root_outputs()[0]->target<ossia::audio_port>();
      for(int i = 0; i < block; i++)
        peak = std::max(peak, std::abs(a.channel(0)[std::size_t(i)]));
    }
    return peak;
  }
};

template <typename Before, typename F>
void withSampler(const char* uuid, Before&& before, F&& f)
{
  score::test::run_in_app([&](const score::GUIApplicationContext& ctx) {
    auto* doc = score::test::new_document(ctx);
    REQUIRE(doc);
    auto* proc = score::test::add_process(*doc, uuid, {});
    if(!proc)
      SKIP("Sampler is not built");
    before(*proc);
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

template <typename Before, typename F>
void withKabang(Before&& before, F&& f)
{
  withSampler(kKabang, before, f);
}

void playPitched(Process::ProcessModel& proc, Running& r)
{
  control(proc, "Pitch").setValue(2.f);
  control(proc, "Amp. Env").setValue(false);
  r.run(1);
  auto& sample = r.object().inputs.s1.sample;
  r.note(38, 100);
  CHECK(r.run(64) > 0.01);
  REQUIRE(!sample.voices.empty());
  CHECK(sample.voices.back()->stretched);
  CHECK(std::abs(sample.voices.back()->rubberBand->getPitchScale() - 2.) < 1e-6);
}
}

TEST_CASE("Kabang: a sample of the document has its stretchers from the start",
          "[synthimi][kabang]")
{
  QTemporaryDir dir;
  const QString wav = dir.filePath("drum.wav");
  writeWav(wav, 48000);
  withKabang(
      [&](Process::ProcessModel& proc) { control(proc, "Drum").setValue(wav.toStdString()); },
      [&](Process::ProcessModel& proc, Running& r) {
    auto& sample = r.object().inputs.s1.sample;
    REQUIRE(sample.channels() == 1);
    CHECK(sample.has_stretchers());
    CHECK(!r.object().inputs.s2.sample.has_stretchers());
    playPitched(proc, r);
  });
}

TEST_CASE("Kabang: a hit sounds at the level of its velocity, of MIDI 1 or 2",
          "[synthimi][kabang]")
{
  QTemporaryDir dir;
  const QString wav = dir.filePath("drum.wav");
  writeWav(wav, 48000);
  withKabang(
      [&](Process::ProcessModel& proc) { control(proc, "Drum").setValue(wav.toStdString()); },
      [&](Process::ProcessModel&, Running& r) {
    auto& sample = r.object().inputs.s1.sample;
    // The peak of a hit once it is alone, then its end
    auto hit = [&](auto&& send) {
      send();
      r.run(16);
      const double peak = r.run(64);
      r.run(800);
      REQUIRE(sample.voices.empty());
      return peak;
    };
    const double full = hit([&] { r.note(38, 127); });
    REQUIRE(full > 0.01);
    CHECK(std::abs(hit([&] { r.note(38, 32); }) / full - 32. / 127.) < 5e-3);
    CHECK(std::abs(hit([&] { r.note2(38, 0xFFFF); }) / full - 1.) < 5e-3);
    CHECK(std::abs(hit([&] { r.note2(38, 0x8000); }) / full - 64. / 127.) < 5e-3);
  });
}

TEST_CASE("Kabang: a sample loaded while it plays gets its stretchers from the worker",
          "[synthimi][kabang]")
{
  QTemporaryDir dir;
  const QString wav = dir.filePath("drum.wav");
  writeWav(wav, 48000);
  withKabang([](Process::ProcessModel&) {}, [&](Process::ProcessModel& proc, Running& r) {
    auto& sample = r.object().inputs.s1.sample;
    r.run(4);
    CHECK(!sample.has_stretchers());

    control(proc, "Drum").setValue(wav.toStdString());
    QElapsedTimer t;
    t.start();
    while(!sample.has_stretchers() && t.elapsed() < 10000)
    {
      QApplication::processEvents();
      r.run(1);
      QThread::msleep(1);
    }
    REQUIRE(sample.channels() == 1);
    REQUIRE(sample.has_stretchers());
    playPitched(proc, r);
  });
}

TEST_CASE("Minibang: the Play Mode inlet switches a running sampler to legato",
          "[synthimi][minibang]")
{
  QTemporaryDir dir;
  const QString wav = dir.filePath("sample.wav");
  writeWav(wav, 48000);
  withSampler(
      kMinibang,
      [&](Process::ProcessModel& proc) { control(proc, "Drum").setValue(wav.toStdString()); },
      [&](Process::ProcessModel& proc, Running& r) {
    auto& voices = r.object<kbng::Minibang>().inputs.s1.sample.voices;
    auto& mode = control(proc, "Play Mode");
    CHECK(mode.value() == ossia::value{0});
    r.note(38, 100);
    r.note(38, 100);
    CHECK(r.run(16) > 0.01);
    REQUIRE(voices.size() == 2);
    mode.setValue(int(kbng::Minibang::PlayMode::Legato));
    r.run(1);
    r.note(38, 100);
    CHECK(r.run(32) > 0.01);
    REQUIRE(voices.size() == 1);
    auto* line = voices.back();
    r.note(50, 100);
    CHECK(r.run(64) > 0.01);
    REQUIRE(voices.size() == 1);
    CHECK(voices.back() == line);
    CHECK(line->rubberBand->getPitchScale() == 2.);
    r.note(50, 0);
    r.run(1);
    CHECK(line->rubberBand->getPitchScale() == 1.);
  });
}
