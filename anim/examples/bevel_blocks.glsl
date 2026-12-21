// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Example: rounded edges in the shading only. Two rows of the same sharp
// metal and plastic blocks under a studio key and rim light. The back row
// uses the sharp SDF normal and its edges vanish; the front row uses
// PP_BEVEL_NORMAL and every edge catches a thin highlight. The geometry is
// identical. uParam.x sets the bevel radius (0..1 -> 0..2 cm).

float blocks(vec3 p) {
    vec3 q = p; q.x = mod(q.x + .6, 1.2) - .6;
    float id = floor((p.x + .6) / 1.2);
    q.xz *= ppRot(id * .7 + .3);
    float a = ppSdBox(q - vec3(0, .25, 0), vec3(.25, .25, .25));
    float b = ppSdBox(q - vec3(0, .62, 0), vec3(.12, .12, .3));          // a smaller block on top
    float c = ppSdCylinder(q - vec3(.0, .62, .0), .06, .2);              // a hole through it
    return max(min(a, b), -c);
}
float scene(vec3 p) {
    float back = blocks(p - vec3(0, 0, 1.4));
    float front = blocks(p);
    return min(min(back, front), p.y);
}

vec3 ppScene(vec2 uv) {
    float a = .35 * sin(uTime * .3);
    vec3 ro = vec3(3.2 * sin(a) + .6, 1.5, -3.4 * cos(a));
    vec3 rd = ppCameraRay(ro, vec3(.6, .35, .7), 40., 0., uv);
    float t = .0;
    for (int i = 0; i < 160; i++) { float d = scene(ro + rd * t); if (d < 1e-4 || t > 30.) break; t += d; }
    vec3 bg = mix(vec3(.02), vec3(.06, .065, .07), uv.y * .5 + .5);
    if (t > 30.) return bg;
    vec3 p = ro + rd * t;
    ppDepth = t;
    float r = mix(.002, .02, uParam.x);
    bool front = p.z < .7 && p.y > 1e-3;
    vec3 n = front ? PP_BEVEL_NORMAL(scene, p, r) : PP_SDF_NORMAL(scene, p, 1e-3);
    if (p.y < 1e-3) n = vec3(0, 1, 0);
    float id = floor((p.x + .6) / 1.2);
    PPMaterial m = mod(id, 2.) < 1. ? ppMaterial(vec3(.95, .93, .88), .28, 1.)      // brushed metal
                                     : ppMaterial(vec3(.08, .09, .1), .35, 0.);     // dark plastic
    if (p.y < 1e-3) m = ppMaterial(vec3(.05), .6, 0.);
    m.roughness = ppRoughness(m.roughness, p, .3, .2);
    vec3 key = normalize(vec3(-.6, .8, -.5)), rim = normalize(vec3(.7, .4, .9));
    vec3 col = ppLight(m, n, -rd, key, vec3(4.)) + ppLight(m, n, -rd, rim, vec3(3., 3.3, 3.8));
    col += ppAmbient(m, n, -rd, vec3(.12), vec3(.02), 1.);
    return mix(bg, col, exp(-t * .03));
}
