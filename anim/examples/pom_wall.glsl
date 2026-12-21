// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Example: parallax occlusion mapping. A brick wall and a cobbled street
// are two flat planes; every brick, mortar joint and cobble is the POM
// march, with a soft self-shadow from a low sun that sweeps across.
// uParam.x: 0 = steep parallax look (fewer steps), 1 = full POM.

PP_DECLARE_POM(pomBricks, ppHeightBricks)
PP_DECLARE_POM_SHADOW(pomBricksShadow, ppHeightBricks)
PP_DECLARE_POM(pomCobbles, ppHeightCobbles)
PP_DECLARE_POM_SHADOW(pomCobblesShadow, ppHeightCobbles)

vec3 sky(vec3 rd) { return mix(vec3(.55, .62, .7), vec3(.18, .3, .55), clamp(rd.y * 1.5, 0., 1.)); }

vec3 shadePlane(vec3 p, vec3 rd, vec3 n, vec3 t, float tile, bool wall, vec3 sunDir, vec3 sunCol) {
    vec3 b = cross(n, t);
    vec2 uv = vec2(dot(p, t), dot(p, b)) / tile;
    vec3 v = ppToTangent(-rd, n, t), l = ppToTangent(sunDir, n, t);
    int steps = uParam.x > .5 ? 48 : 12;
    float depth = wall ? .07 : .05;
    vec3 hit = wall ? pomBricks(uv, v, depth, steps) : pomCobbles(uv, v, depth, steps);
    vec3 nt = wall ? PP_HEIGHT_NORMAL(ppHeightBricks, hit.xy, depth, .004) : PP_HEIGHT_NORMAL(ppHeightCobbles, hit.xy, depth, .004);
    vec3 N = normalize(t * nt.x + b * nt.y + n * nt.z);
    float sh = wall ? pomBricksShadow(hit.xy, hit.z, l, depth, 16) : pomCobblesShadow(hit.xy, hit.z, l, depth, 16);
    PPMaterial m;
    if (wall) {
        vec2 bb = hit.xy * vec2(1., 2.); bb.x += step(1., mod(bb.y, 2.)) * .5;
        vec2 id = floor(bb);
        float mortar = 1. - smoothstep(.6, .9, hit.z);
        vec3 brick = mix(vec3(.42, .16, .09), vec3(.55, .28, .16), ppHash12(id)) * (.8 + .3 * ppNoise2(hit.xy * 30.));
        m = ppMaterial(mix(brick, vec3(.5, .48, .44), mortar), ppRoughness(.85, p, .5, .3), 0.);
    } else {
        vec3 stone = mix(vec3(.2, .19, .18), vec3(.3, .28, .26), ppHash12(floor(hit.xy)));
        m = ppMaterial(mix(stone, vec3(.12, .11, .1), 1. - smoothstep(.2, .5, hit.z)), ppRoughness(.6, p, .4, .5), 0.);
    }
    float ao = mix(.35, 1., hit.z);
    vec3 col = ppLight(m, N, -rd, sunDir, sunCol) * sh;
    col += ppAmbient(m, N, -rd, vec3(.35, .42, .55), vec3(.12, .1, .08), ao);
    return col;
}

vec3 ppScene(vec2 uv) {
    float t = uTime;
    vec3 ro = vec3(2.6, 1.5 + .2 * sin(t * .3), -t * .6);
    vec3 ta = vec3(0., 1.1, ro.z - 3.);
    vec3 rd = ppCameraRay(ro, ta, 55., 0., uv);
    float az = .9 + .6 * sin(t * .25);
    vec3 sunDir = normalize(vec3(cos(az), .35, sin(az) * .6));
    vec3 sunCol = vec3(1., .85, .65) * 2.6;
    float tw = rd.x < 0. ? -ro.x / rd.x : 1e9;        // wall: plane x = 0
    float tf = rd.y < 0. ? -ro.y / rd.y : 1e9;        // street: plane y = 0
    if (min(tw, tf) > 200.) return sky(rd);
    ppDepth = min(tw, tf);
    vec3 col;
    if (tw < tf) col = shadePlane(ro + rd * tw, rd, vec3(1, 0, 0), vec3(0, 0, -1), .45, true, sunDir, sunCol);
    else         col = shadePlane(ro + rd * tf, rd, vec3(0, 1, 0), vec3(1, 0, 0), .5, false, sunDir, sunCol);
    return ppAerial(col, sky(rd), min(tw, tf), .02);
}
