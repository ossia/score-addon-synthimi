#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

/* PicoPlus's spectrum, in two panes.
 *
 * Harmonics: the first 64 harmonics of A and B side by side, in dB, as their
 * banks and frames give them. A source on Draw is drawn by dragging over its
 * bars: one gesture, one undo step. The two buttons pick which drawing a
 * drag paints; a source that is not on Draw is only shown.
 *
 * Output: in Hz, from 20 Hz to 20 kHz, the filter and the formant (for
 * middle C: the key tracking moves them with the note), and the partials of
 * the newest sounding voice as the processor sends them.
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
  Rgba hilite{255, 255, 255, 255};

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
      p.hilite = get(halp::colors::light);
    }
    return p;
  }
};

struct SpectrumView
{
  static constexpr double kMargin = 8.;
  static constexpr double kPaneW = 260.;
  static constexpr double kPaneH = 150.;
  static constexpr double kGap = 14.;
  static constexpr double kButton = 20.;
  static constexpr double kTop = kMargin + 16.; // a title row
  static constexpr double kFloorDb = -60.;

  static constexpr double width() { return kMargin * 2. + kButton + 6. + kPaneW * 2. + kGap; }
  static constexpr double height() { return kTop + kPaneH + kMargin + 14.; }

  static constexpr double harmX() { return kMargin + kButton + 6.; }
  static constexpr double outX() { return harmX() + kPaneW + kGap; }

  // The ports' values, kept up to date by the host. The drawings are edited,
  // the others shown.
  std::tuple<
      std::vector<float>, std::vector<float>, // A Draw, B Draw
      int, int, float, float, float,          // A Bank, B Bank, A Frame, B Frame, Morph
      int, float, float, float,               // Filter, Cutoff, Resonance, Slope
      float, float, float>                    // Vowel, Formant Shift, Formant
      values{{}, {}, 0, 7, 1.f, 0.5f, 0.f, 1, 8000.f, 0.2f, 24.f, 0.f, 0.f, 0.f};
  std::tuple<halp::transaction<std::vector<float>>, halp::transaction<std::vector<float>>>
      transactions;
  std::function<void()> update;

  LiveMessage live;

  int target{0};     // the drawing a drag paints: A or B
  bool painting{false};
  int lastBar{-1};
  std::array<float, kDrawBars> edit{};

  [[nodiscard]] SourceId bankOf(int s) const noexcept
  {
    const int b = s == 0 ? std::get<2>(values) : std::get<3>(values);
    return saneEnum(SourceId(b), kSourceCount);
  }
  [[nodiscard]] const std::vector<float>& drawing(int s) const noexcept
  {
    return s == 0 ? std::get<0>(values) : std::get<1>(values);
  }

  //! The first 64 harmonics of source s, in dB, or nothing for a sample
  [[nodiscard]] bool harmonics(int s, std::array<float, kDrawBars>& db) const
  {
    const SourceId id = bankOf(s);
    std::array<float, kHarmonics> amp{};
    if(id == SourceId::Sample)
      return false;
    if(id == SourceId::Draw)
    {
      std::array<float, kDrawBars> bars{};
      const auto& d = drawing(s);
      for(std::size_t i = 0; i < std::min(d.size(), bars.size()); i++)
        bars[i] = d[i];
      if(painting && s == target)
        bars = edit;
      decodeDraw(bars, amp);
    }
    else
    {
      Spec sp;
      const float frame = s == 0 ? std::get<4>(values) : std::get<5>(values);
      read(builtinBanks()[std::size_t(id)], std::clamp(frame, 0.f, 1.f), sp);
      amp = sp.amp;
    }
    for(int k = 0; k < kDrawBars; k++)
    {
      const float a = amp[std::size_t(k)];
      db[std::size_t(k)] = a > 0.f ? 20.f * std::log10(a) : -200.f;
    }
    return true;
  }

  // ---- painting -----------------------------------------------------------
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

  [[nodiscard]] static double dbY(double db) noexcept
  {
    const double t = std::clamp((db - kFloorDb) / -kFloorDb, 0., 1.);
    return kTop + kPaneH * (1. - t);
  }
  [[nodiscard]] static double hzX(double hz) noexcept
  {
    const double t = std::clamp(std::log2(std::max(hz, 1.) / 20.) / std::log2(1000.), 0., 1.);
    return outX() + kPaneW * t;
  }
  [[nodiscard]] static double barX(int k) noexcept
  {
    return harmX() + kPaneW * double(k) / kDrawBars;
  }

  void paint(avnd::painter auto ctx)
  {
    const auto pal = SpectrumPalette::from(ctx);
    for(double x : {harmX(), outX()})
    {
      ctx.begin_path();
      fill(ctx, pal.well);
      ctx.draw_rect(x, kTop, kPaneW, kPaneH);
      ctx.fill();
      ctx.begin_path();
      ctx.set_stroke_width(1.);
      stroke(ctx, pal.edge);
      ctx.draw_rect(x + 0.5, kTop + 0.5, kPaneW - 1., kPaneH - 1.);
      for(double db : {-20., -40.})
        ctx.draw_line(x, dbY(db), x + kPaneW, dbY(db));
      ctx.stroke();
    }
    ctx.begin_path();
    fill(ctx, pal.text);
    ctx.draw_text(harmX(), kTop - 5., "Harmonics");
    ctx.draw_text(outX(), kTop - 5., "Output");
    ctx.fill();

    paintHarmonics(ctx, pal);
    paintOutput(ctx, pal);
    paintButton(ctx, pal, 0);
    paintButton(ctx, pal, 1);
  }

  void paintHarmonics(auto& ctx, const SpectrumPalette& pal)
  {
    const double w = kPaneW / kDrawBars;
    for(int s = 0; s < 2; s++)
    {
      std::array<float, kDrawBars> db{};
      if(!harmonics(s, db))
        continue;
      const bool editable = bankOf(s) == SourceId::Draw;
      const Rgba& c = s == 0 ? pal.accent : pal.text;
      ctx.begin_path();
      fill(ctx, editable && s == target ? pal.hilite : c);
      for(int k = 0; k < kDrawBars; k++)
      {
        const double y = dbY(db[std::size_t(k)]);
        const double x = barX(k) + (s == 0 ? 0.5 : w * 0.5);
        if(y < kTop + kPaneH - 0.5)
          ctx.draw_rect(x, y, std::max(1., w * 0.5 - 0.5), kTop + kPaneH - y);
      }
      ctx.fill();
    }
    ctx.begin_path();
    fill(ctx, pal.label);
    for(int k : {1, 8, 16, 32, 64})
      ctx.draw_text(barX(k - 1), kTop + kPaneH + 11., std::to_string(k));
    ctx.fill();
  }

  void paintOutput(auto& ctx, const SpectrumPalette& pal)
  {
    // The filter and the formant, for middle C
    const auto filter = shaping::Filter::make(
        saneEnum(FilterMode(std::get<7>(values)), kFilterModeCount),
        std::clamp(std::get<8>(values), 20.f, 20000.f),
        std::clamp(std::get<9>(values), 0.f, 1.f), std::clamp(std::get<10>(values), 6.f, 96.f));
    const auto formant = shaping::Formant::make(
        std::get<11>(values), std::get<12>(values), std::get<13>(values));
    ctx.begin_path();
    ctx.set_stroke_width(1.5);
    stroke(ctx, pal.label);
    double px = 0., py = 0.;
    constexpr int steps = 96;
    for(int i = 0; i <= steps; i++)
    {
      const float lf = std::log2(20.f) + std::log2(1000.f) * float(i) / steps;
      const vf g = filter.gain(vf(lf)) * formant.gain(vf(lf));
      const double db = 20. * std::log10(std::max(double(g[0]), 1e-6)) - 24.;
      const double x = hzX(std::exp2(lf)), y = dbY(db);
      if(i > 0)
        ctx.draw_line(px, py, x, y);
      px = x;
      py = y;
    }
    ctx.stroke();

    // The partials of the newest voice, its loudest at the top
    const auto& sp = live.spectrum;
    float loudest = 0.f;
    for(int k = 0; k < sp.count; k++)
      loudest = std::max(loudest, sp.level[std::size_t(k)]);
    if(loudest > 0.f)
    {
      ctx.begin_path();
      ctx.set_stroke_width(1.);
      stroke(ctx, pal.accent);
      for(int k = 0; k < sp.count; k++)
      {
        const float a = sp.level[std::size_t(k)];
        const float hz = sp.hz[std::size_t(k)];
        if(a <= 0.f || hz < 20.f || hz > 20000.f)
          continue;
        const double y = dbY(20. * std::log10(double(a / loudest)));
        if(y < kTop + kPaneH)
          ctx.draw_line(hzX(hz), kTop + kPaneH, hzX(hz), y);
      }
      ctx.stroke();
    }

    ctx.begin_path();
    fill(ctx, pal.label);
    for(double hz : {100., 1000., 10000.})
      ctx.draw_text(hzX(hz) - 8., kTop + kPaneH + 11.,
                    hz >= 1000. ? std::to_string(int(hz / 1000.)) + "k" : std::to_string(int(hz)));
    // Where each sound file a source plays is
    for(int src = 0; src < 2; src++)
    {
      if(bankOf(src) != SourceId::Sample)
        continue;
      const auto& info = live.samples[std::size_t(src)];
      const char* name = src == 0 ? "A" : "B";
      char buf[80];
      switch(info.state)
      {
        case LiveMessage::None:
          std::snprintf(buf, sizeof(buf), "Sample %s: none", name);
          break;
        case LiveMessage::Loading:
          std::snprintf(buf, sizeof(buf), "Sample %s: analysing", name);
          break;
        case LiveMessage::Ready: {
          static constexpr const char* notes[12]
              = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
          const int root = std::clamp(info.root, 0, 127);
          std::snprintf(
              buf, sizeof(buf), "Sample %s: %s%d%s, %.1f s", name, notes[root % 12],
              root / 12 - 1, info.pitched ? "" : " (unpitched)", double(info.seconds));
          break;
        }
      }
      ctx.draw_text(outX() + 6., kTop + 14. + 14. * src, std::string(buf));
    }
    ctx.fill();
  }

  void paintButton(auto& ctx, const SpectrumPalette& pal, int s)
  {
    const bool on = target == s;
    const bool editable = bankOf(s) == SourceId::Draw;
    const double bx = kMargin, by = kTop + s * (kButton + 6.);
    ctx.begin_path();
    fill(ctx, on && editable ? pal.accent : pal.well);
    ctx.draw_rounded_rect(bx, by, kButton, kButton, 3.);
    ctx.fill();
    ctx.begin_path();
    ctx.set_stroke_width(1.);
    stroke(ctx, on ? pal.accent : pal.edge);
    ctx.draw_rounded_rect(bx + 0.5, by + 0.5, kButton - 1., kButton - 1., 3.);
    ctx.stroke();
    ctx.begin_path();
    fill(ctx, on && editable ? pal.well : editable ? pal.text : pal.label);
    ctx.draw_text(bx + 6., by + 14., s == 0 ? "A" : "B");
    ctx.fill();
  }

  // ---- interaction ----------------------------------------------------------
  auto& drawingOf(int s)
  {
    return s == 0 ? std::get<0>(transactions) : std::get<1>(transactions);
  }
  void repaint()
  {
    if(update)
      update();
  }

  [[nodiscard]] static int barAt(double x) noexcept
  {
    return std::clamp(int((x - harmX()) / (kPaneW / kDrawBars)), 0, kDrawBars - 1);
  }
  [[nodiscard]] static float valueAt(double y) noexcept
  {
    return float(std::clamp(1. - (y - kTop) / kPaneH, 0., 1.));
  }
  [[nodiscard]] static bool inHarmonics(double x, double y) noexcept
  {
    return x >= harmX() && x <= harmX() + kPaneW && y >= kTop && y <= kTop + kPaneH;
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
    if(auto& tr = drawingOf(target); tr.update)
      tr.update(std::vector<float>(edit.begin(), edit.end()));
    repaint();
  }

  bool mouse_press(const auto& e)
  {
    if(e.button != e.left)
      return false;
    const double x = e.x, y = e.y;
    for(int s = 0; s < 2; s++)
    {
      const double by = kTop + s * (kButton + 6.);
      if(x >= kMargin && x <= kMargin + kButton && y >= by && y <= by + kButton)
      {
        target = s;
        repaint();
        return true;
      }
    }
    if(!inHarmonics(x, y) || bankOf(target) != SourceId::Draw)
      return false;
    edit.fill(0.f);
    const auto& d = drawing(target);
    for(std::size_t i = 0; i < std::min(d.size(), edit.size()); i++)
      edit[i] = d[i];
    painting = true;
    lastBar = -1;
    if(auto& tr = drawingOf(target); tr.start)
      tr.start();
    paintBars(x, y);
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
      if(auto& tr = drawingOf(target); tr.commit)
        tr.commit();
    painting = false;
    lastBar = -1;
    return false;
  }

  //! The host's, on transport stop: a gesture in progress is undone, the
  //! voice's partials cleared
  void reset()
  {
    if(painting)
      if(auto& tr = drawingOf(target); tr.rollback)
        tr.rollback();
    painting = false;
    lastBar = -1;
    live.spectrum = {};
    repaint();
  }
};
}
