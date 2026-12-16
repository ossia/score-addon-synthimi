#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

/* PicoPlus's spectrum: a pane per source, under its Draw port, and the
 * output.
 *
 * HarmonicsPane<S>: the first 64 harmonics of source S, in dB. A drawing as
 * it is drawn, each bar where the pointer left it; a bank with its loudest
 * harmonic at the top; a sample, where its analysis is. A drag draws: on a
 * source that is not on Draw, it starts from what the source plays and puts
 * it on Draw, in the same gesture. One gesture, one undo step.
 *
 * OutputView: in Hz, from 20 Hz to 20 kHz, the partials of the newest
 * sounding voice and the filter and formant it plays them through, its key
 * tracking and modulation included; with no note, the filter and formant
 * for middle C. Each is drawn against its own loudest, on the same dB scale.
 */

#include <PicoPlus/PicoPlusDsp.hpp>
#include <avnd/concepts/painter.hpp>
#include <halp/custom_widgets.hpp>
#include <halp/layout.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

namespace picoplus
{
using Rgba = std::array<unsigned char, 4>;

//! What the processor sends the editor: the newest voice's partials, and
//! where the analysis of each sound file is
struct LiveMessage
{
  LiveSpectrum spectrum;
  enum Sample : int
  {
    None,
    Loading,
    Ready
  };
  struct SampleInfo
  {
    Sample state{None};
    int root{-1};
    bool pitched{false};
    float seconds{0.f};

    bool operator==(const SampleInfo&) const = default;
  };
  std::array<SampleInfo, 2> samples{};

  bool operator==(const LiveMessage&) const = default;
};

struct SpectrumPalette
{
  Rgba well{24, 25, 25, 255};
  Rgba edge{55, 55, 55, 255};
  Rgba label{127, 127, 127, 255};
  Rgba text{200, 200, 200, 255};
  Rgba accent{224, 176, 30, 255};

  template <typename Ctx>
  static SpectrumPalette from(Ctx& ctx)
  {
    SpectrumPalette p;
    if constexpr(requires { ctx.to_rgba(halp::colors::light); })
    {
      auto get = [&](halp::colors c) {
        const auto v = ctx.to_rgba(c);
        return Rgba{v.r, v.g, v.b, v.a};
      };
      p.well = get(halp::colors::background_dark);
      p.edge = get(halp::colors::darker);
      p.label = get(halp::colors::mid);
      p.text = get(halp::colors::lighter);
      p.accent = get(halp::colors::runtime_value_mid);
    }
    return p;
  }
};

//! What both views draw with
struct ViewBase
{
  static constexpr double kMargin = 4.;
  static constexpr double kPaneW = 260.;
  static constexpr double kFloorDb = -60.;

  template <typename Ctx>
  static void fill(Ctx& ctx, const Rgba& c)
  {
    ctx.set_fill_color({c[0], c[1], c[2], c[3]});
  }
  template <typename Ctx>
  static void stroke(Ctx& ctx, const Rgba& c)
  {
    ctx.set_stroke_color({c[0], c[1], c[2], c[3]});
  }

  //! A pane: its well, its edge, lines at -20 and -40 dB
  template <typename Ctx>
  static void pane(Ctx& ctx, const SpectrumPalette& pal, double x, double y, double h)
  {
    ctx.begin_path();
    fill(ctx, pal.well);
    ctx.draw_rect(x, y, kPaneW, h);
    ctx.fill();
    ctx.begin_path();
    ctx.set_stroke_width(1.);
    stroke(ctx, pal.edge);
    ctx.draw_rect(x + 0.5, y + 0.5, kPaneW - 1., h - 1.);
    for(double db : {-20., -40.})
    {
      const double ly = y + h * (db / kFloorDb);
      ctx.draw_line(x, ly, x + kPaneW, ly);
    }
    ctx.stroke();
  }
};

/*! Source S's harmonics, under its Draw port. Its values: the drawing, the
 *  bank and the frame; the drawing and the bank are edited.
 */
template <int S>
struct HarmonicsPane : ViewBase
{
  static constexpr double kPaneH = 76.;
  static constexpr double kTop = kMargin;
  static constexpr double width() { return kMargin * 2. + kPaneW; }
  static constexpr double height() { return kTop + kPaneH + 14.; }

  std::tuple<std::vector<float>, int, float> values{
      {}, S == 0 ? int(SourceId::SineSaw) : int(SourceId::Organ), S == 0 ? 1.f : 0.5f};
  std::tuple<halp::transaction<std::vector<float>>, halp::transaction<int>> transactions;
  std::function<void()> update;

  //! Where the sound file of this source is, for a source on Sample
  LiveMessage::SampleInfo sample;

  bool painting{false};
  bool converting{false}; // the gesture also puts the source on Draw
  int lastBar{-1};
  std::array<float, kDrawBars> edit{};

