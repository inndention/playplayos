#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// tessellation evaluation: Phong tessellation rounds the coarse shape, then the height map pushes
// the new vertices out along the normal so close-up silhouettes get real detail.
layout(triangles, fractional_odd_spacing, ccw) in;
in vec3 cPos[]; in vec3 cNrm[]; in vec2 cUV[];
out vec3 tPos; out vec3 tNrm; out vec2 tUV;
uniform mat4 uView, uProj;
uniform sampler2D uTex2; uniform float uDisp, uPhong, uUVScale, uHasHeight;
vec3 proj(vec3 p, vec3 q, vec3 n){ return q-dot(q-p,n)*n; }
void main(){
  vec3 b=gl_TessCoord;
  vec3 p=b.x*cPos[0]+b.y*cPos[1]+b.z*cPos[2];
  vec3 n=normalize(b.x*cNrm[0]+b.y*cNrm[1]+b.z*cNrm[2]);
  vec2 uv=b.x*cUV[0]+b.y*cUV[1]+b.z*cUV[2];
  vec3 ph=b.x*proj(cPos[0],p,cNrm[0])+b.y*proj(cPos[1],p,cNrm[1])+b.z*proj(cPos[2],p,cNrm[2]);
  p=mix(p,ph,uPhong);
  if(uHasHeight>.5){ float h=textureLod(uTex2,uv*uUVScale,0.).r; p+=n*(h-.5)*uDisp; }
  tPos=p; tNrm=n; tUV=uv;
  gl_Position=uProj*uView*vec4(p,1.);
}
