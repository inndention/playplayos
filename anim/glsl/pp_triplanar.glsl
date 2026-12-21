// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_triplanar: texture anything without UVs. The texture is projected
// along the world X, Y and Z axes and the three are blended by the surface
// normal. Good for rock, terrain, concrete, kitbashed greebles and fast
// look development. The catch: the blend zone can smear on 45-degree
// slopes, so keep `sharpness` high (4 to 8) and the texture busy.
// Needs pp_core.

#ifndef PP_TRIPLANAR
#define PP_TRIPLANAR

// Blend weights for the three projections (x, y, z planes).
vec3 ppTriWeights(vec3 n, float sharpness) {
    vec3 w = pow(abs(n), vec3(sharpness));
    return w / (w.x + w.y + w.z);
}

// Triplanar sample of a texture. p world position, n world normal,
// scale = texture repeats per metre.
vec4 ppTriplanar(sampler2D tex, vec3 p, vec3 n, float scale, float sharpness) {
    vec3 w = ppTriWeights(n, sharpness);
    return texture(tex, p.zy * scale) * w.x + texture(tex, p.xz * scale) * w.y + texture(tex, p.xy * scale) * w.z;
}

// Triplanar with a procedural 2D pattern. FN(vec2) -> float or vec3.
#define PP_TRIPLANAR_FN(FN, P, N, SCALE, SHARP) ( \
    FN((P).zy * (SCALE)) * ppTriWeights(N, SHARP).x + \
    FN((P).xz * (SCALE)) * ppTriWeights(N, SHARP).y + \
    FN((P).xy * (SCALE)) * ppTriWeights(N, SHARP).z)

// Triplanar bump from a procedural height FN(vec2) -> float: perturbs the
// normal so the texture also catches light (whiteout-style blend).
#define PP_TRIPLANAR_BUMP(FN, P, N, SCALE, SHARP, STRENGTH) ppTriBumpCombine(N, SHARP, STRENGTH, \
    vec2(FN((P).zy * (SCALE) + vec2(.01, 0)) - FN((P).zy * (SCALE)), FN((P).zy * (SCALE) + vec2(0, .01)) - FN((P).zy * (SCALE))), \
    vec2(FN((P).xz * (SCALE) + vec2(.01, 0)) - FN((P).xz * (SCALE)), FN((P).xz * (SCALE) + vec2(0, .01)) - FN((P).xz * (SCALE))), \
    vec2(FN((P).xy * (SCALE) + vec2(.01, 0)) - FN((P).xy * (SCALE)), FN((P).xy * (SCALE) + vec2(0, .01)) - FN((P).xy * (SCALE))))

vec3 ppTriBumpCombine(vec3 n, float sharpness, float strength, vec2 gx, vec2 gy, vec2 gz) {
    vec3 w = ppTriWeights(n, sharpness);
    gx *= strength * 100.; gy *= strength * 100.; gz *= strength * 100.;
    // Each projection's gradient becomes a tangent-space tilt on its axes.
    vec3 nx = vec3(0., -gx.y, -gx.x);
    vec3 ny = vec3(-gy.x, 0., -gy.y);
    vec3 nz = vec3(-gz.x, -gz.y, 0.);
    return normalize(n + nx * w.x + ny * w.y + nz * w.z);
}

#endif
