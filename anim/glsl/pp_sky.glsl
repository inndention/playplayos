// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_sky: a physically based sky and fog, in the spirit of Unreal Engine's
// Sky Atmosphere and Exponential Height Fog.
// - ppSkyAtmosphere(): single scattering through Rayleigh (blue sky, red
//   sunsets) and Mie (the bright haze round the sun) layers. Move the sun
//   and the whole day, from noon to deep dusk, comes out right with no
//   hand-picked colours.
// - ppSunDisk(): the sun itself, limb-darkened, very bright (it should
//   bloom).
// - ppHeightFog(): fog that is thick in valleys and thin up high, with the
//   sun lighting it from behind (directional in-scattering).
// The catch: single scattering only, so deep twilight is a little dark and
// clouds are not included (use pp_cards CLOUDS over it).
// Needs pp_core.

#ifndef PP_SKY
#define PP_SKY

// Ray-sphere: distances to the near and far hits (far < 0 if none).
vec2 ppRaySphere(vec3 ro, vec3 rd, float r) {
    float b = dot(ro, rd), c = dot(ro, ro) - r * r, h = b * b - c;
    if (h < 0.) return vec2(-1.);
    h = sqrt(h); return vec2(-b - h, -b + h);
}

// Sky radiance for a view ray. viewHeightKm is the eye's height above sea
// level in km (0.001 = 1 m). sunDir points to the sun. Returns linear light,
// scaled so that the sky at noon sits around 1 to 2.
vec3 ppSkyAtmosphere(vec3 rd, vec3 sunDir, float viewHeightKm) {
    const float Re = 6360., Ra = 6460.;                         // ground and top of atmosphere, km
    const vec3 betaR = vec3(5.8e-3, 13.5e-3, 33.1e-3);          // Rayleigh scattering per km
    const float betaM = 21e-3, Hr = 8., Hm = 1.2, g = .76;
    vec3 ro = vec3(0., Re + max(viewHeightKm, .001), 0.);
    vec2 ta = ppRaySphere(ro, rd, Ra);
    if (ta.y < 0.) return vec3(0);
    vec2 tg = ppRaySphere(ro, rd, Re);
    float tEnd = tg.x > 0. ? tg.x : ta.y;
    const int N = 24, NL = 6;
    float seg = tEnd / float(N);
    float mu = dot(rd, sunDir);
    float phR = 3. / (16. * PP_PI) * (1. + mu * mu);
    float phM = 3. / (8. * PP_PI) * ((1. - g * g) * (1. + mu * mu)) / ((2. + g * g) * pow(1. + g * g - 2. * g * mu, 1.5));
    vec3 sumR = vec3(0), sumM = vec3(0);
    float odR = 0., odM = 0.;
    for (int i = 0; i < N; i++) {
        vec3 p = ro + rd * (seg * (float(i) + .5));
        float h = length(p) - Re;
        float hr = exp(-h / Hr) * seg, hm = exp(-h / Hm) * seg;
        odR += hr; odM += hm;
        // Light reaching this point from the sun.
        vec2 tl = ppRaySphere(p, sunDir, Ra);
        float segL = tl.y / float(NL), odLR = 0., odLM = 0.;
        bool blocked = false;
        for (int j = 0; j < NL; j++) {
            vec3 q = p + sunDir * (segL * (float(j) + .5));
            float hl = length(q) - Re;
            if (hl < 0.) { blocked = true; break; }
            odLR += exp(-hl / Hr) * segL; odLM += exp(-hl / Hm) * segL;
        }
        if (blocked) continue;
        vec3 tau = betaR * (odR + odLR) + betaM * 1.1 * (odM + odLM);
        vec3 att = exp(-tau);
        sumR += att * hr; sumM += att * hm;
    }
    return 20. * (sumR * betaR * phR + sumM * betaM * phM) * .1;
}

// The sun's disc: radius in radians (0.0047 is the real sun; bigger looks
// cinematic). Limb-darkened, intensity way above 1 so it blooms.
vec3 ppSunDisk(vec3 rd, vec3 sunDir, float radius, vec3 colour) {
    float c = dot(rd, sunDir), cr = cos(radius);
    if (c < cr) return vec3(0);
    float r = sqrt(max(1. - c * c, 0.)) / sin(radius);
    float limb = pow(max(1. - r * r, 0.), .25);
    return colour * 60. * limb;
}

// Transmittance of the atmosphere toward the sun from the ground: the
// colour sunlight has when it arrives (white at noon, orange at sunset).
vec3 ppSunColour(vec3 sunDir) {
    float m = 1. / max(sunDir.y + .02, .02);                       // relative air mass
    return exp(-vec3(5.8e-3, 13.5e-3, 33.1e-3) * 8. * min(m, 40.) - 21e-3 * 1.2 * min(m, 40.) * .8);
}

// Exponential height fog, integrated analytically along the ray (as in
// UE's Exponential Height Fog). density at height fogHeight, falling off
// by `falloff` per metre above it. The sun lights the fog from behind
// with a forward-scattering lobe. Returns the fogged colour.
vec3 ppHeightFog(vec3 col, vec3 ro, vec3 rd, float dist, float density, float falloff, float fogHeight,
                 vec3 fogCol, vec3 sunDir, vec3 sunCol) {
    float dy = rd.y * dist;
    float base = density * exp(-falloff * (ro.y - fogHeight));
    float k = abs(dy * falloff) > 1e-4 ? (1. - exp(-falloff * dy)) / (falloff * dy) : 1.;
    float amount = 1. - exp(-base * k * dist);
    float sunLobe = pow(max(dot(rd, sunDir), 0.), 8.);
    return mix(col, fogCol + sunCol * sunLobe * .6, clamp(amount, 0., 1.));
}

#endif