  [[nodiscard]] SourceId bank() const noexcept
  {
    return saneEnum(SourceId(std::get<1>(values)), kSourceCount);
  }
  [[nodiscard]] const std::vector<float>& drawing() const noexcept
  {
    return std::get<0>(values);
  }

  [[nodiscard]] static double dbY(double db) noexcept
  {
    const double t = std::clamp((db - kFloorDb) / -kFloorDb, 0., 1.);
    return kTop + kPaneH * (1. - t);
  }
  [[nodiscard]] static double barX(int k) noexcept
  {
    return kMargin + kPaneW * double(k) / kDrawBars;
  }

  /*! The first 64 harmonics, in dB, or nothing for a sample. A drawing as it
   *  is drawn; a bank with its loudest at the top, as a drawing made from it
   *  is.
   */
  [[nodiscard]] bool harmonics(std::array<float, kDrawBars>& db) const
  {
    const SourceId id = bank();
    if(id == SourceId::Sample)
      return false;
    if(id == SourceId::Draw)
    {
      std::array<float, kDrawBars> bars{};
      const auto& d = drawing();
      for(std::size_t i = 0; i < std::min(d.size(), bars.size()); i++)
        bars[i] = d[i];
      if(painting)
        bars = edit;
      for(int k = 0; k < kDrawBars; k++)
      {
        const float v = std::clamp(bars[std::size_t(k)], 0.f, 1.f);
        db[std::size_t(k)] = v > 0.f ? float(-kFloorDb) * (v - 1.f) : -200.f;
      }
      return true;
    }
    Spec sp;
    read(builtinBanks()[std::size_t(id)], std::clamp(std::get<2>(values), 0.f, 1.f), sp);
    float loudest = 0.f;
    for(int k = 0; k < kDrawBars; k++)
      loudest = std::max(loudest, sp.amp[std::size_t(k)]);
    for(int k = 0; k < kDrawBars; k++)
    {
      const float a = sp.amp[std::size_t(k)];
      db[std::size_t(k)] = a > 0.f && loudest > 0.f ? 20.f * std::log10(a / loudest) : -200.f;
    }
    return true;
  }

  //! The source as a drawing: its harmonics as shown, under -60 dB silent
  [[nodiscard]] bool asDrawing(std::array<float, kDrawBars>& bars) const
  {
    std::array<float, kDrawBars> db{};
    if(!harmonics(db))
      return false;
    for(int k = 0; k < kDrawBars; k++)
    {
      const float v = 1.f + db[std::size_t(k)] / float(-kFloorDb);
      bars[std::size_t(k)] = v > 0.f ? std::min(v, 1.f) : 0.f;
    }
    return true;
  }

  // ---- painting -----------------------------------------------------------
  //! A's in the accent, B's in the text's colour
  [[nodiscard]] static Rgba colour(const SpectrumPalette& pal) noexcept
  {
    return S == 0 ? pal.accent : pal.text;
  }

  void paint(avnd::painter auto ctx)
  {
    const auto pal = SpectrumPalette::from(ctx);
    pane(ctx, pal, kMargin, kTop, kPaneH);
    const Rgba c = colour(pal);
    std::array<float, kDrawBars> db{};
    if(harmonics(db))
    {
      const double w = kPaneW / kDrawBars;
      const double bottom = kTop + kPaneH;
      ctx.begin_path();
      fill(ctx, c);
      for(int k = 0; k < kDrawBars; k++)
      {
        const double y = dbY(db[std::size_t(k)]);
        if(y < bottom - 0.5)
          ctx.draw_rect(barX(k) + 0.5, y, std::max(1., w - 1.), bottom - y);
      }
      ctx.fill();
    }
    else
      paintSample(ctx, pal, c);
    ctx.begin_path();
    fill(ctx, pal.label);
    for(int k : {1, 8, 16, 32})
      ctx.draw_text(barX(k - 1), kTop + kPaneH + 11., std::to_string(k));
    ctx.draw_text(kMargin + kPaneW - 12., kTop + kPaneH + 11., "64");
    ctx.fill();
  }

  //! On Sample, where its sound file is
  void paintSample(auto& ctx, const SpectrumPalette& pal, const Rgba& c)
  {
    char buf[80];
    switch(sample.state)
    {
      case LiveMessage::None:
        std::snprintf(buf, sizeof(buf), "No sound file");
        break;
      case LiveMessage::Loading:
        std::snprintf(buf, sizeof(buf), "Analysing");
        break;
      case LiveMessage::Ready: {
        static constexpr const char* notes[12]
            = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        const int root = std::clamp(sample.root, 0, 127);
        std::snprintf(
            buf, sizeof(buf), "%s%d%s, %.1f s", notes[root % 12], root / 12 - 1,
            sample.pitched ? "" : " (unpitched)", double(sample.seconds));
        break;
      }
    }
    ctx.begin_path();
    fill(ctx, sample.state == LiveMessage::Ready ? c : pal.label);
    ctx.draw_text(kMargin + 8., kTop + kPaneH * 0.5 + 4., std::string(buf));
    ctx.fill();
  }

