// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_bevel: no edge in the real world has a zero radius. A rounded edge
// catches a thin line of specular light, and that line is what tells the
// eye "this is a solid object". These helpers round edges in the shading
// only, without changing the geometry.
// Needs pp_core.

#ifndef PP_BEVEL
#define PP_BEVEL

// Rounded normal of a box at a point on (or near) its surface.
// p is in the box's own space, halfSize its half extents, radius the bevel.
// Works for flat-faced boxes drawn any way (raster, raymarched, cards):
// the box stays sharp, only the normal bends within `radius` of an edge.
vec3 ppBevelBoxNormal(vec3 p, vec3 halfSize, float radius) {
    vec3 inner = halfSize - radius;
    vec3 q = p - clamp(p, -inner, inner);
    return normalize(q);
}

// The same idea for one flat face of any shape: give the face's normal and
// two tangents, the point's position in face coordinates (metres from the
// face centre) and the face's half size. Use it for panels, tiles, window
// frames, any rectangle.
vec3 ppBevelFace(vec3 n, vec3 t, vec3 b, vec2 facePos, vec2 halfSize, float radius) {
    vec2 inner = halfSize - radius;
    vec2 d = (facePos - clamp(facePos, -inner, inner)) / radius;  // 0 inside, 1 at the edge
    float k = clamp(length(d), 0., 1.);
    vec2 dir = length(d) > 0. ? normalize(d) : vec2(0);
    // Rotate the normal toward the edge by up to 90 degrees across the bevel.
    float ang = asin(k) ;
    return normalize(n * cos(ang) + (t * dir.x + b * dir.y) * sin(ang));
}

// For raymarched SDF scenes: the normal taken with a large epsilon sees the
// shape blurred, so its edges read as rounded. Mix it with the sharp normal
// by how close the point is to an edge (the two disagree only there).
// MAPFN(vec3) -> float, R is the bevel radius in scene units.
#define PP_BEVEL_NORMAL(MAPFN, P, R) normalize( \
    PP_SDF_NORMAL(MAPFN, P, 1e-3) + PP_SDF_NORMAL(MAPFN, P, R) * 1.5)

// Convexity of an SDF at p: > 0 on outside edges, < 0 in creases, ~0 on
// flat faces. Feed it to ppWear (pp_surface) for chipped edges and to
// cavity darkening for dirt in creases.
#define PP_CURVATURE(MAPFN, P, EPS) clamp(( \
    MAPFN((P) + vec3(EPS, 0, 0)) + MAPFN((P) - vec3(EPS, 0, 0)) + \
    MAPFN((P) + vec3(0, EPS, 0)) + MAPFN((P) - vec3(0, EPS, 0)) + \
    MAPFN((P) + vec3(0, 0, EPS)) + MAPFN((P) - vec3(0, 0, EPS)) - 6. * MAPFN(P)) / (EPS) * .5, -1., 1.)

// Edge highlight factor for a box face: 1 right on the edge, 0 a bevel
// radius in. Handy to add a little extra brightness or wear exactly on the
// rim when lighting alone doesn't catch it.
float ppEdgeMask(vec3 p, vec3 halfSize, float radius) {
    vec3 d = halfSize - abs(p);
    vec3 s = smoothstep(radius, 0., d);
    return max(max(s.x * s.y, s.y * s.z), s.x * s.z);
}

#endif
