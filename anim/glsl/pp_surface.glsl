// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_surface: materials that don't read as plastic.
// - Metalness is binary: a surface is metal (1) or not (0). In-between
//   values only appear where two materials meet (rust edge, chipped paint).
// - Roughness is never flat: ppRoughness() layers a macro, a medium and a
//   micro breakup on the base value.
// - Wear: ppWear() lightens and polishes edges and touch points.
// - Decals: ppDecalBox() projects a decal onto any surface along an axis,
//   to break up tiling without another material.
// - Lighting: ppLight() is GGX specular + Lambert diffuse with Schlick
//   Fresnel, for one light; call it once per light and add.
// Needs pp_core.

#ifndef PP_SURFACE
#define PP_SURFACE

struct PPMaterial {
    vec3  albedo;     // linear; for metal this is the specular colour
    float roughness;  // 0.04 .. 1
    float metal;      // 0 or 1 (blend only at transitions)
    vec3  emissive;   // linear, added unlit
};

PPMaterial ppMaterial(vec3 albedo, float roughness, float metal) {
    PPMaterial m; m.albedo = albedo; m.roughness = roughness; m.metal = metal; m.emissive = vec3(0); return m;
}
PPMaterial ppMix(PPMaterial a, PPMaterial b, float t) {
    PPMaterial m;
    m.albedo = mix(a.albedo, b.albedo, t); m.roughness = mix(a.roughness, b.roughness, t);
    m.metal = mix(a.metal, b.metal, t); m.emissive = mix(a.emissive, b.emissive, t);
    return m;
}

// Multi-scale roughness. p is a world or object position; scale is metres
// per macro cell. amount 0..1 is how far the breakup may move the base.
// Macro: large smudges and patches. Medium: streaks and blotches.
// Micro: fine grain that sparkles in grazing highlights.
float ppRoughness(float base, vec3 p, float scale, float amount) {
    vec3 q = p / scale;
    float macro  = ppFbm3(q * .7, 3) - .5;
    float medium = ppFbm3(q * vec3(4., 9., 4.) + 7.1, 3) - .5;   // stretched: streaks
    float micro  = ppNoise3(q * 60.) - .5;
    return clamp(base + amount * (.55 * macro + .3 * medium + .15 * micro), .04, 1.);
}

// Wear mask 0..1. curvature: positive on convex edges (see ppCurvature in
// pp_bevel). touch: 0..1 where hands, feet or wheels rub (your own mask,
// e.g. near a handle or the floor). p: position for a ragged boundary.
float ppWear(float curvature, float touch, vec3 p, float amount) {
    float edge = smoothstep(.15, .9, curvature);
    float ragged = ppFbm3(p * 18., 3);
    float w = max(edge, touch) * amount;
    return smoothstep(.45, .55, w + (ragged - .5) * .6);
}

// Apply wear: painted surface over a base metal. Where worn, the paint is
// gone, metal shows and gets polished (lower roughness).
PPMaterial ppWorn(PPMaterial paint, vec3 bareMetal, float wear) {
    PPMaterial metal = ppMaterial(bareMetal, max(.18, paint.roughness * .45), 1.);
    PPMaterial m = ppMix(paint, metal, wear);
    // Dirt sits next to wear, not on it: slightly darken and roughen the rim.
    float rim = wear * (1. - wear) * 4.;
    m.albedo *= 1. - .25 * rim; m.roughness = mix(m.roughness, 1., .3 * rim);
    return m;
}

// Box-projected decal. p is the surface position in the decal's own space:
// origin at the decal centre, decal plane = xy, projection along z.
// Returns decal uv 0..1 in .xy and the mask in .z (0 outside the box,
// faded by depth so it doesn't smear down sides).
vec3 ppDecalBox(vec3 p, vec2 halfSize, float halfDepth) {
    vec2 uv = p.xy / halfSize * .5 + .5;
    float inside = step(0., uv.x) * step(uv.x, 1.) * step(0., uv.y) * step(uv.y, 1.);
    float fade = 1. - smoothstep(halfDepth * .6, halfDepth, abs(p.z));
    return vec3(uv, inside * fade);
}
// A ready-made decal: a stencil-like rectangle with a stripe, for hazard
// panels, labels or warning plates. Returns coverage 0..1.
float ppDecalStripe(vec2 uv, float stripes) {
    vec2 c = uv - .5;
    float plate = 1. - smoothstep(.0, .02, ppSdBox2(c, vec2(.46, .4)));
    float band = step(.5, fract((uv.x + uv.y) * stripes));
    return plate * mix(.0, 1., band);
}
// Grime streaks: water stains running down from edges. y is height in
// metres from the top edge (0 at the edge, growing downward).
float ppStreaks(vec3 p, float y, float length_) {
    float s = ppNoise2(vec2(p.x * 14. + p.z * 14., 0.)) * ppNoise2(vec2(p.x * 3.1 + p.z * 3.1, 7.));
    return s * (1. - smoothstep(0., length_, y));
}

// ---------- lighting ----------
float ppGgxD(float nh, float a) { float a2 = a * a; float d = nh * nh * (a2 - 1.) + 1.; return a2 / (PP_PI * d * d); }
float ppSmithG(float nv, float nl, float a) { float k = a * .5; return nv / (nv * (1. - k) + k) * nl / (nl * (1. - k) + k); }
vec3  ppFresnel(vec3 f0, float vh) { return f0 + (1. - f0) * pow(1. - vh, 5.); }

// One light. n normal, v toward the eye, l toward the light, radiance in
// linear units. Returns reflected radiance.
vec3 ppLight(PPMaterial m, vec3 n, vec3 v, vec3 l, vec3 radiance) {
    vec3 h = normalize(v + l);
    float nl = max(dot(n, l), 0.), nv = max(dot(n, v), 1e-3), nh = max(dot(n, h), 0.), vh = max(dot(v, h), 0.);
    float a = max(m.roughness * m.roughness, 2e-3);
    vec3 f0 = mix(vec3(.04), m.albedo, m.metal);
    vec3 F = ppFresnel(f0, vh);
    vec3 spec = ppGgxD(nh, a) * ppSmithG(nv, nl, a) * F / (4. * nv * max(nl, 1e-3));
    vec3 diff = (1. - F) * (1. - m.metal) * m.albedo / PP_PI;
    return (diff + spec) * radiance * nl;
}
// Cheap image-based ambient: a sky/ground gradient for diffuse and a blurred
// version for specular by roughness. occlusion 0..1 from your own AO.
vec3 ppAmbient(PPMaterial m, vec3 n, vec3 v, vec3 skyCol, vec3 groundCol, float occlusion) {
    vec3 f0 = mix(vec3(.04), m.albedo, m.metal);
    float nv = max(dot(n, v), 0.);
    vec3 F = f0 + (max(vec3(1. - m.roughness), f0) - f0) * pow(1. - nv, 5.);
    vec3 r = reflect(-v, n);
    vec3 envD = mix(groundCol, skyCol, n.y * .5 + .5);
    vec3 envS = mix(groundCol, skyCol, smoothstep(-.2 - m.roughness, .2 + m.roughness, r.y));
    return ((1. - F) * (1. - m.metal) * m.albedo * envD + F * envS) * occlusion;
}

#endif
