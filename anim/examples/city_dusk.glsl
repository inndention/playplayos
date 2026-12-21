// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Example: every trick in one shot. A street at dusk, all of it flat planes
// and cards: the near facade's rooms are interior mapping, its concrete bays
// have rounded edges, the pavement is POM with self-shadow, the paint and
// concrete use layered roughness and wear, and the valley, clouds, far city
// and haze behind are parallax cards. uParam.x sets the night.

PP_DECLARE_POM(pomPave, ppHeightPanels)
PP_DECLARE_POM_SHADOW(pomPaveShadow, ppHeightPanels)

vec3 skyAt(vec3 rd, float night) {
    vec3 dusk = mix(vec3(1., .55, .3), vec3(.16, .16, .36), clamp(rd.y * 2.5, 0., 1.));
    vec3 nite = mix(vec3(.08, .06, .1), vec3(.01, .012, .03), clamp(rd.y * 2., 0., 1.));
    return mix(dusk, nite, night);
}

vec3 facade(vec3 p, vec3 rd, float night) {
    vec3 n = vec3(1, 0, 0), t = vec3(0, 0, -1), b = vec3(0, 1, 0);
    vec2 f = vec2(dot(p, t), p.y - .6);
    vec2 cell = vec2(3., 3.4);
    vec2 wid = floor(f / cell), q = fract(f / cell);
    vec2 win = (q - vec2(.14, .22)) / vec2(.72, .62);
    vec3 amb = skyAt(vec3(0, .4, 0), night) * .5;
    if (f.y < 0. || any(lessThan(win, vec2(0))) || any(greaterThan(win, vec2(1)))) {
        float wear = ppWear(ppEdgeMask(vec3((q - .5) * cell, 0.), vec3(cell * .5, 1.), .1), 0., p, .8);
        PPMaterial m = ppWorn(ppMaterial(vec3(.5, .47, .42), ppRoughness(.85, p, .6, .4), 0.), vec3(.3), wear * .3);
        m.albedo *= 1. - .35 * ppStreaks(p, 1. - fract(f.y / cell.y), .9);
        vec3 N = ppBevelFace(n, t, b, (q - .5) * cell, cell * .5, .06);
        vec3 lamp = vec3(1., .7, .4) * 1.2 * night;           // street lamp wash from below
        return ppLight(m, N, -rd, normalize(vec3(.6, -.4, 0.)), lamp * 1.2) + m.albedo * amb;
    }
    vec3 viewTS = ppToTangent(-rd, n, t);
    float lit = ppWindowLit(wid, night, .75);
    vec3 room = ppRoomProcedural(win, viewTS, mix(.7, 1.4, ppHash12(wid + 2.)), wid, lit, mix(-.5, .4, ppHash12(wid + 4.)));
    room *= 1. - .85 * ppBlinds(win, wid, night);
    float fr = .04 + .96 * pow(1. - max(dot(-rd, n), 0.), 5.);
    return mix(room, skyAt(reflect(rd, n), night), fr);
}

vec3 pavement(vec3 p, vec3 rd, float night) {
    vec3 n = vec3(0, 1, 0), t = vec3(1, 0, 0), b = cross(n, t);
    vec2 uv = vec2(dot(p, t), dot(p, b)) / .9;
    vec3 v = ppToTangent(-rd, n, t);
    vec3 hit = pomPave(uv, v, .03, 32);
    vec3 nt = PP_HEIGHT_NORMAL(ppHeightPanels, hit.xy, .03, .003);
    vec3 N = normalize(t * nt.x + b * nt.y + n * nt.z);
    vec3 lampPos = vec3(2.5, 4., floor(p.z / 12.) * 12. + 6.);
    vec3 L = lampPos - p; float dist = length(L); L /= dist;
    float sh = pomPaveShadow(hit.xy, hit.z, ppToTangent(L, n, t), .03, 12);
    PPMaterial m = ppMaterial(vec3(.3, .29, .28) * (.85 + .3 * ppHash12(floor(hit.xy))), ppRoughness(.7, p, .5, .6), 0.);
    m.roughness *= mix(1., .4, smoothstep(.5, .8, ppFbm2(p.xz * .4, 4)) * night);   // damp patches shine at night
    vec3 col = ppLight(m, N, -rd, L, vec3(1., .72, .45) * 30. * night / (dist * dist)) * sh;
    col += ppAmbient(m, N, -rd, skyAt(vec3(0, 1, 0), night), vec3(.03), mix(.4, 1., hit.z));
    return col;
}

vec3 ppScene(vec2 uv) {
    float night = uParam.x;
    float tm = uTime;
    vec3 ro = vec3(3.6, 1.7, -tm * .8);
    vec3 rd = ppCameraRay(ro, vec3(.4, 3.5, ro.z - 8.), 60., -.02, uv);
    // Background: cards far behind the street, looking down -z.
    vec3 col = skyAt(rd, night);
    vec3 axis = vec3(0, 0, -1), up = vec3(0, 1, 0);
    PPCard cards[5] = PPCard[5](
        ppCard(PP_CARD_STARS, 4000., 300., 0., vec2(0), vec3(1.), night, 11.),
        ppCard(PP_CARD_CLOUDS, 1800., 200., 240., vec2(5, 0), mix(vec3(1., .6, .45), vec3(.15, .1, .15), night), .8, 12.),
        ppCard(PP_CARD_RIDGE, 1200., 400., 60., vec2(0), mix(vec3(.4, .3, .4), vec3(.04, .03, .06), night), 1., 13.),
        ppCard(PP_CARD_CITY, 600., 50., -4., vec2(0), mix(vec3(.25, .2, .25), vec3(.02), night), 1., 14.),
        ppCard(PP_CARD_DUST, 200., 40., 0., vec2(2, 0), skyAt(vec3(0, .05, 0), night), .4, 15.));
    for (int i = 0; i < 5; i++) {
        float h; vec4 s = ppCardTrace(cards[i], ro, rd, axis, up, tm, night, h);
        col = ppCardOver(col, s, h, skyAt(vec3(0, .05, 0), night), .0003);
    }
    float tw = rd.x < 0. ? -ro.x / rd.x : 1e9;
    float tg = rd.y < 0. ? -ro.y / rd.y : 1e9;
    float tt = min(tw, tg);
    if (tt < 150.) {
        vec3 p = ro + rd * tt;
        ppDepth = tt;
        vec3 c = tw < tg ? facade(p, rd, night) : pavement(p, rd, night);
        col = ppAerial(c, skyAt(vec3(0, .05, 0), night), tt, .012);
    }
    return col;
}