  void repaint()
  {
    if(update)
      update();
  }

  // ---- interaction --------------------------------------------------------
  [[nodiscard]] static int barAt(double x) noexcept
  {
    return std::clamp(int((x - kMargin) / (kPaneW / kDrawBars)), 0, kDrawBars - 1);
  }
  //! A drawing's value at y: past the pane's edges, its ends
  [[nodiscard]] static float valueAt(double y) noexcept
  {
    return float(std::clamp(1. - (y - kTop) / kPaneH, 0., 1.));
  }
  [[nodiscard]] static bool inPane(double x, double y) noexcept
  {
    return x >= kMargin && x <= kMargin + kPaneW && y >= kTop && y <= kTop + kPaneH;
  }

  void paintBars(double x, double y)
  {
    const int k = barAt(x);
    const float v = valueAt(y);
    // From the last bar to this one, so that a fast drag leaves no gap
    const int from = lastBar < 0 ? k : lastBar;
    const float vFrom = lastBar < 0 ? v : edit[std::size_t(from)];
    const int lo = std::min(from, k), hi = std::max(from, k);
    for(int i = lo; i <= hi; i++)
    {
      const float t = hi == lo ? 1.f : float(i - from) / float(k - from);
      edit[std::size_t(i)] = vFrom + t * (v - vFrom);
    }
    edit[std::size_t(k)] = v;
    lastBar = k;
    if(auto& tr = std::get<0>(transactions); tr.update)
      tr.update(std::vector<float>(edit.begin(), edit.end()));
    repaint();
  }

  bool mouse_press(const auto& e)
  {
    if(e.button != e.left || !inPane(e.x, e.y))
      return false;
    edit.fill(0.f);
    converting = bank() != SourceId::Draw;
    if(!converting)
    {
      const auto& d = drawing();
      for(std::size_t i = 0; i < std::min(d.size(), edit.size()); i++)
        edit[i] = d[i];
    }
    // Not drawn yet: drawn from what it plays, and put on Draw in the same
    // gesture, so that one undo goes back to the bank
    else if(!asDrawing(edit))
    {
      converting = false;
      return false;
    }
    painting = true;
    lastBar = -1;
    if(auto& tr = std::get<0>(transactions); tr.start)
      tr.start();
    // The host makes one gesture of the item's transactions: the drawing's
    // commit, at the release, ends it, the bank's change in it
    if(converting)
    {
      auto& tr = std::get<1>(transactions);
      if(tr.start)
        tr.start();
      std::get<1>(values) = int(SourceId::Draw);
      if(tr.update)
        tr.update(int(SourceId::Draw));
    }
    paintBars(e.x, e.y);
    return true;
  }

  bool mouse_move(double x, double y)
  {
    if(!painting)
      return false;
    paintBars(x, y);
    return true;
  }

  bool mouse_release(double, double)
  {
    if(painting)
    {
      if(auto& tr = std::get<0>(transactions); tr.commit)
        tr.commit();
      if(auto& tr = std::get<1>(transactions); converting && tr.commit)
        tr.commit();
    }
    painting = false;
    converting = false;
    lastBar = -1;
    return false;
  }

  //! The host's, on transport stop: a gesture in progress is undone
  void reset()
  {
    if(painting)
    {
      if(auto& tr = std::get<0>(transactions); tr.rollback)
        tr.rollback();
      if(auto& tr = std::get<1>(transactions); converting && tr.rollback)
        tr.rollback();
    }
    painting = false;
    converting = false;
    lastBar = -1;
    repaint();
  }
};

/*! The output: the newest voice's partials, and its filter and formant. Its
 *  values, only shown: Filter, Cutoff, Resonance, Slope, Vowel, Formant
 *  Shift, Formant.
 */
struct OutputView : ViewBase
{
  static constexpr double kTop = kMargin + 14.; // a title row
  static constexpr double kPaneH = 2. * HarmonicsPane<0>::height() + 4.;
  static constexpr double width() { return kMargin * 2. + kPaneW; }
  static constexpr double height() { return kTop + kPaneH + 14.; }

  std::tuple<int, float, float, float, float, float, float> values{
      1, 8000.f, 0.2f, 24.f, 0.f, 0.f, 0.f};
  std::tuple<> transactions; // only shown
  std::function<void()> update;
  LiveSpectrum spectrum;

