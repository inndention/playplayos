// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_cards: 2.5D multi-plane parallax. Flat alpha cards (distant ridges,
// cloud banks, dust sheets, light shafts, nebula wisps, star fields) are
// stacked at staggered depths and drift at different speeds. The eye reads
// the differential motion as huge volume, for a tiny fraction of the cost
// of real volumetrics. The catch: each card is flat, so keep the camera's
// rotation small and its motion mostly sideways or forward; big orbits
// reveal the planes. Several thin cards beat one thick one.
//
// Cards face along `axis` (the camera's rough forward direction). Each card
// is the plane dot(p, axis) = dist. Colours are linear; cards return
// premultiplied colour and alpha.
// Needs pp_core.

#ifndef PP_CARDS
#define PP_CARDS

#define PP_CARD_RIDGE   0   // mountain/hill silhouette, opaque below its edge
#define PP_CARD_CLOUDS  1   // soft cloud bank
#define PP_CARD_DUST    2   // thin haze or dust sheet
#define PP_CARD_SHAFTS  3   // light shafts (added, not layered)
#define PP_CARD_WISPS   4   // nebula wisps (added, coloured by tint)
#define PP_CARD_STARS   5   // star field (added)
#define PP_CARD_CITY    6   // distant city: blocky skyline with lit windows

struct PPCard {
    int   kind;
    float dist;      // plane distance along axis from the world origin
    float scale;     // pattern size in metres
    float height;    // ridge/city/cloud vertical placement (metres in card space)
    vec2  drift;     // metres per second the pattern slides (wind, orbit)
    vec3  tint;      // linear colour
    float density;   // 0..1 overall strength
    float seed;
};

PPCard ppCard(int kind, float dist, float scale, float height, vec2 drift, vec3 tint, float density, float seed) {
    PPCard c; c.kind = kind; c.dist = dist; c.scale = scale; c.height = height; c.drift = drift;
    c.tint = tint; c.density = density; c.seed = seed; return c;
}

// Pattern of one card at card-space point q (metres). Returns premultiplied
// rgba; for added kinds alpha is 0.
vec4 ppCardPattern(PPCard c, vec2 q, float time, float night) {
    vec2 s = (q + c.drift * time) / c.scale + c.seed * 17.;
    if (c.kind == PP_CARD_RIDGE) {
        float edge = c.height + c.scale * (ppFbm2(vec2(s.x * .6, c.seed), 5) - .5) * .9;
        float a = smoothstep(.02 * c.scale, -.02 * c.scale, q.y - edge);
        return vec4(c.tint * a, a);
    }
    if (c.kind == PP_CARD_CLOUDS) {
        float band = exp(-pow((q.y - c.height) / c.scale, 2.) * 1.5);
        float f = ppFbm2(s * vec2(.5, 1.2), 6);
        float a = smoothstep(.45, .75, f * band + .25 * band) * c.density;
        vec3 col = c.tint * (.75 + .5 * ppFbm2(s * 1.3 + 4., 4));       // self-shading
        return vec4(col * a, a);
    }
    if (c.kind == PP_CARD_DUST) {
        float a = ppFbm2(s * vec2(.3, 1.6), 4) * c.density * .5;
        return vec4(c.tint * a, a);
    }
    if (c.kind == PP_CARD_SHAFTS) {
        vec2 r = ppRot(.35) * s;
        float a = pow(ppNoise2(vec2(r.x * 3., time * .05 + c.seed)), 3.) * smoothstep(-2., 2., -r.y) * c.density;
        return vec4(c.tint * a, 0.);
    }
    if (c.kind == PP_CARD_WISPS) {
        float f = ppFbm2(s + ppFbm2(s * .7 + 3., 4) * 1.8, 6);
        float a = smoothstep(.45, .95, f) * c.density;
        vec3 col = mix(c.tint, c.tint.zxy, ppFbm2(s * .5 + 8., 3));
        return vec4(col * a, 0.);
    }
    if (c.kind == PP_CARD_STARS) {
        vec2 g = floor(s * 6.), f = fract(s * 6.) - .5;
        vec2 o = ppHash22(g) - .5;
        float b = pow(ppHash12(g + 3.), 18.);
        float a = smoothstep(.06, 0., length(f - o * .8)) * b * c.density * 8.;
        return vec4(c.tint * a, 0.);
    }
    // PP_CARD_CITY
    float bw = floor(s.x * 2.);
    float top = c.height + c.scale * (.15 + .6 * pow(ppHash11(bw + c.seed), 2.));
    float a = step(q.y, top);
    vec2 w = fract(vec2(s.x * 16., q.y / c.scale * 22.));
    float win = step(.3, w.x) * step(w.x, .7) * step(.35, w.y) * step(w.y, .75);
    float lit = step(1. - .55 * night, ppHash12(floor(vec2(s.x * 16., q.y / c.scale * 22.)) + c.seed));
    vec3 col = c.tint * a + vec3(1., .75, .45) * win * lit * a * 2. * night;
    return vec4(col, a);
}

// Trace one card: intersects the ray with the card's plane and samples it.
// up is the world up. Returns premultiplied rgba; hitT is the distance
// along the ray to the card (negative if the ray misses or it is behind).
vec4 ppCardTrace(PPCard c, vec3 ro, vec3 rd, vec3 axis, vec3 up, float time, float night, out float hitT) {
    float den = dot(rd, axis);
    hitT = -1.;
    if (abs(den) < 1e-4) return vec4(0);
    float t = (c.dist - dot(ro, axis)) / den;
    if (t <= 0.) return vec4(0);
    hitT = t;
    vec3 p = ro + rd * t;
    vec3 right = normalize(cross(up, axis));
    vec3 u = cross(axis, right);
    return ppCardPattern(c, vec2(dot(p, right), dot(p, u)), time, night);
}

// Lay one traced card over a colour, far to near: call it for the farthest
// card first. Air between the eye and the card fades it toward fogCol.
vec3 ppCardOver(vec3 under, vec4 card, float hitT, vec3 fogCol, float fogDensity) {
    if (hitT <= 0.) return under;
    float air = exp(-hitT * fogDensity);
    vec3 col = mix(fogCol * card.a, card.rgb, air);
    return under * (1. - card.a) + col;
}

#endif
