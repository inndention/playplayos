// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Example: 2.5D multi-plane parallax. A valley at dusk built from ten flat
// cards: stars and nebula wisps far away, three ridge lines, a cloud bank,
// a distant city, haze and dust sheets, and light shafts. The camera
// trucks sideways and forward; each card drifts at its own speed, and the
// differences read as depth. uParam.x is the night (0 day .. 1 night).

vec3 ppScene(vec2 uv) {
    float night = uParam.x;
    float t = uTime;
    vec3 ro = vec3(t * 3., 6. + sin(t * .2) * .8, t * .4);   // cards stay put; only the camera moves
    vec3 rd = ppCameraRay(ro, ro + vec3(.15, -.02, 1.), 50., 0., uv);
    vec3 axis = vec3(0, 0, 1), up = vec3(0, 1, 0);
    vec3 top = mix(vec3(.25, .45, .8), vec3(.01, .015, .04), night);
    vec3 hor = mix(vec3(.85, .75, .6), vec3(.25, .12, .15), night);
    vec3 col = mix(hor, top, smoothstep(-.05, .45, rd.y));
    vec3 fog = hor * .9;
    PPCard cards[10] = PPCard[10](
        ppCard(PP_CARD_STARS,  5000., 400., 0., vec2(0), vec3(1.), night, 1.),
        ppCard(PP_CARD_WISPS,  4000., 1600., 0., vec2(10, 0), vec3(.5, .2, .8) * .6, night * .8, 2.),
        ppCard(PP_CARD_CLOUDS, 2500., 260., 260., vec2(6, 0), mix(vec3(1., .85, .75), vec3(.3, .2, .3), night), .9, 3.),
        ppCard(PP_CARD_RIDGE,  1500., 500., 120., vec2(0), mix(vec3(.45, .5, .6), vec3(.06, .06, .1), night), 1., 4.),
        ppCard(PP_CARD_CITY,   900., 60., -10., vec2(0), mix(vec3(.3, .32, .38), vec3(.03), night), 1., 5.),
        ppCard(PP_CARD_DUST,   700., 120., 0., vec2(4, 0), hor, .5, 6.),
        ppCard(PP_CARD_RIDGE,  500., 220., 20., vec2(0), mix(vec3(.25, .3, .32), vec3(.03, .03, .05), night), 1., 7.),
        ppCard(PP_CARD_SHAFTS, 300., 40., 0., vec2(1, 0), vec3(1., .9, .7) * (1. - night), .6, 8.),
        ppCard(PP_CARD_RIDGE,  140., 70., -2., vec2(0), mix(vec3(.12, .16, .12), vec3(.01), night), 1., 9.),
        ppCard(PP_CARD_DUST,   60., 20., 0., vec2(2, .3), hor * .8, .35, 10.));
    for (int i = 0; i < 10; i++) {
        PPCard c = cards[i];
        // Cards live in world space at fixed depths; only the camera moves.
        c.dist = c.dist - floor(ro.z / 1e5) * 1e5;
        float hitT;
        vec4 s = ppCardTrace(c, ro, rd, axis, up, t, night, hitT);
        col = ppCardOver(col, s, hitT, fog, .00022);
    }
    return col;
}
