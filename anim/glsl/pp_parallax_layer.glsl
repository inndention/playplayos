// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_parallax_layer: one cut-out layer of a layered parallax shot (the
// multiplane camera). The layer is a flat card `uDist` metres from where
// the camera starts, sized so it just covers the frame (plus overscan) at
// the start; the camera then moves in x, y and forward (z) and each layer
// shifts and grows by its own distance. Drawn far to near with
// premultiplied blending; .a of the second output is coverage-weighted
// depth for pp_film. Needs pp_core.

uniform sampler2D uLayer;
uniform vec2  uRes;
uniform vec2  uImgSize;
uniform vec3  uCam;           // metres: x right, y up, z forward
uniform float uRoll;
uniform float uTanHalf;       // tan of half the vertical field of view
uniform float uDist;          // layer distance from the starting camera, metres
uniform vec2  uOffset;        // layer position, metres (x, y)
uniform float uScale;         // extra size on top of "just fills the frame"
uniform float uOverscan;      // 0.1 = 10% bigger than the frame
uniform int   uSprite;        // 1 = a cut-out (character, prop): keep its size, don't stretch to the frame width
layout(location = 0) out vec4 ppOut;
layout(location = 1) out vec4 ppOutDepth;

void main() {
    vec2 q = gl_FragCoord.xy / uRes * 2. - 1.;
    q.x *= uRes.x / uRes.y;
    q = ppRot(uRoll) * q;
    float z = uDist - uCam.z;
    if (z <= .05) discard;                         // the camera has passed it
    vec2 world = uCam.xy + q * uTanHalf * z;
    float halfH = uDist * uTanHalf * (1. + uOverscan) * uScale;
    vec2 half_ = vec2(halfH * uImgSize.x / uImgSize.y, halfH);
    if (uSprite == 0 && uImgSize.x / uImgSize.y < uRes.x / uRes.y) half_ *= (uRes.x / uRes.y) / (uImgSize.x / uImgSize.y);
    vec2 uv = (world - uOffset) / (2. * half_) + .5;
    if (any(lessThan(uv, vec2(0))) || any(greaterThan(uv, vec2(1)))) discard;
    vec4 c = texture(uLayer, uv);
    vec3 lin = ppSrgbToLinear(c.rgb) * c.a;        // premultiplied
    ppOut = vec4(lin, c.a);
    ppOutDepth = vec4(z * c.a, 0., 0., c.a);
}
