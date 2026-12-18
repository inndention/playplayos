// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Drawing for the show's compositor, into premultiplied BGRA images
// (gfx::Image): smooth-edged ellipses and rounded rectangles, gradients and
// layering. Edges are worked out from 4 x 4 sample points per pixel, the same
// way every time, so a frame always comes out the same.
#pragma once

#include "playplay/gfx/image.hpp"
#include "playplay/gfx/pixels.hpp"

#include <optional>
#include <string_view>
#include <vector>

namespace playplay::show::draw {

using gfx::Colour;
using gfx::Image;

/// "#rrggbb" or "#rrggbbaa".
std::optional<Colour> parse_colour(std::string_view s);

void fill(Image& img, Colour c);
/// Top to bottom between rows y0 and y1 (outside them, the end colours).
void vertical_gradient(Image& img, Colour top, Colour bottom, int y0, int y1);
void fill_ellipse(Image& img, double cx, double cy, double rx, double ry, Colour c);
void fill_round_rect(Image& img, double x, double y, double w, double h, double radius, Colour c);
/// A point for polygons.
struct Pt {
    double x = 0, y = 0;
};
/// Fills any polygon (concave or crossing itself), with the same 4 x 4
/// sampled edges as the shapes above. Several outlines fill together by the
/// non-zero rule, so an outline inside another wound the other way is a hole.
void fill_polygon(Image& img, const std::vector<Pt>& outline, Colour c);
void fill_polygons(Image& img, const std::vector<std::vector<Pt>>& outlines, Colour c);
/// `src` over `dst` (both premultiplied), the same size.
void over(Image& dst, const Image& src);
/// Multiplies every pixel's colour by `k` (0 to 256 = 1.0), row by row:
/// `k_row` (one per row) times `k_col` (one per column), both 0 to 256.
void shade(Image& img, const std::vector<std::uint16_t>& k_row, const std::vector<std::uint16_t>& k_col);

} // namespace playplay::show::draw
