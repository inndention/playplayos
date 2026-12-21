// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_comic: comic-book pages that move. A page is paper with up to eight
// panels; each panel's picture comes from a texture the renderer fills
// every frame (an animated scene, a parallax shot, a still, or a still with
// one living element). The camera glides from panel to panel (guided view)
// and pulls back to the page, and pages change with a page turn.
//
// Page space: x from 0 to the page aspect (width / height), y from 0 at
// the top to 1 at the bottom. The camera is a centre in page space and
// the height of page it shows.
//
// PP_COMIC_PAGE draws a page through the camera; PP_COMIC_TURN curls page
// A away over a cylinder to reveal page B. Needs pp_core.

uniform vec2  uRes;
uniform float uTime;
out vec4 ppOut;

#ifdef PP_COMIC_PAGE
uniform sampler2D uP0, uP1, uP2, uP3, uP4, uP5, uP6, uP7;
uniform vec4  uRect[8];       // panel rects in page space: x, y (top-left), w, h
uniform int   uCount;
uniform float uAspect;        // page width / height
uniform vec3  uCam;           // centre x, y in page space; z = page height shown
uniform vec3  uPaper;         // paper colour (sRGB)
uniform vec3  uDesk;          // what's behind the page (sRGB)
uniform float uBorder;        // panel border width, page units
uniform float uHalftone;      // 0..1 dot shading strength
uniform float uDotPitch;      // dot spacing, page units
uniform float uInk;           // 0..1 ink lines from the picture's edges
uniform float uGrain;         // paper grain

vec3 panelTex(int i, vec2 uv) {
    if (i == 0) return texture(uP0, uv).rgb; if (i == 1) return texture(uP1, uv).rgb;
    if (i == 2) return texture(uP2, uv).rgb; if (i == 3) return texture(uP3, uv).rgb;
    if (i == 4) return texture(uP4, uv).rgb; if (i == 5) return texture(uP5, uv).rgb;
    if (i == 6) return texture(uP6, uv).rgb; return texture(uP7, uv).rgb;
}

void main() {
    vec2 f = gl_FragCoord.xy / uRes - .5;
    vec2 pg = uCam.xy + vec2(f.x * uRes.x / uRes.y, -f.y) * uCam.z;     // page space, y down
    float pxPage = uCam.z / uRes.y;                                     // one screen pixel in page units
    // Off the page: the desk, with the page's soft shadow on it.
    vec2 dd = max(max(-pg, pg - vec2(uAspect, 1.)), 0.);
    if (dd.x > 0. || dd.y > 0.) {
        vec2 so = max(max(-(pg - vec2(.012, .016)), (pg - vec2(.012, .016)) - vec2(uAspect, 1.)), 0.);
        float shadow = exp(-length(so) * 60.) * .55;
        ppOut = vec4(uDesk * (1. - shadow), 1.); return;
    }
    vec3 col = uPaper * (1. - uGrain * .06 * (ppNoise2(pg * 900.) - .5) - uGrain * .04 * ppFbm2(pg * 30., 3));
    for (int i = 0; i < 8; i++) {
        if (i >= uCount) break;
        vec4 r = uRect[i];
        vec2 q = (pg - r.xy) / r.zw;                                     // 0..1 across the panel, y down
        if (any(lessThan(q, vec2(0))) || any(greaterThan(q, vec2(1)))) continue;
        vec2 uv = vec2(q.x, 1. - q.y);
        vec3 c = panelTex(i, uv);
        // Ink: dark lines where the picture changes sharply (Sobel on luma).
        if (uInk > 0.) {
            vec2 e = vec2(1.2 * pxPage) / r.zw;
            float l00 = ppLuma(panelTex(i, uv + vec2(-e.x, e.y))), l10 = ppLuma(panelTex(i, uv + vec2(0, e.y))), l20 = ppLuma(panelTex(i, uv + e));
            float l01 = ppLuma(panelTex(i, uv - vec2(e.x, 0))), l21 = ppLuma(panelTex(i, uv + vec2(e.x, 0)));
            float l02 = ppLuma(panelTex(i, uv - e)), l12 = ppLuma(panelTex(i, uv - vec2(0, e.y))), l22 = ppLuma(panelTex(i, uv + vec2(e.x, -e.y)));
            float gx = (l20 + 2. * l21 + l22) - (l00 + 2. * l01 + l02), gy = (l00 + 2. * l10 + l20) - (l02 + 2. * l12 + l22);
            float edge = smoothstep(.25, .6, length(vec2(gx, gy)));
            c *= 1. - edge * uInk * .85;
        }
        // Halftone: printed dots in the shadows and mid tones, in page space
        // so they grow when the camera moves in, like a real page.
        if (uHalftone > 0.) {
            vec2 g = ppRot(.785) * pg / uDotPitch;
            float d = length(fract(g) - .5);
            float tone = 1. - ppLuma(c);
            float radius = sqrt(tone) * .62;
            float aa = pxPage / uDotPitch * 1.5;
            float dot_ = 1. - smoothstep(radius - aa, radius + aa, d);
            vec3 inked = c * mix(1.12, .55, dot_);
            c = mix(c, inked, uHalftone * smoothstep(.15, .5, tone));
        }
        // The panel's black border, crisp at any zoom.
        float bx = min(min(q.x, 1. - q.x) * r.z, min(q.y, 1. - q.y) * r.w);
        float border = 1. - smoothstep(uBorder - pxPage, uBorder + pxPage, bx);
        col = mix(c, vec3(.03), border);
        break;
    }
    ppOut = vec4(col, 1.);
}
#endif

