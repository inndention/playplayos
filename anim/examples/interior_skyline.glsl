// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Example: fake rooms behind flat windows. Three office towers, each one a
// flat box; every window is interior mapping into a room with its own
// colours, depth, furniture and blinds. Through dusk the lights come on
// window by window. uParam.x sets the night (0 day .. 1 night); with
// uParam.y > .5 the night instead cycles with time.

vec3 skyCol(vec3 rd, float night) {
    vec3 day = mix(vec3(.75, .8, .85), vec3(.3, .48, .78), clamp(rd.y * 2., 0., 1.));
    vec3 dusk = mix(vec3(1., .5, .25), vec3(.12, .12, .3), clamp(rd.y * 2.5, 0., 1.));
    vec3 nite = mix(vec3(.05, .05, .09), vec3(.005, .008, .02), clamp(rd.y * 2., 0., 1.));
    return night < .5 ? mix(day, dusk, night * 2.) : mix(dusk, nite, night * 2. - 1.);
}

// Box tower: centre c (ground), half size hs. Returns t and the face normal.
float tower(vec3 ro, vec3 rd, vec3 c, vec3 hs, out vec3 n) {
    vec3 o = ro - (c + vec3(0, hs.y, 0));
    vec3 m = 1. / rd, k = abs(m) * hs, a = -m * o - k, b = -m * o + k;
    float tn = max(max(a.x, a.y), a.z), tf = min(min(b.x, b.y), b.z);
    if (tn > tf || tf < 0.) return 1e9;
    n = -sign(rd) * step(a.yzx, a.xyz) * step(a.zxy, a.xyz);
    return tn;
}

vec3 facade(vec3 p, vec3 n, vec3 rd, vec3 c, float id, float night) {
    // Facade coordinates: across (u) and up (v), in metres.
    vec3 t = normalize(cross(vec3(0, 1, 0), n));
    vec2 f = vec2(dot(p - c, t), p.y);
    vec2 cell = vec2(3.2, 3.6);                   // one window per 3.2 m x 3.6 m bay
    vec2 wid = floor(f / cell) + id * 31.;
    vec2 q = fract(f / cell);
    vec2 win = (q - vec2(.12, .18)) / vec2(.76, .66);   // window opening inside the bay
    vec3 concrete = vec3(.42, .41, .39) * (.85 + .15 * ppHash12(wid));
    vec3 sunDir = normalize(vec3(-.4, mix(.6, -.2, night), .5));
    float sunAmt = clamp(1. - night * 1.4, 0., 1.);
    vec3 amb = skyCol(vec3(0, .3, 0), night) * .6;
    if (any(lessThan(win, vec2(0))) || any(greaterThan(win, vec2(1)))) {
        PPMaterial m = ppMaterial(concrete, .9, 0.);
        vec3 N = ppBevelFace(n, t, vec3(0, 1, 0), (q - .5) * cell, cell * .5, .12);
        return ppLight(m, N, -rd, sunDir, vec3(1., .9, .75) * 3. * sunAmt) + m.albedo * amb;
    }
    vec3 viewTS = vec3(dot(-rd, t), dot(-rd, vec3(0, 1, 0)), dot(-rd, n));
    float lit = ppWindowLit(wid, night, .7);
    float depth = mix(.6, 1.3, ppHash12(wid + 2.));
    vec3 room = ppRoomProcedural(win, viewTS, depth, wid, lit, mix(-.5, .5, ppHash12(wid + 4.)));
    room *= 1. - .85 * ppBlinds(win, wid, night);
    // Glass: Fresnel mix with a reflection of the sky.
    float fr = .04 + .96 * pow(1. - max(dot(-rd, n), 0.), 5.);
    vec3 refl = skyCol(reflect(rd, n), night);
    vec3 glass = mix(room + (1. - lit) * refl * .25, refl, fr);
    // Mullion down the middle.
    if (abs(win.x - .5) < .015) glass = concrete * amb * 1.2;
    return glass;
}

vec3 ppScene(vec2 uv) {
    float night = uParam.y > .5 ? .5 + .5 * sin(uTime * .25) : uParam.x;
    float a = uTime * .05;
    vec3 ro = vec3(34. * sin(a) - 6., 14. + 3. * sin(uTime * .1), -38. * cos(a) - 12.);
    vec3 rd = ppCameraRay(ro, vec3(-2, 24, 8), 62., 0., uv);
    vec3 col = skyCol(rd, night);
    float best = 1e9; vec3 bn = vec3(0); int bi = -1;
    vec3 cs[3] = vec3[3](vec3(0, 0, 0), vec3(-30, 0, 22), vec3(26, 0, 30));
    vec3 hs[3] = vec3[3](vec3(9.6, 32.4, 9.6), vec3(8., 21.6, 12.8), vec3(11.2, 46.8, 8.));
    for (int i = 0; i < 3; i++) {
        vec3 n; float t = tower(ro, rd, cs[i], hs[i], n);
        if (t < best) { best = t; bn = n; bi = i; }
    }
    float tg = rd.y < 0. ? -ro.y / rd.y : 1e9;
    if (tg < best) {
        vec3 p = ro + rd * tg;
        ppDepth = tg;
        vec3 g = vec3(.12) * (.8 + .2 * ppNoise2(p.xz * .3));
        col = g * (skyCol(vec3(0, 1, 0), night) * .5 + vec3(1., .85, .6) * clamp(1. - night * 1.4, 0., 1.));
        col = ppAerial(col, skyCol(rd, night), tg, .0022);
    } else if (bi >= 0) {
        vec3 p = ro + rd * best;
        ppDepth = best;
        if (bn.y > .5) col = vec3(.2, .2, .21) * skyCol(vec3(0, 1, 0), night);   // roof
        else col = facade(p, bn, rd, cs[bi], float(bi), night);
        col = ppAerial(col, skyCol(rd, night), best, .0022);
    }
    return col;
}
