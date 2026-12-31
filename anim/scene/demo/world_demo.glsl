// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== demo world: one small scene per feature, picked with shot['var'] =====
// 0 surfaces (diffuse map, close-up detail, bump, SDF tessellation)   1 characters (fluid motion)
// 2 ragdoll                3 fluids (particle liquid, smoke/fire, flow water, caustics)
// 4 phasing (through a wall, dissolve, ghost echo)                   5 looks (depth layers for DoF / grades / styles)
// uK carries per-shot knobs: var0 (detail on, bump on, displacement, -), var2 ball (x,y,z,r), var4 (-, -, -, holo)
#include "lib/shade.glsl"
#include "lib/surface.glsl"
#include "lib/character.glsl"
#include "lib/fluid.glsl"
#include "lib/phase.glsl"

const vec3 SUN = vec3(.48,.72,.35);
const vec3 SUNC = vec3(1.55,1.42,1.25);
const vec3 SKYC = vec3(.2,.26,.36);
float gGhost = 1e5;

float sdBowl(vec3 p){ // glass bowl at (-.8,0,0)
  vec3 q=p-vec3(-.8,.38,0.);
  float s=abs(length(q)-.38)-.012;
  return max(s,q.y-.0);
}
vec4 map(vec3 p){  // x distance, y material, z rig index
  vec4 r=vec4(p.y,1.,0.,0.);
  if(uVar==0){
    vec3 q=p-vec3(0,1.5,0);
    float col=sdRBox(q,vec3(.42,1.5,.42),.08);
    col+=srDisplace(p,length(p-uCamPos),.035*uK.z,5.);
    if(col<r.x) r=vec4(col,2.,0.,0.);
    float ped=sdRBox(p-vec3(1.9,.35,.2),vec3(.5,.35,.5),.03);
    if(ped<r.x) r=vec4(ped,7.,0.,0.);
  } else if(uVar==2){
    for(int i=0;i<3;i++){ float b=sdBox(p-vec3(0.,.12+float(i)*.24,2.2+float(i)*.45),vec3(1.2,.12+float(i)*.24,.23)); if(b<r.x) r=vec4(b,4.,0.,0.); }
    float ball=length(p-uK.xyz)-uK.w;
    if(ball<r.x) r=vec4(ball,3.,0.,0.);
  } else if(uVar==3){
    float bowl=sdBowl(p); if(bowl<r.x) r=vec4(bowl,8.,0.,0.);
    if(uBlobN>0){ vec3 bc=p-vec3(-.8,.9,0.); if(length(bc)<1.3){ float w=sdBlobs(p,.13); if(w<r.x) r=vec4(w,6.,0.,0.); } }
    float rim=sdTorus(p-vec3(.0,.0,0.),vec2(3.,.12)); // pool edge
    if(rim<r.x) r=vec4(rim,7.,0.,0.);
  } else if(uVar==4){
    float wall=sdBox(p-vec3(0,1.25,0),vec3(2.5,1.25,.08));
    if(wall<r.x) r=vec4(wall,5.,0.,0.);
  } else if(uVar==5){
    float col=sdCylY(p-vec3(1.4,1.,-3.),.25,1.);
    if(col<r.x) r=vec4(col,2.,0.,0.);
    for(int i=0;i<10;i++){ vec3 c=vec3(-6.+float(i)*1.4,1.6+.5*sin(float(i)*1.7),-12.-3.*hash11(float(i))); float s=length(p-c)-.09; if(s<r.x) r=vec4(s,9.,0.,float(i)); }
  }
  if(uRigN>0){
    int n = uVar==4 ? 1 : uRigN;          // in the phasing shot rig 1 is the ghost, not a solid
    for(int i=0;i<2;i++){
      if(i>=n) break;
      vec2 d=sdRig(p,i);
      if(uVar==4 && i==0) d.x=srPhaseClip(d.x,p,srPhaseWall(p,vec3(0,0,1),0.,.08,.35)*1.05,7.);
      if(d.x<r.x) r=vec4(d.x,d.y,float(i),0.);
    }
  }
  return r;
}
float srMapD(vec3 p){ return map(p).x; }
void camera(out vec3 ro, out vec3 ta, out float fov, out float roll){ srCamera(ro,ta,fov,roll); }