#ifdef PP_COMIC_TURN
uniform sampler2D uA, uB;     // the two pages, each rendered full screen at the page view
uniform vec4  uPageRect;      // where the page sits on screen: x0, y0, x1, y1 in uv
uniform float uProgress;      // 0 = page A flat .. 1 = page A gone
uniform vec3  uPaper;

// Page curl: page A lifts from its right edge and rolls over a cylinder
// toward the spine on the left, showing its back (plain paper) and page B
// underneath, with a shadow under the curl.
void main() {
    vec2 uv = gl_FragCoord.xy / uRes;
    vec2 dir = normalize(vec2(1., .18));                          // across the page, a little upward
    float R = .06;
    vec2 p = vec2(uv.x * uRes.x / uRes.y, uv.y);                   // square units
    vec2 lo = vec2(uPageRect.x * uRes.x / uRes.y, uPageRect.y), hi = vec2(uPageRect.z * uRes.x / uRes.y, uPageRect.w);
    float span = dot(hi - lo, dir) + 2. * R * PP_PI;
    float fold = dot(hi, dir) - ppEaseInOut(uProgress) * span;     // fold line position along dir
    float d = dot(p, dir) - fold;
    vec3 B = texture(uB, uv).rgb, A = texture(uA, uv).rgb;
    vec3 col = B;
    float shadow = 0.;
    // Where on page A a point that wrapped `u` past the fold came from.
    #define SRC(u) (p + dir * ((u) - d))
    #define ONPAGE(q) (all(greaterThanEqual(q, lo)) && all(lessThanEqual(q, hi)))
    if (d > R) {
        shadow = exp(-(d - R) * 25.) * .45;                        // shadow of the curl on page B
        col = B * (1. - shadow);
    } else if (d >= 0.) {
        float a = asin(clamp(d / R, -1., 1.));
        vec2 top = SRC(PP_PI * R - R * a), under = SRC(R * a);
        if (ONPAGE(top)) {                                         // the back of the page, rolling over
            float lit = .75 + .25 * cos(a);
            col = uPaper * lit;
        } else if (ONPAGE(under)) {                                // the front, bending away
            vec2 s = under; s.x *= uRes.y / uRes.x;
            col = texture(uA, s).rgb * (.6 + .4 * cos(a));
        } else col = B * (1. - .45);                                // right under the roll
    } else {
        vec2 flipped = SRC(PP_PI * R - d);
        if (ONPAGE(flipped)) col = uPaper * .95 * (.92 + .08 * smoothstep(-.3, 0., d));   // back of the turned part
        else col = A;
    }
    ppOut = vec4(col, 1.);
}
#endif
