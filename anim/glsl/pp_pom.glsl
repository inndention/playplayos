// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_pom: parallax occlusion mapping and steep parallax.
// A flat surface pretends to have depth (bricks, cobbles, panels, grates):
// the view ray is marched through a height map in texture space and the
// texture coordinates move to where it hits. It also gives self-occlusion
// and a soft self-shadow. Cost is a few dozen texture reads per pixel, no
// geometry. The catch: silhouettes stay flat at grazing angles, so use it
// on surfaces seen mostly face-on, or hide the edges (trim, a corner, fog).
//
// Conventions: tangent space has x = u, y = v, z = the surface normal.
// viewTS points from the surface toward the eye (z > 0). Height is 1 at the
// top of the surface and 0 at the deepest point. `depth` is how deep the
// height map goes, in uv units (0.02 to 0.1 is usual).
// Needs pp_core.

#ifndef PP_POM
#define PP_POM

// Build tangent-space vectors for a plane: n the normal, t the u axis.
vec3 ppToTangent(vec3 v, vec3 n, vec3 t) { vec3 b = cross(n, t); return vec3(dot(v, t), dot(v, b), dot(v, n)); }

// Declare a POM function for a procedural height HEIGHTFN(vec2) -> float.
//   PP_DECLARE_POM(pomBricks, bricksHeight)
// gives
//   vec3  pomBricks(vec2 uv, vec3 viewTS, float depth, int maxSteps)
//         .xy the shifted uv, .z the height there (0..1, for ambient occlusion)
// Steep parallax is the same march without the final interpolation; POM
// interpolates between the last two layers to remove the stair-steps.
#define PP_DECLARE_POM(NAME, HEIGHTFN) \
vec3 NAME(vec2 uv, vec3 viewTS, float depth, int maxSteps) { \
    float n = mix(float(maxSteps), float(maxSteps) * .25, clamp(viewTS.z, 0., 1.)); \
    float layer = 1. / n; \
    vec2 stepUV = -viewTS.xy / max(viewTS.z, .08) * depth * layer; \
    float rayH = 1.; vec2 cur = uv; float h = HEIGHTFN(cur); \
    float prevRay = 1., prevH = h; vec2 prevUV = uv; \
    for (int i = 0; i < 128; i++) { \
        if (float(i) >= n || rayH <= h) break; \
        prevUV = cur; prevRay = rayH; prevH = h; \
        cur += stepUV; rayH -= layer; h = HEIGHTFN(cur); \
    } \
    float after = h - rayH, before = prevH - prevRay; \
    float w = clamp(after / (after - before + 1e-5), 0., 1.); \
    vec2 hit = mix(cur, prevUV, w); \
    return vec3(hit, HEIGHTFN(hit)); \
}

// Soft self-shadow: march from the hit point toward the light through the
// same height field. Returns 0 (fully shadowed) .. 1 (lit).
//   PP_DECLARE_POM_SHADOW(pomBricksShadow, bricksHeight)
//   float pomBricksShadow(vec2 hitUV, float hitH, vec3 lightTS, float depth, int steps)
#define PP_DECLARE_POM_SHADOW(NAME, HEIGHTFN) \
float NAME(vec2 uv, float h0, vec3 lightTS, float depth, int steps) { \
    if (lightTS.z <= 0.) return 0.; \
    float layer = (1. - h0) / float(steps); \
    vec2 stepUV = lightTS.xy / max(lightTS.z, .08) * depth * layer; \
    float rayH = h0, s = 1.; vec2 cur = uv; \
    for (int i = 1; i <= 32; i++) { \
        if (i > steps) break; \
        cur += stepUV; rayH += layer; \
        float d = HEIGHTFN(cur) - rayH; \
        if (d > 0.) s = min(s, 1. - clamp(d * 12. * (1. - float(i) / float(steps + 1)), 0., 1.)); \
    } \
    return s; \
}

// The same march for a height texture (red channel = height).
vec3 ppPomTex(sampler2D heightTex, vec2 uv, vec3 viewTS, float depth, int maxSteps) {
    float n = mix(float(maxSteps), float(maxSteps) * .25, clamp(viewTS.z, 0., 1.));
    float layer = 1. / n;
    vec2 stepUV = -viewTS.xy / max(viewTS.z, .08) * depth * layer;
    vec2 dx = dFdx(uv), dy = dFdy(uv);   // keep mip selection stable inside the loop
    float rayH = 1.; vec2 cur = uv; float h = textureGrad(heightTex, cur, dx, dy).r;
    float prevRay = 1., prevH = h; vec2 prevUV = uv;
    for (int i = 0; i < 128; i++) {
        if (float(i) >= n || rayH <= h) break;
        prevUV = cur; prevRay = rayH; prevH = h;
        cur += stepUV; rayH -= layer; h = textureGrad(heightTex, cur, dx, dy).r;
    }
    float after = h - rayH, before = prevH - prevRay;
    vec2 hit = mix(cur, prevUV, clamp(after / (after - before + 1e-5), 0., 1.));
    return vec3(hit, textureGrad(heightTex, hit, dx, dy).r);
}

// Normal from a procedural height field at uv (for lighting the result).
// Returns a tangent-space normal; turn it back with t, b, n.
#define PP_HEIGHT_NORMAL(HEIGHTFN, UV, DEPTH, E) normalize(vec3( \
    (HEIGHTFN((UV) - vec2(E, 0)) - HEIGHTFN((UV) + vec2(E, 0))) * (DEPTH) / (2. * (E)), \
    (HEIGHTFN((UV) - vec2(0, E)) - HEIGHTFN((UV) + vec2(0, E))) * (DEPTH) / (2. * (E)), 1.))

// Ready-made height fields (uv in tiles): bricks, cobbles and panels.
float ppHeightBricks(vec2 uv) {
    vec2 b = uv * vec2(1., 2.);
    b.x += step(1., mod(b.y, 2.)) * .5;
    vec2 f = fract(b), id = floor(b);
    vec2 e = min(f, 1. - f) * vec2(1., .5);
    float mortar = smoothstep(.015, .05, min(e.x, e.y));
    float face = .85 + .15 * ppNoise2(uv * 9. + id * 3.7) - .08 * ppHash12(id);
    return mortar * face;
}
float ppHeightCobbles(vec2 uv) {
    vec2 i = floor(uv), f = fract(uv);
    float d1 = 8., d2 = 8.;
    for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) {
        vec2 g = vec2(x, y), o = ppHash22(i + g) * .7 + .15;
        float d = length(g + o - f);
        if (d < d1) { d2 = d1; d1 = d; } else if (d < d2) d2 = d;
    }
    float edge = d2 - d1;                  // distance to the cell border
    return smoothstep(0., .35, edge) * (.8 + .2 * ppNoise2(uv * 6.));
}
float ppHeightPanels(vec2 uv) {
    vec2 f = fract(uv);
    vec2 e = min(f, 1. - f);
    float seam = smoothstep(.006, .02, min(e.x, e.y));
    float rivet = 1.;
    vec2 r = abs(f - .5);
    vec2 rv = fract(f * 8.) - .5;
    if (max(r.x, r.y) > .44 && max(r.x, r.y) < .48) rivet = 1. + .06 * smoothstep(.22, .1, length(rv));
    return seam * min(rivet, 1.03) * .97;
}

#endif
