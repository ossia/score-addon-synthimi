// PicoPlus's node as score builds it: the layout of its ui, the spectrum view
// among it, every control there once. Rendered to an image, saved to
// $PICOPLUS_UI_SNAPSHOT if set, for a look at what it draws.
#include <PicoPlus/PicoPlus.hpp>

#include <Process/Dataflow/NodeItem.hpp>
#include <Process/Dataflow/Port.hpp>
#include <Process/Dataflow/PortItem.hpp>
#include <Process/Dataflow/WidgetInlets.hpp>
#include <Process/DocumentPlugin.hpp>
#include <Process/Focus/FocusDispatcher.hpp>
#include <Process/Process.hpp>
#include <Process/ProcessContext.hpp>

#include <core/document/Document.hpp>

#include <QCoreApplication>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QImage>
#include <QPainter>

#include <catch2/catch_test_macros.hpp>
#include <score_test/App.hpp>
#include <score_test/Document.hpp>
#include <score_test/Project.hpp>

#include <set>

namespace
{
constexpr auto kUuid = "5d0b6b9e-8f3c-4a71-b2e6-3c9a1f7e4d28";
}

TEST_CASE("PicoPlus: its node shows the spectrum and every control once", "[synthimi][picoplus][ui]")
{
  score::test::run_in_gui_app([](const score::GUIApplicationContext& ctx) {
    auto* doc = score::test::new_document(ctx);
    REQUIRE(doc);
    auto* proc = score::test::add_process(*doc, kUuid, {});
    if(!proc)
      SKIP("PicoPlus is not built");

    // Folded at first, as every node with this many controls: unfolded, as
    // the user does to play with it
    CHECK(proc->folded());
    proc->setFoldMode(Process::FoldMode::Unfolded);

    Process::DataflowManager dfm;
    FocusDispatcher fd;
    Process::Context pctx{doc->context(), dfm, fd};
    QGraphicsScene scene;
    auto* root = new QGraphicsRectItem{QRectF{0., 0., 4000., 4000.}};
    scene.addItem(root);
    auto* node = new Process::NodeItem{*proc, pctx, TimeVal::fromMsecs(1000.), root};
    QCoreApplication::processEvents();

    // Every control has its port shown, once: the drawings too, edited in
    // the view but mappable from their ports
    std::multiset<const Process::Port*> shown;
    QList<QGraphicsItem*> items = node->childItems();
    while(!items.empty())
    {
      auto* i = items.takeLast();
      items.append(i->childItems());
      if(auto* p = dynamic_cast<Dataflow::PortItem*>(i))
        shown.insert(&p->port());
    }
    for(auto* in : proc->inlets())
    {
      INFO(in->name().toStdString());
      CHECK(shown.count(in) == 1);
    }

    // A size a screen holds
    const QRectF r = node->sceneBoundingRect();
    INFO("node " << r.width() << " x " << r.height());
    CHECK(r.width() > picoplus::SpectrumView::width());
    CHECK(r.width() < 1600.);
    CHECK(r.height() < 1000.);

    // Drawn: the spectrum's panes are not empty
    QImage img(r.size().toSize(), QImage::Format_ARGB32);
    img.fill(Qt::black);
    {
      QPainter painter(&img);
      scene.render(&painter, QRectF{QPointF{}, r.size()}, r);
    }
    int lit = 0;
    for(int y = 0; y < img.height(); y += 4)
      for(int x = 0; x < img.width(); x += 4)
        lit += qGray(img.pixel(x, y)) > 40;
    CHECK(lit > 100);
    if(auto dir = qEnvironmentVariable("PICOPLUS_UI_SNAPSHOT"); !dir.isEmpty())
      img.save(dir + "/picoplus-node.png");

    delete node;
    scene.removeItem(root);
    delete root;
  });
}
