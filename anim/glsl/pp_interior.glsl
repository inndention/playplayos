// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_interior: fake rooms behind flat windows (interior mapping).
// One flat window quad shows a furnished room with real parallax: the view
// ray is intersected with an imaginary box behind the glass and the wall,
// floor or ceiling it hits is shaded. A whole skyline of lit offices costs
// one quad per window (or one quad per facade) and no interior geometry.
// The catch: there's nothing really inside, so the camera must not go in,
// and every room has the same box shape (vary its depth, colours and
// furniture per window so the repetition doesn't show).
//
// Window space: x right and y up across the glass, 0..1; z out of the wall
// toward the viewer. The room fills x, y 0..1 and z from 0 to -depth.
// viewTS points from the glass toward the eye (z > 0).
// Needs pp_core.

#ifndef PP_INTERIOR
#define PP_INTERIOR

struct PPRoomHit {
    vec3  p;      // hit point in room space
    int   face;   // 0 back wall, 1 left, 2 right, 3 floor, 4 ceiling
    vec2  uv;     // 0..1 on that face
    float dist;   // ray length from the glass (for fog/dimming)
};

PPRoomHit ppRoomRay(vec2 uv, vec3 viewTS, float depth) {
    vec3 d = -viewTS;                         // into the room
    vec3 o = vec3(uv, 0.);
    vec3 lo = vec3(0., 0., -depth), hi = vec3(1., 1., 0.);
    vec3 far = mix(lo, hi, step(0., d));      // the planes the ray is heading for
    vec3 t = (far - o) / (d + vec3(1e-6) * sign(d + 1e-12));
    PPRoomHit h;
    float tm = min(t.x, min(t.y, t.z));
    h.p = o + d * tm; h.dist = tm;
    if (tm == t.z)      { h.face = 0; h.uv = h.p.xy; }
    else if (tm == t.x) { h.face = d.x < 0. ? 1 : 2; h.uv = vec2(-h.p.z / depth, h.p.y); }
    else                { h.face = d.y < 0. ? 3 : 4; h.uv = vec2(h.p.x, -h.p.z / depth); }
    return h;
}

// Should window `id` be lit? night 0 (day) .. 1 (deep night). Each window
// has its own time its light comes on, and some rooms stay dark, so a
// facade lights up gradually through dusk.
float ppWindowLit(vec2 id, float night, float occupancy) {
    float onAt = mix(.15, .8, ppHash12(id * 1.7 + 3.1));
    float occupied = step(ppHash12(id * 2.3 + 9.4), occupancy);
    float offLate = step(.92, ppHash12(id + 41.)) * step(.95, night);   // a few go dark late
    return occupied * step(onAt, night) * (1. - offLate);
}

// A procedural room, for when there's no baked art: painted walls, floor,
// ceiling lamp, and up to two furniture cards (a desk or sofa near the back,
// a plant or chair nearer the glass). id picks the variant, lit is 0..1.
// Returns linear radiance seen through the window.
vec3 ppRoomProcedural(vec2 uv, vec3 viewTS, float depth, vec2 id, float lit, float exposure) {
    PPRoomHit h = ppRoomRay(uv, viewTS, depth);
    vec3 rnd = ppHash33(vec3(id, 7.3));
    vec3 wall = mix(vec3(.55, .5, .42), vec3(.35, .42, .5), rnd.x) * (.6 + .5 * rnd.y);
    vec3 floorC = mix(vec3(.25, .17, .1), vec3(.32, .3, .3), rnd.z);
    vec3 lampC = mix(vec3(1., .72, .42), vec3(.85, .92, 1.), step(.6, rnd.y));   // warm or cool light
    vec3 albedo = h.face == 3 ? floorC : (h.face == 4 ? vec3(.8) : wall);
    if (h.face == 0) albedo *= .9 + .1 * step(.5, fract(h.uv.x * 6.)) * step(.7, rnd.z); // wallpaper stripe
    // Light: a ceiling lamp in the middle of the room, falling off to the back.
    vec3 lampPos = vec3(.5, .97, -depth * .5);
    float fall = 1. / (1. + 6. * dot(h.p - lampPos, h.p - lampPos));
    vec3 col = albedo * lampC * fall * 2.2 * lit;
    if (h.face == 4) col += lampC * smoothstep(.12, .05, length(h.p.xz - lampPos.xz)) * 6. * lit;
    // Furniture cards: flat silhouettes at set depths, drawn if in front.
    for (int k = 0; k < 2; k++) {
        float z = -depth * (k == 0 ? .7 : .3);
        float t = z / -viewTS.z;                         // ray reaches this depth
        if (t <= 0. || t >= h.dist) continue;
        vec2 q = uv - viewTS.xy * t;
        float shape;
        float kind = floor(ppHash12(id + float(k) * 13.1) * 3.);
        if (kind < 1.)      shape = step(abs(q.x - .5), .3) * step(q.y, .34) * step(.3, q.y)                  // desk top
                                  + step(abs(abs(q.x - .5) - .26), .02) * step(q.y, .3)                      // desk legs
                                  + step(abs(q.x - .62), .09) * step(abs(q.y - .45), .09);                   // monitor
        else if (kind < 2.) shape = step(ppSdBox2(q - vec2(.45, .2), vec2(.3, .12)), .02);                   // sofa
        else                shape = step(length((q - vec2(.25, .42)) * vec2(1., .8)), .14) + step(abs(q.x - .25), .03) * step(q.y, .3); // plant
        if (shape > .5) {
            float glow = kind < 1. ? step(abs(q.x - .62), .08) * step(abs(q.y - .45), .07) : 0.; // monitor screen
            col = mix(vec3(.02), lampC * .08 * lit, .5) + vec3(.4, .6, 1.) * glow * 1.5 * lit;
            break;
        }
    }
    // Dark rooms still show a little sky bounce, and depth dims everything.
    col += albedo * .015;
    col *= exp(-h.dist * .35) * exp2(exposure);
    return col;
}

// Atlas version: each layer of `rooms` is one baked room image taken
// straight through a window (a one-point perspective photo or render whose
// back wall fills the middle `backScale` of the frame, usually 0.5).
// layer picks the room, tint and exposure vary it per window.
vec2 ppRoomAtlasUV(PPRoomHit h, float depth, float backScale) {
    float f = backScale * depth / (1. - backScale);   // virtual camera distance
    return .5 + (h.p.xy - .5) * f / (f - h.p.z);
}
vec3 ppRoomAtlas(sampler2DArray rooms, vec2 uv, vec3 viewTS, float depth, float layer, vec3 tint, float exposure, float backScale) {
    PPRoomHit h = ppRoomRay(uv, viewTS, depth);
    vec3 c = texture(rooms, vec3(ppRoomAtlasUV(h, depth, backScale), layer)).rgb;
    return ppSrgbToLinear(c) * tint * exp2(exposure);
}

// Blinds or curtains in front of the room: returns coverage 0..1.
float ppBlinds(vec2 uv, vec2 id, float night) {
    float r = ppHash12(id + 5.5);
    float drawn = mix(.0, .85, r * r) * (.6 + .4 * night);
    float slats = .5 + .5 * step(.5, fract(uv.y * 24.));
    return step(1. - drawn, uv.y) * slats;
}

#endif
