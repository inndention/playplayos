#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// mesh pass: vertices go straight to the tessellation stage in world space
layout(location=0) in vec3 inPos; layout(location=1) in vec3 inNrm; layout(location=2) in vec2 inUV;
uniform mat4 uModel;
out vec3 vPos; out vec3 vNrm; out vec2 vUV;
void main(){ vPos=(uModel*vec4(inPos,1.)).xyz; vNrm=normalize(mat3(uModel)*inNrm); vUV=inUV; }
