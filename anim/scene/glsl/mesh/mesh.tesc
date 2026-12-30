#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// tessellation control: split each triangle edge more the closer it is to the camera
layout(vertices=3) out;
in vec3 vPos[]; in vec3 vNrm[]; in vec2 vUV[];
out vec3 cPos[]; out vec3 cNrm[]; out vec2 cUV[];
uniform vec3 uCamPos; uniform float uTessMax, uTessNear, uTessFar;
float lvl(vec3 a, vec3 b){
  float d=distance((a+b)*.5,uCamPos);
  float k=1.-smoothstep(uTessNear,uTessFar,d);
  return max(1., uTessMax*k*k);
}
void main(){
  cPos[gl_InvocationID]=vPos[gl_InvocationID]; cNrm[gl_InvocationID]=vNrm[gl_InvocationID]; cUV[gl_InvocationID]=vUV[gl_InvocationID];
  if(gl_InvocationID==0){
    gl_TessLevelOuter[0]=lvl(vPos[1],vPos[2]);
    gl_TessLevelOuter[1]=lvl(vPos[2],vPos[0]);
    gl_TessLevelOuter[2]=lvl(vPos[0],vPos[1]);
    gl_TessLevelInner[0]=max(gl_TessLevelOuter[0],max(gl_TessLevelOuter[1],gl_TessLevelOuter[2]));
  }
}
