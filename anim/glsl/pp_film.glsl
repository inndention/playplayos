// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// pp_film: the camera and the film, as a second pass over the rendered
// frame. These are the tricks Blender's compositor and Unreal Engine 5.5's
// post-process volume use to make a render read as cinema:
//   physical depth of field   (a cine camera's focal length, f-stop and focus
//                              distance give the blur, with round bokeh)
//   bloom and glare streaks   (only light above a threshold glows)
//   light shafts / god rays   (radial blur of bright sky away from the sun)
//   lens distortion and chromatic aberration at the edges
//   auto exposure             (eye adaptation toward middle grey)
//   AgX or ACES tone mapping  (Blender 4's default view and UE's filmic)
//   grading                   (lift, gamma, gain, saturation, contrast)
//   vignette and film grain
// Motion blur is done by the renderer: it averages several sub-frames
// across the shutter (Blender's shutter, 0.5 = a 180-degree shutter).
//
// The scene pass writes linear colour in .rgb and the distance from the
// camera in metres in .a (the scene sets ppDepth). This file is compiled on
// its own, without pp_main or a scene, once per pass.

#ifndef PP_FILM
#define PP_FILM

uniform sampler2D uScene;     // linear HDR, .a = depth (m), mipmapped
uniform sampler2D uBright;    // bright pass, mipmapped (composite only)
uniform vec2  uRes;
uniform float uTime;
uniform float uExposure;      // stops
uniform float uAutoExposure;  // 0 = off .. 1 = full eye adaptation
uniform float uBloom;         // 0..1
uniform float uBloomThreshold;// linear luminance where glow starts (1 to 2)
uniform float uStreaks;       // anamorphic glare streak strength
uniform float uFocalMm;       // lens focal length, mm (35 mm full frame sensor)
uniform float uFStop;         // aperture; 0 = no depth of field
uniform float uFocusM;        // focus distance, metres
uniform vec3  uSun;           // sun in screen uv (.xy) and visibility (.z)
uniform float uGodRays;       // light-shaft strength
uniform float uDistort;       // barrel distortion (0.02 is gentle)
uniform float uCA;            // chromatic aberration at the edges (0.003 is gentle)
uniform float uVignette;
uniform float uGrain;
uniform int   uTonemap;       // 0 = ACES, 1 = AgX, 2 = AgX punchy, 3 = none (images: sRGB with a soft shoulder)
uniform vec3  uLift, uGamma, uGain;
uniform vec3  uCrop;          // 2D camera over the frame: centre (uv) and zoom (1 = whole frame)
uniform float uSaturation, uContrast;
out vec4 ppFilmOut;

float hashF(vec2 p) { vec3 q = fract(vec3(p.xyx) * .1031); q += dot(q, q.yzx + 33.33); return fract((q.x + q.y) * q.z); }
float lumaF(vec3 c) { return dot(c, vec3(.2126, .7152, .0722)); }

#ifdef PP_PASS_BRIGHT
// Bright pass: only what is above the threshold glows (soft knee).
void main() {
    vec3 c = texture(uScene, gl_FragCoord.xy / uRes).rgb;
    float l = lumaF(c), knee = uBloomThreshold * .5;
    float soft = clamp(l - uBloomThreshold + knee, 0., 2. * knee);
    soft = soft * soft / (4. * knee + 1e-4);
    float w = max(soft, l - uBloomThreshold) / max(l, 1e-4);
    ppFilmOut = vec4(c * w, 1.);
}
#endif

#ifdef PP_PASS_COMPOSITE
// Circle of confusion radius in pixels for a point at depth d (thin lens).
float cocPx(float d) {
    if (uFStop <= 0.) return 0.;
    float f = uFocalMm * .001, s = max(uFocusM, f * 1.01);
    float c = abs(f * f / (uFStop * (s - f)) * (1. - s / max(d, 1e-3)));   // metres on the sensor
    return min(c / .036 * uRes.x * .5, 28.);                               // 36 mm sensor width
}

// Depth of field gather on a golden-angle spiral (round bokeh).
vec3 dof(vec2 uv) {
    vec4 c0 = texture(uScene, uv);
    float r0 = cocPx(c0.a);
    if (uFStop <= 0.) return c0.rgb;
    vec3 acc = c0.rgb; float wsum = 1.;
    const int N = 40;
    float maxR = 28.;
    for (int i = 1; i < N; i++) {
        float r = sqrt(float(i) / float(N)) * maxR;
        float a = float(i) * 2.39996323;
        vec2 o = vec2(cos(a), sin(a)) * r;
        vec4 s = texture(uScene, uv + o / uRes);
        float rs = cocPx(s.a);
        // A sample counts if its own blur reaches this pixel; in-focus
        // background can't bleed over a blurred foreground.
        float reach = rs >= r ? 1. : 0.;
        float self = r0 >= r ? 1. : 0.;
        float w = max(reach * (s.a < c0.a + .5 ? 1. : smoothstep(0., 1., rs / maxR)), self);
        w *= 1. + .5 * smoothstep(1.5, 4., lumaF(s.rgb));     // bright points make bokeh discs
        acc += s.rgb * w; wsum += w;
    }
    return acc / wsum;
}

vec3 agxContrast(vec3 x) { vec3 x2 = x * x, x4 = x2 * x2;
    return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + .4298 * x2 + .1191 * x - .00232; }
