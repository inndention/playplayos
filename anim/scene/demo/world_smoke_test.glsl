// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// tiny world used by the self-test: ground, a sphere and two characters
#include "lib/shade.glsl"
#include "lib/surface.glsl"
#include "lib/character.glsl"
float srMapD(vec3 p){ float d=min(p.y, length(p-vec3(1.2,.6,0))-.6); return min(d, sdRigs(p).x); }
void camera(out vec3 ro, out vec3 ta, out float fov, out float roll){ srCamera(ro,ta,fov,roll); }
vec3 shade(vec3 ro, vec3 rd){
  vec3 sun=normalize(vec3(.5,.7,.3));
  float t=.01; float d;
  for(int i=0;i<128;i++){ d=srMapD(ro+rd*t); if(d<.0005*t) break; t+=d*.9; if(t>60.) break; }
  if(t>60.) return srSky(rd,sun,vec3(.25,.45,.85),vec3(.8,.85,.9));
  vec3 p=ro+rd*t; vec3 n=srNormal(p,.0008*t); gDepth=t; gN=n;
  vec3 rr=sdRigs(p);
  SrMat m;
  if(rr.x<.002){ m=srRigMat(rr.y,int(rr.z),p); gId=1.+rr.z; }
  else if(p.y<.01){ m=srMat(srDiffuse(p,n,t,.5)*srDetail(p,n,t,4.,1.,4.),.8,0.); n=srBumpNoise(n,p,8.,.3); gId=0.; }
  else { m=srMat(vec3(.8,.2,.1),.3,0.); gId=3.; }
  return srLit(p,n,-rd,m,sun,vec3(3.,2.8,2.5),vec3(.35,.45,.6),16.);
}
