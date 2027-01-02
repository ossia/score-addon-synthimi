#pragma once

/* SPDX-License-Identifier: GPL-3.0-or-later */

#include <algorithm>

namespace synthimi
{
//! The inharmonicity B of the stiff-string law f_n = n f0 sqrt((1 + B n^2) /
//! (1 + B)), shared by Cordito's waveguide and modes and by PicoPlus, so that
//! Stiffness is the same instrument in each. It grows with pitch, as along a
//! piano (Fletcher, JASA 1964): at middle C, 4e-4 (a piano's) at Stiffness
//! 0.2 and 0.01 (a bar's, partial 8 four semitones sharp) at 1.
[[nodiscard]] inline double inharmonicity(double stiffness, double f0) noexcept
{
  return std::min(0.03, 0.01 * stiffness * stiffness * f0 / 261.63);
}
}
