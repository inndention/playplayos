#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// passes triangles through and adds barycentrics so the fragment shader can draw a wireframe overlay
layout(triangles) in; layout(triangle_strip, max_vertices=3) out;
in vec3 tPos[]; in vec3 tNrm[]; in vec2 tUV[];
out vec3 gPos; out vec3 gNrm; out vec2 gUV; noperspective out vec3 gBary;
void main(){
  for(int i=0;i<3;i++){
    gPos=tPos[i]; gNrm=tNrm[i]; gUV=tUV[i]; gBary=vec3(i==0,i==1,i==2);
    gl_Position=gl_in[i].gl_Position; EmitVertex();
  }
  EndPrimitive();
}
