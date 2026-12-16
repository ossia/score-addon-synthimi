#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

/* A sound file's resynthesis, for PicoPlus's Sample source. On a worker
 * thread, never on the audio one: a 30 s file takes a fraction of a second.
 *
 * 1. The fundamental: YIN (de Cheveigné and Kawahara, JASA 2002) over the
 *    loudest second, the median of the windows it is sure of; or the root the
 *    user forces. The harmonics are measured from that root's exact pitch.
 * 2. Every 10 ms, the fundamental there, followed within a semitone of the
 *    last one, so that a vibrato or a drift is followed and not mistaken for
 *    another note.
 * 3. A Hann window of at least eight periods, zero-padded twice, through
 *    libossia's FFT. For each harmonic under 0.45 of the rate: the peak within
 *    a third of f0 of n f0, refined by a parabola on the log magnitude (its
 *    level and frequency); and its noisiness, the share of the energy within
 *    half f0 of it that is not in the peak's main lobe.
 * 4. Each frame's levels scaled to the file's power at its centre, over
 *    whole periods about a hop long: the window, eight periods or more,
 *    would spread an attack over tens of milliseconds before it as much as
 *    after.
 * 5. The loudest frame at kSpectrumPower: the others keep their level, so the
 *    sound keeps its attack and its decay.
 */

#include <PicoPlus/Dsp/Sources.hpp>

#include <memory>
#include <span>

namespace picoplus
{
//! Seconds of a file the analysis reads at most
inline constexpr double kMaxAnalysisSeconds = 30.;
inline constexpr double kAnalysisHop = 0.01;

/*! The analysis of `mono`, at `rate`. `root` is the MIDI note the file plays,
 *  or -1 to detect it. Never empty: unpitched material is measured from
 *  middle C, as a spectrum rather than a reconstruction.
 */
[[nodiscard]] std::shared_ptr<const Analysis>
analyse(std::span<const float> mono, double rate, int root);

//! The fundamental of `x` by YIN, in Hz, between fmin and fmax; 0 if it is
//! not periodic enough
[[nodiscard]] double yin(std::span<const float> x, double rate, double fmin, double fmax) noexcept;
}
