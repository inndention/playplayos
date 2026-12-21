// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// Example: a film shot. Sunrise in a red-rock valley through a stone arch,
// with a weathered steel marker in the foreground. Lighting is the
// physical sky (pp_sky), distance-field soft shadows and ambient occlusion,
// and exponential height fog; the camera dollies in on an eased curve.
// Render it with --film anim/examples/film_shot.json to add the camera
// and film: depth of field focused on the marker, bloom on the sun, light
// shafts through the arch, motion blur, AgX and a warm grade.
// uParam.x moves the sun (0 = just risen .. 1 = morning).

float groundH(vec2 xz) {
    float h = ppFbm2(xz * .015, 5) * 26. - 10.;
    return h + smoothstep(40., 140., abs(xz.x + 20.)) * 30. * ppFbm2(xz * .02 + 3., 4);   // valley walls
}
float terrain(vec3 p) { return p.y - groundH(p.xz); }
float arch(vec3 p) {
    vec3 q = p - vec3(6., groundH(vec2(6., 60.)) - 2., 60.);
    float ring = length(vec2(length(q.xy - vec2(0, 2.)) - 18., q.z)) - 5.5;          // a torus standing up
    ring += (ppFbm3(p * .15, 4) - .5) * 4.;
    return max(ring, -(p.y + 6.));
}
float marker(vec3 p) {
    vec3 q = p - vec3(-1.2, groundH(vec2(-1.2, 9.)) - .3, 9.);
    q.xz *= ppRot(.5);
    return ppSdRoundBox(q - vec3(0, 1.3, 0), vec3(.35, 1.6, .35), .03);
}
float scene(vec3 p) { return min(min(terrain(p) * .6, arch(p) * .8), marker(p)); }

vec3 ppScene(vec2 uv) {
    float k = ppEaseInOut(uTime / 8.);
    vec3 ro = vec3(-.5 + k * 1.5, 0., -2. + k * 4.5);
    ro.y = groundH(ro.xz) + 1.7 + k * .4;
    vec3 ta = vec3(1.5, groundH(vec2(1.5, 40.)) + 6., 40.);
    float fov = 48.;
    vec3 rd = ppCameraRay(ro, ta, fov, 0., uv);
    float sunAlt = mix(.03, .3, uParam.x);
    vec3 sunDir = normalize(vec3(.42, sunAlt, 1.));
    ppSunUV = ppSunScreen(ro, ta, fov, 0., sunDir, uRes.x / uRes.y);
    vec3 sunCol = ppSunColour(sunDir) * 5.;
    vec3 sky = ppSkyAtmosphere(rd, sunDir, .3) + ppSunDisk(rd, sunDir, .02, ppSunColour(sunDir));
    float t = .1;
    for (int i = 0; i < 220; i++) { float d = scene(ro + rd * t); if (abs(d) < 1e-3 * t || t > 400.) break; t += d; }
    if (t > 400.) return ppHeightFog(sky, ro, rd, 400., .0016, .06, groundH(ro.xz), ppSkyAtmosphere(vec3(0, .05, 1), sunDir, .3) * .8, sunDir, sunCol);
    ppDepth = t;
    vec3 p = ro + rd * t;
    vec3 n = PP_SDF_NORMAL(scene, p, 1e-3 * t);
    PPMaterial m;
    if (marker(p) < .01) {
        n = PP_BEVEL_NORMAL(marker, p, .02);
        float wear = ppWear(PP_CURVATURE(marker, p, .02) * 3., smoothstep(.4, 0., p.y), p, .8);
        m = ppWorn(ppMaterial(vec3(.32, .12, .05), ppRoughness(.7, p, .3, .5), 0.), vec3(.6), wear); // rusted paint over steel
    } else {
        float strata = ppFbm2(vec2(p.y * .8, p.x * .02), 4);
        vec3 rock = mix(vec3(.45, .17, .08), vec3(.7, .38, .2), strata);
        rock = mix(rock, vec3(.55, .45, .32), smoothstep(.6, .9, n.y));                     // sand on flats
        m = ppMaterial(rock, ppRoughness(.85, p, 4., .3), 0.);
    }
    float sh, ao;
    PP_SOFT_SHADOW(scene, p + n * .02, sunDir, .05, 200., 16., sh);
    PP_AO(scene, p, n, ao);
    vec3 skyAmb = ppSkyAtmosphere(vec3(0, 1, 0), sunDir, .3);
    vec3 col = ppLight(m, n, -rd, sunDir, sunCol) * sh;
    col += ppAmbient(m, n, -rd, skyAmb * 1.5, vec3(.25, .12, .06) * sunCol * .05, ao);
    return ppHeightFog(col, ro, rd, t, .0016, .06, groundH(ro.xz), ppSkyAtmosphere(vec3(0, .05, 1), sunDir, .3) * .8, sunDir, sunCol);
}
