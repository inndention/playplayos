// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== lib/fluid.glsl : fluid looks for raymarched worlds =====
// Three layers of "fake it well" fluid:
//  1. Liquid bodies from simulated particles (sr/fluid.py Particles -> uBlob): metaball smooth union.
//  2. Smoke and fire from a real 2D stable-fluid sim (sr/fluid.py Smoke2D -> uFluid), drawn as a lit volume slab
//     with 3D noise detail so it reads as volumetric.
//  3. Pure shader tricks with no simulation: curl-noise flow, flow-mapped water surfaces, caustics, foam.

// ---------- 1. particle liquid ----------
float sdBlobs(vec3 p, float k){
  float d=1e5;
  for(int i=0;i<64;i++){
    if(i>=uBlobN) break;
    vec4 b=uBlob[i];
    d=smin(d,length(p-b.xyz)-b.w,k);
  }
  return d;
}
// cheap bound for the whole particle cloud (centre xyz, radius w) - pass from Python in uK or compute once
// Water shading: Fresnel reflection + refracted, absorbed transmission + sun glint.
vec3 srWater(vec3 n, vec3 v, vec3 sunDir, vec3 refl, vec3 behind, float thickness){
  float f=.02+.98*pow(1.-max(dot(n,v),0.),5.);
  vec3 absorb=exp(-thickness*vec3(2.2,.7,.35));               // red goes first, water looks blue-green
  vec3 trans=behind*absorb;
  vec3 h=normalize(v+sunDir);
  float spec=pow(max(dot(n,h),0.),400.)*40.;
  return mix(trans,refl,f)+spec*vec3(1.,.95,.85);
}
// ---------- 2. stable-fluid smoke / fire volume ----------
// The 2D sim fills an x-y slab centred at c with half-size hs (z gives the slab depth).
vec3 srBlackbody(float t){ // t 0..1 -> dark red .. yellow white
  return vec3(1.,.35,.06)*smoothstep(.15,.6,t)*3.+vec3(1.,.8,.4)*smoothstep(.5,1.,t)*6.;
}
vec4 srSmokeVolume(vec3 ro, vec3 rd, vec3 c, vec3 hs, vec3 sunDir, vec3 sunCol, vec3 ambient, float tmax, float steps){
  vec3 ird=1./rd; vec3 t0=(c-hs-ro)*ird, t1=(c+hs-ro)*ird;
  vec3 tn=min(t0,t1), tf=max(t0,t1);
  float a=max(max(tn.x,tn.y),max(tn.z,0.)), b=min(min(tf.x,tf.y),min(tf.z,tmax));
  if(a>=b || uFluidOn<.5) return vec4(0,0,0,1);
  float dt=(b-a)/steps; float T=1.; vec3 col=vec3(0);
  float t=a+dt*hash12(gl_FragCoord.xy);
  for(int i=0;i<64;i++){
    if(float(i)>=steps||T<.02) break;
    vec3 p=ro+rd*t;
    vec3 l=(p-c)/hs;                                   // -1..1 in the slab
    vec4 f=texture(uFluid,l.xy*.5+.5);
    float prof=exp(-l.z*l.z*2.5/(.3+f.r));             // thick where dense
    float det=.55+.9*fbm3(p*3.+vec3(0,-iTime*.6,0));    // 3D detail the 2D sim does not have
    float dens=f.r*prof*det*4.;
    if(dens>.002){
      // one light sample toward the sun for self shadowing
      vec3 lp=p+sunDir*hs.y*.25; vec3 ll=(lp-c)/hs;
      float ld=texture(uFluid,ll.xy*.5+.5).r*exp(-ll.z*ll.z*2.)*4.;
      vec3 lit=sunCol*exp(-ld*1.8)*.6+ambient;
      vec3 emit=srBlackbody(clamp(f.g*1.4,0.,1.))*f.g*4.;
      float ab=1.-exp(-dens*dt*6.);
      col+=T*ab*(lit*vec3(.55,.54,.52)+emit);
      T*=1.-ab;
    }
    t+=dt;
  }
  return vec4(col,T);
}
// ---------- 3. shader-only tricks ----------
// curl noise: divergence-free swirling flow for smoke wisps, spray, magic, sparks
vec3 srCurl(vec3 p){
  const float e=.1;
  vec3 dx=vec3(e,0,0), dy=vec3(0,e,0), dz=vec3(0,0,e);
  #define POT(q) vec3(noise3(q), noise3(q+vec3(31.4,7.1,2.3)), noise3(q+vec3(5.2,47.9,13.7)))
  vec3 px0=POT(p-dx), px1=POT(p+dx), py0=POT(p-dy), py1=POT(p+dy), pz0=POT(p-dz), pz1=POT(p+dz);
  return vec3((py1.z-py0.z)-(pz1.y-pz0.y), (pz1.x-pz0.x)-(px1.z-px0.z), (px1.y-px0.y)-(py1.x-py0.x))/(2.*e);
}
// height of a flow-mapped water surface: two phases blended so the texture can follow a flow field forever
// without stretching (the classic Valve flow-map trick). flow: direction*speed at this point.
float srFlowHeight(vec2 xz, vec2 flow, float t){
  float ph0=fract(t*.5), ph1=fract(t*.5+.5);
  float w=abs(ph0-.5)*2.;
  float h0=fbm2((xz-flow*ph0)*2.3), h1=fbm2((xz-flow*ph1)*2.3+vec2(17.3,9.1));
  float ripple=.5*sin(dot(xz,vec2(3.1,1.7))*4.-t*3.)+.5;
  return mix(h0,h1,w)*.8+ripple*.08;
}
vec3 srFlowNormal(vec2 xz, vec2 flow, float t, float amp){
  float e=.02, h=srFlowHeight(xz,flow,t);
  return normalize(vec3(-(srFlowHeight(xz+vec2(e,0),flow,t)-h)/e*amp, 1., -(srFlowHeight(xz+vec2(0,e),flow,t)-h)/e*amp));
}
// caustics: light focused by a moving water surface, projected onto the floor below
float srCaustics(vec2 p, float t){
  float c=0.;
  for(int i=0;i<3;i++){
    vec2 q=p*(1.5+float(i)*.8)+vec2(t*.3,t*.21)*(1.+float(i)*.4);
    vec2 g=floor(q), f=fract(q); float m=1.;
    for(int y=-1;y<=1;y++) for(int x=-1;x<=1;x++){
      vec2 o=vec2(x,y); vec2 r=hash22(g+o); r=.5+.4*sin(t*.8+TAU*r);
      m=min(m,length(o+r-f));
    }
    c+=pow(1.-smoothstep(0.,.6,m),3.)*.6;
  }
  return c;
}
// foam where the surface is churned (high curvature / near an obstacle)
float srFoam(vec2 xz, float t, float churn){
  float n=fbm2(xz*6.+vec2(t*.4,0.));
  return smoothstep(.55-churn*.4,.75,n)*churn;
}
