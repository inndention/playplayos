// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== scene-render globals (always included after core/common) =====
// Camera set from Python (shot['cam']); a world may call srCamera() inside its camera().
uniform vec3  uCamPos, uCamTarget;
uniform float uFov, uRoll;
// Character rigs: up to 2 rigs x 20 joints, world space (see sr/anim.py JOINTS for the order).
uniform vec3  uJ[40];
uniform int   uRigN;
uniform vec4  uRigLook[2];   // per rig: x skin tone 0..1, y shirt hue 0..1, z hair hue/dark 0..1, w body build 0..1
// Fluid particles (metaballs): xyz position, w radius. From sr/fluid.py Particles.
uniform vec4  uBlob[64];
uniform int   uBlobN;
// Textures (bound by the renderer when shot['tex'] names them). 0 diffuse, 1 detail, 2 height, 3 spare.
uniform sampler2D uTex0, uTex1, uTex2, uTex3;
uniform vec4  uTexOn;        // 1 where a texture is bound
uniform sampler2D uFluid;    // 2D stable-fluid field: r density, g temperature, ba velocity
uniform float uFluidOn;
// Generic per-shot feature knobs (0..1) the demo / worlds can read: shot['k'] = [a,b,c,d]
uniform vec4  uK;

// G-buffer values a world can set while shading (optional; legacy worlds leave the defaults).
float gDepth = 1e5;   // ray distance to the visible surface (main converts to view z)
float gId    = 0.;    // object id: outlines in the sprite style follow id changes
vec3  gN     = vec3(0.);

void srCamera(out vec3 ro, out vec3 ta, out float fov, out float roll){ ro=uCamPos; ta=uCamTarget; fov=uFov; roll=uRoll; }