  [[nodiscard]] static double dbY(double db) noexcept
  {
    const double t = std::clamp((db - kFloorDb) / -kFloorDb, 0., 1.);
    return kTop + kPaneH * (1. - t);
  }
  [[nodiscard]] static double hzX(double hz) noexcept
  {
    const double t = std::clamp(std::log2(std::max(hz, 1.) / 20.) / std::log2(1000.), 0., 1.);
    return kMargin + kPaneW * t;
  }

  void paint(avnd::painter auto ctx)
  {
    const auto pal = SpectrumPalette::from(ctx);
    pane(ctx, pal, kMargin, kTop, kPaneH);
    ctx.begin_path();
    fill(ctx, pal.text);
    ctx.draw_text(kMargin, kTop - 4., "Output");
    ctx.fill();
    const bool playing = spectrum.count > 0;
    paintCurve(ctx, pal, playing);
    if(playing)
      paintPartials(ctx, pal);
    ctx.begin_path();
    fill(ctx, pal.label);
    for(double hz : {100., 1000., 10000.})
      ctx.draw_text(hzX(hz) - 8., kTop + kPaneH + 11.,
                    hz >= 1000. ? std::to_string(int(hz / 1000.)) + "k" : std::to_string(int(hz)));
    ctx.fill();
  }

  //! The filter and the formant: the voice's, or for middle C; their
  //! loudest at the top
  void paintCurve(auto& ctx, const SpectrumPalette& pal, bool playing)
  {
    const float cutoff = playing ? spectrum.cutoff : std::get<1>(values);
    const float resonance = playing ? spectrum.resonance : std::get<2>(values);
    const float vowel = playing ? spectrum.vowel : std::get<4>(values);
    const auto filter = shaping::Filter::make(
        saneEnum(FilterMode(std::get<0>(values)), kFilterModeCount),
        std::clamp(cutoff, 20.f, 20000.f), std::clamp(resonance, 0.f, 1.f),
        std::clamp(std::get<3>(values), 6.f, 96.f));
    const auto formant = shaping::Formant::make(
        std::clamp(vowel, 0.f, 1.f), std::get<5>(values), std::get<6>(values));
    constexpr int steps = 128;
    std::array<double, steps + 1> db{};
    double top = -1e9;
    for(int i = 0; i <= steps; i++)
    {
      const float lf = std::log2(20.f) + std::log2(1000.f) * float(i) / steps;
      const vf g = filter.gain(vf(lf)) * formant.gain(vf(lf));
      db[std::size_t(i)] = 20. * std::log10(std::max(double(g[0]), 1e-6));
      top = std::max(top, db[std::size_t(i)]);
    }
    ctx.begin_path();
    ctx.set_stroke_width(1.5);
    stroke(ctx, pal.label);
    double px = 0., py = 0.;
    for(int i = 0; i <= steps; i++)
    {
      const double hz = 20. * std::exp2(std::log2(1000.) * double(i) / steps);
      const double x = hzX(hz), y = dbY(db[std::size_t(i)] - top);
      if(i > 0)
        ctx.draw_line(px, py, x, y);
      px = x;
      py = y;
    }
    ctx.stroke();
  }

  /*! The partials of the newest voice, its loudest at the top: each a faint
   *  stem and a bright cap at its level. Where they crowd, the stems blend
   *  into a band and the caps trace its shape.
   */
  void paintPartials(auto& ctx, const SpectrumPalette& pal)
  {
    const auto& sp = spectrum;
    float loudest = 0.f;
    for(int k = 0; k < sp.count; k++)
      loudest = std::max(loudest, sp.level[std::size_t(k)]);
    if(!(loudest > 0.f))
      return;
    const double floor = kTop + kPaneH;
    auto at = [&](int k, double& x, double& y) {
      const float a = sp.level[std::size_t(k)];
      const float hz = sp.hz[std::size_t(k)];
      if(!(a > 0.f) || hz < 20.f || hz > 20000.f)
        return false;
      x = hzX(hz);
      y = dbY(20. * std::log10(double(a / loudest)));
      return y < floor - 0.5;
    };
    Rgba stem = pal.accent;
    stem[3] = 70;
    ctx.begin_path();
    ctx.set_stroke_width(1.);
    stroke(ctx, stem);
    for(int k = 0; k < sp.count; k++)
      if(double x, y; at(k, x, y))
        ctx.draw_line(x, floor, x, y);
    ctx.stroke();
    ctx.begin_path();
    ctx.set_stroke_width(1.5);
    stroke(ctx, pal.accent);
    for(int k = 0; k < sp.count; k++)
      if(double x, y; at(k, x, y))
        ctx.draw_line(std::max(x - 1.5, kMargin), y, std::min(x + 1.5, kMargin + kPaneW), y);
    ctx.stroke();
  }

  void repaint()
  {
    if(update)
      update();
  }

  //! The host's, on transport stop: the voice's partials cleared
  void reset()
  {
    spectrum = {};
    repaint();
  }
};
}
