// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_fx_overlay: one pp_fx element drawn over a frame in its own box, with
// premultiplied blending (alpha 0 elements simply add light). The box is in
// frame uv, y up. A soft edge keeps the box itself from showing.
// Needs pp_core and pp_fx.

uniform vec2  uRes;
uniform float uTime;
uniform int   uKind;
uniform vec4  uRect;          // x, y, width, height in 0..1
uniform vec3  uTint;
uniform float uSeed;
uniform float uDepthM;        // depth to report for pp_film (metres)
layout(location = 0) out vec4 ppOut;
layout(location = 1) out vec4 ppOutDepth;

void main() {
    vec2 f = gl_FragCoord.xy / uRes;
    vec2 q = (f - uRect.xy) / uRect.zw;
    if (any(lessThan(q, vec2(0))) || any(greaterThan(q, vec2(1)))) discard;
    vec4 c = ppFx(uKind, q, uTime, uSeed, uTint);
    float edge = smoothstep(0., .08, min(min(q.x, 1. - q.x), min(q.y, 1. - q.y)));
    c *= edge;
    ppOut = c;
    ppOutDepth = vec4(uDepthM * c.a, 0., 0., c.a);
}
