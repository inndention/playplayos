// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_parallax: bring a still image to life with a moving camera.
// Two ways in:
// - Depth mode: one picture and a depth map (white near, black far). Each
//   output pixel marches through depth levels from near to far, like
//   parallax occlusion mapping in screen space, so near things slide over
//   far ones and hide them correctly. With no depth map, a rough one is
//   made from height in the frame (ground near, sky far).
// - Layers mode: cut-out layers with alpha at set distances, each drawn by
//   pp_parallax_layer (the renderer stacks them far to near).
// Both write linear colour in .rgb and a depth in metres in .a so pp_film
// can add depth of field, bloom and the rest. Needs pp_core.
// The catch: what was hidden behind a near object was never in the
// picture. Small moves only stretch the background into the gap; big moves
// show it. Keep the camera's sideways travel to a few percent of the frame,
// or use layers whose back plates are painted all the way across.

uniform sampler2D uImage;
uniform sampler2D uDepthMap;
uniform int   uHasDepth;      // 0 = make a rough depth from the frame
uniform vec2  uRes;
uniform vec2  uImgSize;
uniform float uTime;
uniform vec2  uShift;         // camera travel, fraction of the frame (x right, y up)
uniform float uDolly;         // push in (+) or pull out (-), 0.1 is a strong move
uniform float uZoom;          // lens zoom on top (1 = fit)
uniform float uRoll;          // radians
uniform float uFocus;         // depth (0 far .. 1 near) that stays put
uniform float uStrength;      // how far apart near and far move
uniform float uNearM, uFarM;  // metres for depth 1 and depth 0 (for pp_film)
layout(location = 0) out vec4 ppOut;      // linear colour, alpha 1
layout(location = 1) out vec4 ppOutDepth; // metres in .r

float depthAt(vec2 s) {
    if (uHasDepth == 1) return texture(uDepthMap, s).r;
    // Rough depth: the bottom of the frame is near, the top is far, with
    // a little help from detail (sharp, contrasty things tend to be near).
    float y = 1. - smoothstep(.0, .75, s.y);
    vec3 c = texture(uImage, s).rgb, cb = textureLod(uImage, s, 4.).rgb;
    float detail = clamp(length(c - cb) * 3., 0., 1.);
    return clamp(y * .85 + detail * .15, 0., 1.);
}

// Where the image point at s with depth d lands on screen (in image uv).
vec2 moved(vec2 s, float d) {
    float k = (d - uFocus) * uStrength;
    return s + uShift * k + (s - .5) * uDolly * k * 4.;
}

void main() {
    vec2 frag = gl_FragCoord.xy / uRes;
    // Cover-fit the image to the frame, then zoom and roll about the centre.
    float ia = uImgSize.x / uImgSize.y, fa = uRes.x / uRes.y;
    vec2 p = frag - .5;
    p.x *= fa;
    p = ppRot(uRoll) * p / max(uZoom, .01);
    vec2 b = fa > ia ? vec2(p.x / fa, p.y * ia / fa) : vec2(p.x / ia, p.y);
    b += .5;
    // March depth levels from near to far: the first level whose source
    // pixel is at least that near is what this pixel sees.
    const int N = 40;
    vec2 hit = b; float hitD = 0.;
    float prevGap = -1.; vec2 prevS = b; float prevL = 1.;
    for (int i = 0; i <= N; i++) {
        float L = 1. - float(i) / float(N);
        vec2 s = b - (moved(b, L) - b);          // invert the shift for this level
        float d = depthAt(s);
        float gap = d - L;
        if (gap >= 0.) {
            // Between the last level that missed and this one that hit.
            float w = i == 0 ? 1. : clamp(prevGap / (prevGap - gap), 0., 1.);
            hit = mix(prevS, s, w);
            hitD = mix(prevL, L, w);
            break;
        }
        prevGap = gap; prevS = s; prevL = L;
        hit = s; hitD = d;
    }
    vec3 c = ppSrgbToLinear(texture(uImage, clamp(hit, 0., 1.)).rgb);
    float metres = mix(uFarM, uNearM, hitD);
    ppOut = vec4(c, 1.);
    ppOutDepth = vec4(metres, 0., 0., 1.);
}
