// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_core: the base every PlayPlay animation shader starts from.
// Hashes, value noise, fbm, rotations, a few SDF shapes, an SDF normal, and
// the colour maths (linear light in, ACES filmic tone map, sRGB out).
// Everything is a pure function: no uniforms, no globals.

#ifndef PP_CORE
#define PP_CORE

#define PP_PI  3.14159265
#define PP_TAU 6.28318531

// ---------- hashes (integer-free, stable on every GPU) ----------
float ppHash11(float p) { p = fract(p * .1031); p *= p + 33.33; p *= p + p; return fract(p); }
float ppHash12(vec2 p) { vec3 q = fract(vec3(p.xyx) * .1031); q += dot(q, q.yzx + 33.33); return fract((q.x + q.y) * q.z); }
vec2  ppHash22(vec2 p) { vec3 q = fract(vec3(p.xyx) * vec3(.1031, .1030, .0973)); q += dot(q, q.yzx + 33.33); return fract((q.xx + q.yz) * q.zy); }
float ppHash13(vec3 p) { p = fract(p * .1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }
vec3  ppHash33(vec3 p) { p = fract(p * vec3(.1031, .1030, .0973)); p += dot(p, p.yxz + 33.33); return fract((p.xxy + p.yxx) * p.zyx); }

// ---------- value noise and fbm ----------
float ppNoise2(vec2 p) {
    vec2 i = floor(p), f = fract(p); f = f * f * (3. - 2. * f);
    return mix(mix(ppHash12(i), ppHash12(i + vec2(1, 0)), f.x),
               mix(ppHash12(i + vec2(0, 1)), ppHash12(i + vec2(1, 1)), f.x), f.y);
}
float ppNoise3(vec3 p) {
    vec3 i = floor(p), f = fract(p); f = f * f * (3. - 2. * f);
    return mix(mix(mix(ppHash13(i), ppHash13(i + vec3(1, 0, 0)), f.x), mix(ppHash13(i + vec3(0, 1, 0)), ppHash13(i + vec3(1, 1, 0)), f.x), f.y),
               mix(mix(ppHash13(i + vec3(0, 0, 1)), ppHash13(i + vec3(1, 0, 1)), f.x), mix(ppHash13(i + vec3(0, 1, 1)), ppHash13(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}
float ppFbm2(vec2 p, int octaves) {
    float a = .5, s = 0.;
    for (int i = 0; i < 8; i++) { if (i >= octaves) break; s += a * ppNoise2(p); p = mat2(1.6, 1.2, -1.2, 1.6) * p; a *= .5; }
    return s;
}
float ppFbm3(vec3 p, int octaves) {
    float a = .5, s = 0.;
    for (int i = 0; i < 8; i++) { if (i >= octaves) break; s += a * ppNoise3(p); p = p * 2.03 + vec3(1.7, 9.2, 3.1); a *= .5; }
    return s;
}

mat2 ppRot(float a) { float c = cos(a), s = sin(a); return mat2(c, s, -s, c); }

// ---------- SDF shapes (exact or bound-correct) ----------
float ppSdBox(vec3 p, vec3 b) { vec3 q = abs(p) - b; return length(max(q, 0.)) + min(max(q.x, max(q.y, q.z)), 0.); }
float ppSdRoundBox(vec3 p, vec3 b, float r) { return ppSdBox(p, b - r) - r; }
float ppSdSphere(vec3 p, float r) { return length(p) - r; }
float ppSdCylinder(vec3 p, float r, float h) { vec2 d = abs(vec2(length(p.xz), p.y)) - vec2(r, h); return min(max(d.x, d.y), 0.) + length(max(d, 0.)); }
float ppSdPlane(vec3 p, vec3 n, float h) { return dot(p, n) + h; }
float ppSmin(float a, float b, float k) { float h = clamp(.5 + .5 * (b - a) / k, 0., 1.); return mix(b, a, h) - k * h * (1. - h); }
float ppSdBox2(vec2 p, vec2 b) { vec2 d = abs(p) - b; return length(max(d, 0.)) + min(max(d.x, d.y), 0.); }

// Normal of an SDF by the tetrahedron method. MAPFN(vec3) -> float.
// eps sets the scale the normal sees: see pp_bevel for using a large eps on purpose.
#define PP_SDF_NORMAL(MAPFN, P, EPS) normalize( \
    vec3( 1,-1,-1) * MAPFN((P) + vec3( 1,-1,-1) * (EPS)) + \
    vec3(-1,-1, 1) * MAPFN((P) + vec3(-1,-1, 1) * (EPS)) + \
    vec3(-1, 1,-1) * MAPFN((P) + vec3(-1, 1,-1) * (EPS)) + \
    vec3( 1, 1, 1) * MAPFN((P) + vec3( 1, 1, 1) * (EPS)))

// ---------- camera ----------
// A look-at camera: returns the ray direction for pixel position uv in
// [-aspect..aspect] x [-1..1]. fov is the vertical field of view in degrees.
vec3 ppCameraRay(vec3 ro, vec3 target, float fovDeg, float roll, vec2 uv) {
    vec3 f = normalize(target - ro);
    vec3 r = normalize(cross(f, vec3(sin(roll), cos(roll), 0.)));
    vec3 u = cross(r, f);
    float z = 1. / tan(radians(fovDeg) * .5);
    return normalize(uv.x * r + uv.y * u + z * f);
}

// ---------- colour maths ----------
// Shade in linear light, tone map once at the end, then encode sRGB.
// Never mix, light or blur colours that are still sRGB-encoded.
float ppLuma(vec3 c) { return dot(c, vec3(.2126, .7152, .0722)); }
vec3 ppSrgbToLinear(vec3 c) { return mix(c / 12.92, pow((c + .055) / 1.055, vec3(2.4)), step(.04045, c)); }
vec3 ppLinearToSrgb(vec3 c) { c = max(c, 0.); return mix(c * 12.92, 1.055 * pow(c, vec3(1. / 2.4)) - .055, step(.0031308, c)); }
// ACES filmic fit (Narkowicz): highlights roll off instead of clipping.
vec3 ppAces(vec3 x) { return clamp((x * (2.51 * x + .03)) / (x * (2.43 * x + .59) + .14), 0., 1.); }
// Exposure in stops, then tone map, then sRGB: the last line of every shader.
vec3 ppFinish(vec3 linear, float exposureStops) { return ppLinearToSrgb(ppAces(linear * exp2(exposureStops))); }
// Distance fog that subtracts contrast instead of adding grey: blends toward
// the sky colour with optical depth, so far things sit in the air.
vec3 ppAerial(vec3 col, vec3 fogCol, float dist, float density) { return mix(fogCol, col, exp(-dist * density)); }

#endif