vec3 floorCol(vec3 p, float t){
  if(uVar==3){ // shallow pool bottom with caustics
    vec3 c=vec3(.25,.36,.4)*(.8+.2*fbm2(p.xz*2.));
    return c*(1.+srCaustics(p.xz*1.6,iTime*1.3)*1.8);
  }
  vec2 g=abs(fract(p.xz*.5)-.5);
  float line=smoothstep(.49,.5,max(g.x,g.y));
  vec3 c=mix(vec3(.3,.29,.28),vec3(.22,.21,.2),line);
  return c*(.85+.15*fbm2(p.xz*3.));
}
vec3 shadeHit(vec3 ro, vec3 rd, vec3 p, float t, vec4 h){
  vec3 n=srNormal(p,.0006*t+.0004);
  gDepth=t; gN=n; gId=h.y;
  SrMat m=srMat(vec3(.5),.6,0.);
  vec3 emit=vec3(0);
  if(h.y>=19.5){ m=srRigMat(h.y,int(h.z),p); gId=30.+h.z;
    if(uVar==4 && h.z<.5){ float a=srPhaseWall(p,vec3(0,0,1),0.,.08,.35)*1.05; emit+=srPhaseEdge(p,a,7.,.06,vec3(.3,.8,1.4)); if(uK.w>.5) emit+=srHolo(n,-rd,p,vec3(.3,.8,1.4),iTime)*smoothstep(.2,.6,a); }
  }
  else if(h.y<1.5){ m=srMat(floorCol(p,t),.75,0.); n=srBumpNoise(n,p,6.,.15); }
  else if(h.y<2.5){
    vec3 alb=srDiffuse(p,n,t,.55);
    if(uK.x>.5 || uVar==5) alb*=srDetail(p,n,t,6.,.5,2.5);
    if(uK.y>0. ) n=srBumpTex(n,p,t,.55,4.*uK.y);
    if(uK.x>.5) n=srBumpNoise(n,p,40.,.25*smoothstep(2.,.5,t));      // micro bump also fades in close up
    m=srMat(alb,.8,0.);
  }
  else if(h.y<3.5) m=srMat(vec3(.9,.25,.1),.25,0.);
  else if(h.y<4.5) m=srMat(vec3(.55,.55,.6)*(.9+.1*noise3(p*8.)),.6,0.);
  else if(h.y<5.5){ // brick wall: parallax occlusion mapping on the flat faces, triplanar bump elsewhere
    if(abs(n.z)>.9 && uTexOn.z>.5){
      vec3 T,B; vec2 uv=srPlanarUV(p,n,.6,T,B);
      vec3 v=-rd; vec3 vt=vec3(dot(v,T),dot(v,B),dot(v,n)); vec3 lt=vec3(dot(normalize(SUN),T),dot(normalize(SUN),B),dot(normalize(SUN),n));
      float ps; vec2 st=srPOM(uTex2,uv,vt,lt,.04,ps);
      vec3 alb=pow(texture(uTex0,st).rgb,vec3(2.2));
      float e=.004; float hc=texture(uTex2,st).r;
      vec2 g=vec2(texture(uTex2,st+vec2(e,0)).r-hc, texture(uTex2,st+vec2(0,e)).r-hc)/e;
      n=normalize(n-(T*g.x+B*g.y)*.02);
      m=srMat(alb*(.55+.45*ps),.85,0.);
    } else { vec3 alb=srDiffuse(p,n,t,.6); n=srBumpTex(n,p,t,.6,3.); m=srMat(alb,.85,0.); }
  }
  else if(h.y<6.5){ // liquid
    vec3 v=-rd; vec3 rf=refract(rd,n,1./1.33);
    vec3 bp=p+rf*.25; vec3 behind=floorCol(vec3(bp.x,0.,bp.z),t)*SKYC*2.;
    vec3 refl=srSky(reflect(rd,n),normalize(SUN),vec3(.25,.45,.85),vec3(.8,.85,.9));
    return srWater(n,v,normalize(SUN),refl,behind,.25);
  }
  else if(h.y<7.5) m=srMat(vec3(.75,.72,.68),.5,0.);
  else if(h.y<8.5){ // glass bowl: mostly reflection + a bit of tint
    float f=.04+.96*pow(1.-max(dot(n,-rd),0.),5.);
    vec3 refl=srSky(reflect(rd,n),normalize(SUN),vec3(.25,.45,.85),vec3(.8,.85,.9));
    return mix(floorCol(p,t)*.9,refl,f)+pow(max(dot(reflect(rd,n),normalize(SUN)),0.),200.)*20.;
  }
  else { vec3 c=.5+.5*cos(TAU*(h.w*.13+vec3(0,.33,.67))); return c*30.; }   // fairy lights (for bokeh)
  return srLit(p,n,-rd,m,normalize(SUN),SUNC,SKYC,14.)+emit;
}
vec3 shade(vec3 ro, vec3 rd){
  vec3 sun=normalize(SUN);
  vec3 sky=srSky(rd,sun,vec3(.12,.25,.55),vec3(.5,.56,.64));
  float t=.02; vec4 h=vec4(0); bool hit=false;
  float tmax=80.;
  for(int i=0;i<200;i++){
    vec3 p=ro+rd*t;
    h=map(p);
    if(uVar==4 && uRigN>1) gGhost=min(gGhost, sdRig(p,1).x);
    if(h.x<.0004*t){ hit=true; break; }
    t+=h.x*(uVar==0?.6:.85);
    if(t>tmax) break;
  }
  vec3 col=sky;
  if(hit) col=shadeHit(ro,rd,ro+rd*t,t,h);
  else gDepth=1e5;
  // water surface of the pool in the fluid shot (analytic plane at y=.12 inside the rim)
  if(uVar==3){
    float tp=(.12-ro.y)/rd.y;
    vec3 pp=ro+rd*tp;
    if(tp>0. && tp<t && length(pp.xz)<3.){
      vec3 n=srFlowNormal(pp.xz,vec2(.4,.15)+.3*srCurl(vec3(pp.xz*.5,iTime*.1)).xy,iTime,.25);
      vec3 refl=srSky(reflect(rd,n),sun,vec3(.22,.4,.78),vec3(.78,.83,.9));
      float f=.02+.98*pow(1.-max(dot(n,-rd),0.),5.);
      float foam=srFoam(pp.xz,iTime,smoothstep(.6,.3,length(pp.xz-vec2(-.8,0.))));
      col=mix(col*vec3(.6,.85,.85),refl,f)+foam*vec3(.9)*1.5+pow(max(dot(reflect(rd,n),sun),0.),300.)*30.;
      if(gDepth>tp){ gDepth=tp; gId=11.; gN=n; }
    }
    // smoke + fire volume rising from a burner at x=1.5
    vec4 sm=srSmokeVolume(ro,rd,vec3(1.5,1.3,0.),vec3(.75,1.3,.5),sun,SUNC*.8,SKYC*1.2,hit?t:tmax,40.);
    col=col*sm.w+sm.rgb;
  }
  if(uVar==4) col+=srGhostGlow(gGhost,vec3(.4,.7,1.3),1.2);
  return col;
}
