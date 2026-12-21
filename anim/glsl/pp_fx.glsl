// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_fx: small procedural elements that move: fire, sparks, embers, smoke,
// rain, snow, lightning, flicker, shimmer, glow pulse. Each takes a point
// q in the element's own box (0..1 on both axes, y up) and the time, and
// returns premultiplied linear colour and coverage. Lay them over a still
// image to bring one thing to life (the comic panel kind "element"), or
// over any scene. Needs pp_core.

#ifndef PP_FX
#define PP_FX

#define PP_FX_FIRE      0
#define PP_FX_SPARKS    1
#define PP_FX_EMBERS    2
#define PP_FX_SMOKE     3
#define PP_FX_RAIN      4
#define PP_FX_SNOW      5
#define PP_FX_LIGHTNING 6
#define PP_FX_FLICKER   7   // a light that flickers (bulb, candle, sign)
#define PP_FX_SHIMMER   8   // heat or water shimmer: returns a uv offset in .xy, alpha 0
#define PP_FX_GLOW      9   // a slow glow pulse

// Fire: flames rising from the bottom edge of the box.
vec4 ppFxFire(vec2 q, float t, float seed) {
    vec2 p = vec2((q.x - .5) * 2., q.y);
    float n = ppFbm2(vec2(p.x * 3., p.y * 2. - t * 2.2) + seed * 9., 5);
    float shape = (1. - p.y) * (1. - pow(abs(p.x) / max(1. - p.y * .7, .05), 2.));
    float f = clamp(shape * 1.6 - n * 1.1 + .15, 0., 1.);
    f = smoothstep(0., .9, f);
    vec3 col = mix(vec3(1.2, .25, .02), vec3(3.5, 1.8, .4), f) * f * (1. + 2. * f * f);
    return vec4(col, f * .9);
}
// Sparks: bright streaks flying up and out from the bottom centre, falling
// back under gravity.
vec4 ppFxSparks(vec2 q, float t, float seed) {
    vec3 acc = vec3(0); float a = 0.;
    for (int i = 0; i < 28; i++) {
        float fi = float(i) + seed * 31.;
        float life = 1.2 + ppHash11(fi) * .8;
        float tt = mod(t + ppHash11(fi + 3.) * life, life);
        vec2 v = vec2((ppHash11(fi + 7.) - .5) * 1.4, .9 + ppHash11(fi + 11.) * .8);
        vec2 pos = vec2(.5, .05) + v * tt + vec2(0., -.9) * tt * tt;
        vec2 vel = v + vec2(0., -1.8) * tt;
        vec2 d = q - pos;
        float along = dot(d, normalize(vel)), across = length(d - normalize(vel) * along);
        float streak = smoothstep(.006, 0., across) * smoothstep(-.05 * length(vel), 0., along) * smoothstep(.01, 0., along);
        float fade = 1. - tt / life;
        acc += vec3(3., 1.6, .5) * streak * fade * 3.; a += streak * fade;
    }
    return vec4(acc, clamp(a, 0., 1.));
}
// Embers: slow glowing motes drifting up and sideways.
vec4 ppFxEmbers(vec2 q, float t, float seed) {
    vec3 acc = vec3(0);
    for (int i = 0; i < 20; i++) {
        float fi = float(i) + seed * 13.;
        float y = fract(ppHash11(fi) + t * (.08 + .06 * ppHash11(fi + 1.)));
        float x = ppHash11(fi + 2.) + .08 * sin(t * (1. + ppHash11(fi + 3.)) + fi);
        float d = length(q - vec2(fract(x), y));
        float glow = smoothstep(.012, 0., d) + .25 * smoothstep(.04, 0., d);
        acc += vec3(2.5, .8, .2) * glow * (.5 + .5 * sin(t * 7. + fi)) * (1. - y);
    }
    return vec4(acc, 0.);
}
// Smoke: soft, rising, curling.
vec4 ppFxSmoke(vec2 q, float t, float seed) {
    vec2 p = q + vec2(.08 * sin(q.y * 4. + t * .7), -t * .12);
    float n = ppFbm2(p * vec2(3., 2.) + seed * 5. + ppFbm2(p * 2. + t * .1, 3), 5);
    float a = smoothstep(.45, .8, n) * smoothstep(0., .25, q.y) * smoothstep(1., .55, q.y) * .7;
    return vec4(vec3(.5) * a, a);
}
// Rain: fast slanted streaks.
vec4 ppFxRain(vec2 q, float t, float seed) {
    vec2 p = vec2(q.x + q.y * .15, q.y);
    vec2 g = vec2(p.x * 60., p.y * 6. + t * 14. + ppHash11(floor(p.x * 60.) + seed) * 10.);
    float drop = smoothstep(.06, 0., abs(fract(g.x) - .5)) * smoothstep(.0, .3, fract(g.y)) * smoothstep(.6, .3, fract(g.y));
    drop *= step(.6, ppHash11(floor(p.x * 60.) * 7. + floor(g.y)));
    return vec4(vec3(.7, .75, .8) * drop * .6, drop * .5);
}
// Snow: flakes drifting down, three depth layers.
vec4 ppFxSnow(vec2 q, float t, float seed) {
    vec3 acc = vec3(0); float a = 0.;
    for (int l = 0; l < 3; l++) {
        float s = 8. + float(l) * 6.;
        vec2 p = q * s + vec2(sin(t * .5 + float(l)) * .5, t * (1.2 - float(l) * .3)) + seed * 7.;
        vec2 g = floor(p), f = fract(p) - .5;
        vec2 o = ppHash22(g + float(l) * 17.) - .5;
        float d = length(f - o * .7);
        float flake = smoothstep(.08 - float(l) * .02, 0., d) * step(.4, ppHash12(g * 3.1 + float(l)));
        acc += vec3(1.) * flake; a += flake;
    }
    return vec4(acc, clamp(a, 0., 1.));
}
// Lightning: a jagged bolt that strikes for a fraction of a second every few seconds.
vec4 ppFxLightning(vec2 q, float t, float seed) {
    float period = 3.5, k = floor(t / period), ph = fract(t / period) * period;
    float on = step(ph, .12) + step(.2, ph) * step(ph, .28);
    if (on < .5) return vec4(0);
    float x = .5 + (ppHash11(k + seed) - .5) * .5;
    for (int i = 0; i < 6; i++) x += (ppNoise2(vec2(q.y * pow(2., float(i)) * 4., k * 13. + float(i))) - .5) * .25 / pow(1.7, float(i));
    float d = abs(q.x - x);
    float bolt = smoothstep(.006, 0., d) + .4 * smoothstep(.05, 0., d);
    return vec4(vec3(2.5, 2.8, 4.) * bolt, clamp(bolt, 0., 1.));
}
// Flicker: brightness multiplier around 1 for a light that won't hold still.
float ppFxFlicker(float t, float seed) {
    float n = ppNoise2(vec2(t * 9., seed)) * .6 + ppNoise2(vec2(t * 31., seed + 4.)) * .4;
    float drop = step(.93, ppHash11(floor(t * 6.) + seed));                      // the odd brownout
    return mix(.75 + .5 * n, .15, drop);
}
// Shimmer: a small uv offset to apply to whatever is under it.
vec2 ppFxShimmer(vec2 q, float t, float strength) {
    return strength * vec2(ppNoise2(q * 18. + vec2(0, t * 2.)) - .5, ppNoise2(q * 18. + vec2(7, t * 2.3)) - .5);
}

// One entry point by kind. tint scales the colour.
vec4 ppFx(int kind, vec2 q, float t, float seed, vec3 tint) {
    vec4 r = vec4(0);
    if (kind == PP_FX_FIRE) r = ppFxFire(q, t, seed);
    else if (kind == PP_FX_SPARKS) r = ppFxSparks(q, t, seed);
    else if (kind == PP_FX_EMBERS) r = ppFxEmbers(q, t, seed);
    else if (kind == PP_FX_SMOKE) r = ppFxSmoke(q, t, seed);
    else if (kind == PP_FX_RAIN) r = ppFxRain(q, t, seed);
    else if (kind == PP_FX_SNOW) r = ppFxSnow(q, t, seed);
    else if (kind == PP_FX_LIGHTNING) r = ppFxLightning(q, t, seed);
    else if (kind == PP_FX_GLOW) { float g = (.6 + .4 * sin(t * 2. + seed)) * smoothstep(.5, 0., length(q - .5)); r = vec4(vec3(g), 0.); }
    return vec4(r.rgb * tint, r.a);
}

#endif
