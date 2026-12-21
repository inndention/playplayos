// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Example: triplanar texturing. Lumpy SDF boulders on a sandy slope with
// no UVs anywhere: strata, lichen and grain are projected along the three
// world axes and blended by the normal, and the same pattern bumps the
// normal so it catches the light. uParam.x sets the blend sharpness
// (0 = soft and smeary, 1 = crisp).

float strata(vec2 q) { return ppFbm2(vec2(q.x * .15, q.y * 2.2), 5); }
float grain(vec2 q) { return ppNoise2(q * 9.) * .5 + ppFbm2(q * 2., 4) * .5; }

float rocks(vec3 p) {
    vec3 q = p; q.xz = mod(q.xz + 2., 4.) - 2.;
    vec2 id = floor((p.xz + 2.) / 4.);
    float r = .9 + .6 * ppHash12(id);
    float d = length(q * vec3(1., 1.4, 1.) - vec3(0, r * .4, 0)) - r;
    return d + (ppFbm3(p * 1.6, 4) - .5) * .5;
}
float scene(vec3 p) { return min(rocks(p) * .7, p.y + .2 * ppFbm2(p.xz * .4, 3)); }

vec3 ppScene(vec2 uv) {
    vec3 ro = vec3(uTime * .6, 2.2, -6.);
    vec3 rd = ppCameraRay(ro, ro + vec3(.2, -.7, 4.), 55., 0., uv);
    float t = 0.;
    for (int i = 0; i < 200; i++) { float d = scene(ro + rd * t); if (d < 1e-3 || t > 60.) break; t += d; }
    vec3 sky = mix(vec3(.7, .75, .8), vec3(.35, .5, .75), clamp(rd.y * 2., 0., 1.));
    if (t > 60.) return sky;
    vec3 p = ro + rd * t;
    ppDepth = t;
    vec3 n = PP_SDF_NORMAL(scene, p, 2e-3);
    float sharp = mix(1.5, 8., uParam.x);
    PPMaterial m;
    if (rocks(p) * .7 < p.y + .2 * ppFbm2(p.xz * .4, 3)) {
        float s = PP_TRIPLANAR_FN(strata, p, n, .6, sharp);
        float lichen = smoothstep(.55, .7, PP_TRIPLANAR_FN(grain, p, n, 1.3, sharp)) * smoothstep(.2, .8, n.y);
        vec3 stone = mix(vec3(.16, .14, .12), vec3(.5, .45, .4), smoothstep(.3, .7, s));
        m = ppMaterial(mix(stone, vec3(.45, .5, .2), lichen), ppRoughness(.75, p, .8, .4), 0.);
        n = PP_TRIPLANAR_BUMP(strata, p, n, .6, sharp, .35);
    } else {
        m = ppMaterial(vec3(.38, .32, .24) * (.85 + .3 * PP_TRIPLANAR_FN(grain, p, n, 2., sharp)), .9, 0.);
    }
    vec3 sun = normalize(vec3(.6, .55, -.3));
    vec3 col = ppLight(m, n, -rd, sun, vec3(1., .92, .8) * 2.2) + ppAmbient(m, n, -rd, sky * .6, vec3(.15, .12, .1), 1.);
    return ppAerial(col, sky, t, .012);
}
