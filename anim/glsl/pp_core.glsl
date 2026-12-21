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

// Where a world direction lands on screen for the camera above: .xy in
// 0..1 screen uv, .z visibility (1 in front and on screen, fading off it).
vec3 ppSunScreen(vec3 ro, vec3 target, float fovDeg, float roll, vec3 dir, float aspect) {
    vec3 f = normalize(target - ro);
    vec3 r = normalize(cross(f, vec3(sin(roll), cos(roll), 0.)));
    vec3 u = cross(r, f);
    float z = 1. / tan(radians(fovDeg) * .5);
    float d = dot(dir, f);
    if (d <= 0.) return vec3(0);
    vec2 s = vec2(dot(dir, r), dot(dir, u)) * z / d;     // -aspect..aspect, -1..1
    vec2 uv = vec2(s.x / aspect, s.y) * .5 + .5;
    float vis = smoothstep(.0, .25, d) * (1. - smoothstep(.6, 1.1, max(abs(uv.x - .5), abs(uv.y - .5)) * 2. - .4));
    return vec3(uv, vis);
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

// ---------- easing (Blender F-curve style) ----------
// Keyframed motion should start and stop like a camera operator would:
// slow in, slow out. t is 0..1.
float ppEaseInOut(float t) { t = clamp(t, 0., 1.); return t * t * t * (t * (t * 6. - 15.) + 10.); }  // smootherstep
float ppEaseOut(float t) { t = clamp(t, 0., 1.); return 1. - pow(1. - t, 3.); }
float ppEaseIn(float t) { t = clamp(t, 0., 1.); return t * t * t; }
// Cubic bezier ease with handles (x1, y1, x2, y2), like a Blender F-curve
// or CSS cubic-bezier: solves x(s) = t by Newton steps, returns y(s).
float ppBezierEase(float t, vec4 h) {
    t = clamp(t, 0., 1.);
    float s = t;
    for (int i = 0; i < 6; i++) {
        float x = 3. * (1. - s) * (1. - s) * s * h.x + 3. * (1. - s) * s * s * h.z + s * s * s - t;
        float dx = 3. * (1. - s) * (1. - s) * h.x + 6. * (1. - s) * s * (h.z - h.x) + 3. * s * s * (1. - h.z);
        s = clamp(s - x / max(dx, 1e-4), 0., 1.);
    }
    return 3. * (1. - s) * (1. - s) * s * h.y + 3. * (1. - s) * s * s * h.w + s * s * s;
}
// Damped spring settling from 0 to 1: overshoot then settle (camera stops, pops).
float ppSpring(float t, float freq, float damping) { return 1. - exp(-damping * t) * cos(freq * t); }

// ---------- distance-field lighting (as in UE5's distance field shadows/AO) ----------
// Soft shadow by marching the SDF toward the light: the closest miss along
// the way sets the penumbra. k larger = harder shadow (8 to 32).
#define PP_SOFT_SHADOW(MAPFN, RO, RD, TMIN, TMAX, K, RESULT) { \
    float res_ = 1., t_ = (TMIN), ph_ = 1e10; \
    for (int i_ = 0; i_ < 64; i_++) { \
        float h_ = MAPFN((RO) + (RD) * t_); \
        float y_ = h_ * h_ / (2. * ph_); float d_ = sqrt(max(h_ * h_ - y_ * y_, 0.)); \
        res_ = min(res_, (K) * d_ / max(1e-4, t_ - y_)); ph_ = h_; t_ += clamp(h_, .01, .5); \
        if (res_ < 1e-3 || t_ > (TMAX)) break; } \
    RESULT = clamp(res_, 0., 1.); }
// Ambient occlusion from five SDF samples along the normal.
#define PP_AO(MAPFN, P, N, RESULT) { \
    float occ_ = 0., sca_ = 1.; \
    for (int i_ = 0; i_ < 5; i_++) { float h_ = .01 + .12 * float(i_) / 4.; \
        occ_ += (h_ - MAPFN((P) + (N) * h_)) * sca_; sca_ *= .95; } \
    RESULT = clamp(1. - 3. * occ_, 0., 1.); }

#endif
