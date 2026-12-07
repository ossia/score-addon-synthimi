#include <Fomo/Fomo.hpp>

#include <Process/Dataflow/Port.hpp>
#include <Process/Process.hpp>

#include <Scenario/Document/Interval/IntervalModel.hpp>

#include <ossia/network/value/value_conversion.hpp>

#include <QApplication>

#include <catch2/catch_test_macros.hpp>
#include <score_test/App.hpp>
#include <score_test/Document.hpp>
#include <score_test/Project.hpp>

#include <memory>
#include <optional>
#include <vector>

namespace
{
constexpr auto kUuid = "e9f0a1b2-3c4d-5e6f-7a8b-9c0d1e2f3a4b";

Process::ControlInlet* matrixOf(Process::ProcessModel& proc)
{
  for(auto* port : proc.inlets())
    if(auto* c = qobject_cast<Process::ControlInlet*>(port); c && c->name() == "Matrix")
      return c;
  return nullptr;
}

std::optional<std::vector<float>> cells(const ossia::value& v)
{
  auto* list = v.target<std::vector<ossia::value>>();
  if(!list)
    return std::nullopt;
  std::vector<float> res;
  for(auto& e : *list)
    res.push_back(ossia::convert<float>(e));
  return res;
}

std::vector<ossia::value> list(const std::vector<float>& v)
{
  return {v.begin(), v.end()};
}

Process::ProcessModel* fomoIn(score::Document& doc)
{
  for(auto& p : score::test::base_interval(doc).processes)
    if(p.concreteKey() == UuidKey<Process::ProcessModel>::fromString(QString{kUuid}))
      return &p;
  return nullptr;
}
}

TEST_CASE("FoMo: a new instance's Matrix port is the matrix it plays", "[synthimi][fomo]")
{
  score::test::run_in_app([](const score::GUIApplicationContext& ctx) {
    auto* doc = score::test::new_document(ctx);
    REQUIRE(doc);
    auto* proc = score::test::add_process(*doc, kUuid, {});
    if(!proc)
      SKIP("FoMo is not built");
    auto* matrix = matrixOf(*proc);
    REQUIRE(matrix);

    const auto expected = Synthimi::Fomo::defaultMatrix();
    CHECK(cells(matrix->value()) == expected);
    CHECK(cells(matrix->init()) == expected);
    CHECK(std::make_unique<Synthimi::Fomo>()->inputs.matrix.value == expected);
  });
}

TEST_CASE("FoMo: a saved matrix loads back", "[synthimi][fomo]")
{
  score::test::run_in_app([](const score::GUIApplicationContext& ctx) {
    auto* doc = score::test::new_document(ctx);
    REQUIRE(doc);
    auto* proc = score::test::add_process(*doc, kUuid, {});
    if(!proc)
      SKIP("FoMo is not built");

    auto edited = Synthimi::Fomo::defaultMatrix();
    edited[2] = 0.5f;
    edited[Synthimi::kMatrixCols + Synthimi::kMatrixOps] = 0.75f;
    matrixOf(*proc)->setValue(list(edited));

    for(auto* reloaded :
        {score::test::reload_via_bytes(ctx, *doc), score::test::reload_via_json(ctx, *doc)})
    {
      REQUIRE(reloaded);
      auto* loaded = fomoIn(*reloaded);
      REQUIRE(loaded);
      auto* m = matrixOf(*loaded);
      REQUIRE(m);
      CHECK(cells(m->value()) == edited);
    }
  });
}

TEST_CASE("FoMo: the matrix editor shows what a matrix of the wrong size plays",
          "[synthimi][fomo]")
{
  Synthimi::ModMatrixWidget w;
  CHECK(w.value == Synthimi::Fomo::defaultMatrix());

  w.set_value(0, std::vector<float>{});
  CHECK(w.value == Synthimi::Fomo::defaultMatrix());

  w.set_value(0, std::vector<float>{0.5f, 0.5f});
  CHECK(w.value == Synthimi::Fomo::defaultMatrix());

  auto edited = Synthimi::Fomo::defaultMatrix();
  edited[3] = 0.25f;
  w.set_value(0, edited);
  CHECK(w.value == edited);
}