vec3 agx(vec3 v, float punch) {
    const mat3 inM = mat3(.842479062253094, .0423282422610123, .0423756549057051,
                          .0784335999999992, .878468636469772, .0784336,
                          .0792237451477643, .0791661274605434, .879142973793104);
    const mat3 outM = mat3(1.19687900512017, -.0528968517574562, -.0529716355144438,
                           -.0980208811401368, 1.15190312990417, -.0980434501171241,
                           -.0990297440797205, -.0989611768448433, 1.15107367264116);
    const float lo = -12.47393, hi = 4.026069;
    v = inM * max(v, 1e-10);
    v = (clamp(log2(v), lo, hi) - lo) / (hi - lo);
    v = agxContrast(v);
    if (punch > 0.) { float l = lumaF(v); v = l + (v - l) * (1. + .4 * punch); v = pow(max(v, 0.), vec3(1. + .35 * punch)); }
    return clamp(outM * v, 0., 1.);       // display-referred (sRGB-like) already
}
vec3 acesF(vec3 x) { return clamp((x * (2.51 * x + .03)) / (x * (2.43 * x + .59) + .14), 0., 1.); }
vec3 srgbF(vec3 c) { c = max(c, 0.); return mix(c * 12.92, 1.055 * pow(c, vec3(1. / 2.4)) - .055, step(.0031308, c)); }

void main() {
    vec2 uv0 = gl_FragCoord.xy / uRes;
    // A 2D camera on the finished frame (push in, pan): moves added in the edit.
    float cz = max(uCrop.z, 1e-3);
    uv0 = clamp(uCrop.xy, vec2(.5 / cz), vec2(1. - .5 / cz)) + (uv0 - .5) / cz;
    // Lens distortion (barrel) about the centre.
    vec2 c = uv0 - .5;
    float r2 = dot(c * vec2(uRes.x / uRes.y, 1.), c * vec2(uRes.x / uRes.y, 1.));
    vec2 uv = .5 + c * (1. - uDistort * r2);
    // Chromatic aberration: red and blue sampled slightly in and out.
    vec3 col;
    if (uCA > 0.) {
        vec2 off = (uv - .5) * uCA * 4. * r2;
        col = vec3(dof(uv + off).r, dof(uv).g, dof(uv - off).b);
    } else col = dof(uv);
    // Bloom: the bright pass blurred at several scales (its mip levels).
    if (uBloom > 0.) {
        vec3 b = vec3(0); float w = 0.;
        for (int l = 1; l <= 7; l++) { float k = 1. / float(l); b += textureLod(uBright, uv, float(l)).rgb * k; w += k; }
        col += b / w * uBloom * 2.;
    }
    // Anamorphic streaks: the bright pass smeared sideways.
    if (uStreaks > 0.) {
        vec3 s = vec3(0);
        for (int i = -12; i <= 12; i++) {
            float x = float(i) / 12.;
            s += textureLod(uBright, uv + vec2(x * .25, 0.), 2.).rgb * exp(-abs(x) * 4.);
        }
        col += s / 12. * uStreaks * vec3(.7, .85, 1.2);
    }
    // Light shafts: march from the pixel toward the sun through the bright
    // pass, letting the sky shine through gaps (UE's light shafts).
    if (uGodRays > 0. && uSun.z > 0.) {
        vec2 d = (uSun.xy - uv) / 40.;
        vec2 p = uv; float decay = 1.; vec3 g = vec3(0);
        for (int i = 0; i < 40; i++) {
            p += d;
            vec4 s = textureLod(uScene, p, 1.);
            g += min(s.rgb, vec3(8.)) * step(500., s.a) * decay;   // only sky (far depth) feeds the shafts
            decay *= .96;
        }
        col += g / 40. * uGodRays * uSun.z;
    }
    // Exposure: manual stops times eye adaptation toward middle grey.
    float avg = lumaF(textureLod(uScene, vec2(.5), 20.).rgb);
    float auto_ = mix(1., .18 / max(avg, 1e-3), uAutoExposure);
    col *= exp2(uExposure) * clamp(auto_, .05, 20.);
    // Vignette (takes light away) and grain (breaks up banding), in linear.
    col *= 1. - uVignette * r2 * 2.2;
    col *= 1. + (hashF(gl_FragCoord.xy * 1.37 + fract(uTime * 23.) * 97.) - .5) * uGrain * 2.;
    // Tone map to display.
    vec3 disp = uTonemap == 0 ? srgbF(acesF(col))
              : uTonemap == 3 ? srgbF(min(col, .8) + max(col - .8, 0.) / (1. + max(col - .8, 0.) * 5.))
              : agx(col, uTonemap == 2 ? 1. : 0.);
    // Grade in display space (ASC CDL style), then saturation and contrast.
    disp = pow(max(disp * uGain + uLift * (1. - disp), 0.), 1. / max(uGamma, vec3(.01)));
    float l = lumaF(disp);
    disp = mix(vec3(l), disp, uSaturation);
    disp = (disp - .5) * uContrast + .5;
    disp += (hashF(gl_FragCoord.xy + 17.) - .5) / 255.;                    // dither
    ppFilmOut = vec4(clamp(disp, 0., 1.), 1.);
}
#endif

#endif
