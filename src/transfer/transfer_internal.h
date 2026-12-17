/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Color.
 *
 * Ghoti.io Color is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Color is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef GHOTI_IO_GCOL_TRANSFER_INTERNAL_H
#define GHOTI_IO_GCOL_TRANSFER_INTERNAL_H

#include <ghoti.io/color/macros.h>

#include <ghoti.io/color/color.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** True when @p curve's terms describe a function. */
bool gcol_curve_is_valid(const GCOL_Curve * curve);

/** True when @p curve (valid) can be inverted: not constant or falling. */
bool gcol_curve_is_invertible(const GCOL_Curve * curve);

/** True when two valid curves have the same terms and, if sampled, the same
 * table. */
bool gcol_curve_equal(const GCOL_Curve * a, const GCOL_Curve * b);

/**
 * Decode through a valid curve.  @p unmirrored evaluates a negative sample as
 * littleCMS does: a linear segment continues and a pure power gives 0.
 */
double gcol_curve_eval_decode(
    const GCOL_Curve * curve, double encoded, bool unmirrored);

/** The inverse of gcol_curve_eval_decode(). */
double gcol_curve_eval_encode(
    const GCOL_Curve * curve, double linear, bool unmirrored);

/** Whether a sampled table falls from its first entry to its last. */
bool gcol_table_falls(const uint16_t * samples, size_t n);

/**
 * Fill @p out with @p samples as a non-decreasing table: the values
 * themselves, or 65535 minus them for a falling table, each raised to the
 * running maximum.
 */
void gcol_table_envelope(const uint16_t * samples, size_t n, uint16_t * out);

/** Invert through the envelope of gcol_table_envelope(), by binary search. */
double gcol_table_invert_envelope(
    const uint16_t * envelope, size_t n, bool falls, double linear);

#endif /* GHOTI_IO_GCOL_TRANSFER_INTERNAL_H */
