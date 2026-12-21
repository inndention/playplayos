// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Example: materials that don't read as plastic. A painted steel crate on
// a concrete floor: binary metalness (paint is 0, bare steel is 1), three
// scales of roughness breakup, paint worn off the convex edges and where
// hands grab the handles, a projected hazard-stripe decal, and rust streaks
// running down from the top edge. uParam.x sets how worn it is.

float crate(vec3 p) {
    float body = ppSdRoundBox(p - vec3(0, .45, 0), vec3(.7, .45, .45), .025);
    float lid = ppSdRoundBox(p - vec3(0, .93, 0), vec3(.74, .04, .49), .015);
    vec3 hp = vec3(abs(p.x) - .72, p.y - .62, p.z);
    float handle = ppSdBox(hp, vec3(.04, .03, .18)) - .012;
    return min(min(body, lid), handle);
}
float scene(vec3 p) { return min(crate(p), p.y); }

vec3 ppScene(vec2 uv) {
    float a = uTime * .25;
    vec3 ro = vec3(2.4 * sin(a), 1.35, -2.4 * cos(a));
    vec3 rd = ppCameraRay(ro, vec3(0, .45, 0), 45., 0., uv);
    float t = 0.;
    for (int i = 0; i < 160; i++) { float d = scene(ro + rd * t); if (d < 1e-4 || t > 20.) break; t += d; }
    vec3 sky = vec3(.32, .35, .4);
    if (t > 20.) return sky * .4;
    vec3 p = ro + rd * t;
    ppDepth = t;
    vec3 n = PP_BEVEL_NORMAL(scene, p, .006);
    vec3 key = normalize(vec3(.5, .9, -.4));
    PPMaterial m;
    float shadow = 1.;
    if (p.y < 1e-3) {
        m = ppMaterial(vec3(.2, .19, .18) * (.8 + .3 * ppFbm2(p.xz * 3., 4)), ppRoughness(.8, p, .6, .4), 0.);
        // Soft contact shadow under the crate.
        float s = 1.; float h = .02;
        for (int i = 0; i < 24; i++) { float d = crate(p + key * h); s = min(s, 10. * d / h); h += clamp(d, .02, .2); if (h > 3.) break; }
        shadow = clamp(s, 0., 1.);
    } else {
        float curv = PP_CURVATURE(crate, p, .01);
        float touch = smoothstep(.12, .0, length(vec3(abs(p.x) - .72, p.y - .62, p.z * .3)));
        float wear = ppWear(curv * 4., touch, p, mix(.2, 1.2, uParam.x));
        PPMaterial paint = ppMaterial(vec3(.08, .22, .12), ppRoughness(.55, p, .25, .6), 0.);
        // Hazard decal projected onto the front face (decal space: x across, y up, z out).
        vec3 dec = ppDecalBox(p - vec3(0, .45, -.45), vec2(.3, .16), .05);
        float stripe = ppDecalStripe(dec.xy, 5.) * dec.z;
        float plate = dec.z * step(abs(dec.x - .5), .46) * step(abs(dec.y - .5), .4);
        paint.albedo = mix(paint.albedo, vec3(.75, .55, .05), plate * (1. - stripe));
        paint.albedo = mix(paint.albedo, vec3(.02), stripe);
        // Rust streaks from the lid edge down the sides.
        float rust = ppStreaks(p, .9 - p.y, .5) * smoothstep(.2, .9, ppNoise3(p * 6.)) * uParam.x;
        paint.albedo = mix(paint.albedo, vec3(.25, .1, .04), rust * .8);
        paint.roughness = mix(paint.roughness, .95, rust);
        m = ppWorn(paint, vec3(.62, .62, .6), wear);
    }
    vec3 col = ppLight(m, n, -rd, key, vec3(1., .95, .88) * 3.5) * shadow;
    col += ppAmbient(m, n, -rd, sky, vec3(.1, .09, .08), .9);
    return col;
}
