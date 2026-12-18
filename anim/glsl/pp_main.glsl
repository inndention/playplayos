// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_main: the entry point. A scene file defines
//     vec3 ppScene(vec2 uv);   // uv: x in -aspect..aspect, y in -1..1
// returning LINEAR radiance. This file adds supersampling, the exposure,
// the filmic tone map and the sRGB encode, so scenes never do colour
// encoding themselves.
//
// Uniforms every scene can read:
uniform vec2  uRes;       // output size in pixels
uniform float uTime;      // seconds
uniform float uExposure;  // stops
uniform vec4  uParam;     // four free parameters 0..1 for the scene
uniform int   uAA;        // samples per axis (1 = none, 2 = 4x)
uniform float uGrain;     // film grain strength (0 = none, 0.03 is subtle)
uniform float uVignette;  // edge darkening (0 = none, 0.25 is subtle)
out vec4 ppFragColor;

vec3 ppScene(vec2 uv);

void main() {
    vec3 acc = vec3(0);
    int n = max(uAA, 1);
    for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) {
        if (i >= n || j >= n) continue;
        vec2 o = (vec2(i, j) + .5) / float(n) - .5;
        vec2 uv = (2. * (gl_FragCoord.xy + o) - uRes) / uRes.y;
        acc += ppScene(uv);
    }
    acc /= float(n * n);
    // Lens finish, still in linear light: a vignette takes light away at the
    // edges, and grain scaled by brightness hides banding and sells the lens.
    vec2 c = gl_FragCoord.xy / uRes - .5;
    acc *= 1. - uVignette * dot(c, c) * 2.2;
    float g = ppHash12(gl_FragCoord.xy * 1.37 + fract(uTime * 23.) * 97.) - .5;
    acc *= 1. + g * uGrain * 2.;
    // Tiny dither before 8-bit output so gradients don't band.
    float dith = (ppHash12(gl_FragCoord.xy + fract(uTime) * 61.) - .5) / 255.;
    ppFragColor = vec4(ppFinish(acc, uExposure) + dith, 1.);
}
