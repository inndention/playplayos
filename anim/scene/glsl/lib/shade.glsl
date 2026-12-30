// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== lib/shade.glsl : physically based lighting for raymarched worlds =====
// A world that includes this file must define   float srMapD(vec3 p);   (scene distance only).
float srMapD(vec3 p);

vec3 srNormal(vec3 p, float e){
  const vec2 k=vec2(1,-1);
  return normalize(k.xyy*srMapD(p+k.xyy*e)+k.yyx*srMapD(p+k.yyx*e)+k.yxy*srMapD(p+k.yxy*e)+k.xxx*srMapD(p+k.xxx*e));
}
// soft shadow (k = sharpness, 8 soft .. 64 hard)
float srShadow(vec3 ro, vec3 rd, float tmin, float tmax, float k){
  float res=1., t=tmin;
  for(int i=0;i<48;i++){
    float h=srMapD(ro+rd*t);
    res=min(res,k*h/t);
    t+=clamp(h,.02,.6);
    if(res<.002||t>tmax) break;
  }
  return clamp(res,0.,1.);
}
float srAO(vec3 p, vec3 n){
  float occ=0., sca=1.;
  for(int i=0;i<5;i++){ float h=.02+.13*float(i); occ+=(h-srMapD(p+h*n))*sca; sca*=.85; }
  return clamp(1.-2.2*occ,0.,1.);
}
// --- GGX microfacet BRDF ---
float srD_GGX(float nh, float a){ float a2=a*a; float d=nh*nh*(a2-1.)+1.; return a2/(PI*d*d); }
float srG_Smith(float nv, float nl, float a){ float k=(a+1.)*(a+1.)/8.; return nv/(nv*(1.-k)+k)*nl/(nl*(1.-k)+k); }
vec3  srF_Schlick(float vh, vec3 f0){ return f0+(1.-f0)*pow(1.-vh,5.); }
vec3 srBRDF(vec3 n, vec3 v, vec3 l, vec3 albedo, float rough, float metal){
  vec3 h=normalize(v+l);
  float nl=max(dot(n,l),0.), nv=max(dot(n,v),1e-3), nh=max(dot(n,h),0.), vh=max(dot(v,h),0.);
  float a=max(rough*rough,.002);
  vec3 f0=mix(vec3(.04),albedo,metal);
  vec3 F=srF_Schlick(vh,f0);
  vec3 spec=srD_GGX(nh,a)*srG_Smith(nv,nl,a)*F/max(4.*nv*nl,1e-3);
  vec3 kd=(1.-F)*(1.-metal);
  return (kd*albedo/PI+spec)*nl;
}
// --- a simple daylight sky with sun ---
vec3 srSky(vec3 rd, vec3 sunDir, vec3 zen, vec3 hor){
  float y=max(rd.y,0.);
  vec3 c=mix(hor,zen,pow(y,.5));
  float s=max(dot(rd,sunDir),0.);
  c+=vec3(1.,.85,.6)*(pow(s,6.)*.25+pow(s,64.)*.6)+vec3(8.)*smoothstep(.9995,.9998,s);
  if(rd.y<0.) c=mix(hor,hor*.35,pow(-rd.y,.4));
  return c;
}
// Material description for srLit
struct SrMat { vec3 albedo; float rough; float metal; float sss; vec3 emit; };
SrMat srMat(vec3 a, float r, float m){ SrMat s; s.albedo=a; s.rough=r; s.metal=m; s.sss=0.; s.emit=vec3(0); return s; }
// Full lighting: sun (shadowed), sky dome, bounce, subsurface wrap for skin, rim.
vec3 srLit(vec3 p, vec3 n, vec3 v, SrMat m, vec3 sunDir, vec3 sunCol, vec3 skyCol, float shadowK){
  float sh = shadowK>0. ? srShadow(p+n*.02, sunDir, .04, 30., shadowK) : 1.;
  float ao = srAO(p,n);
  vec3 col = srBRDF(n,v,sunDir,m.albedo,m.rough,m.metal)*sunCol*sh*PI;
  float dif=.5+.5*n.y;
  col += m.albedo*(1.-m.metal)*skyCol*dif*ao;
  vec3 r=reflect(-v,n);
  vec3 f0=mix(vec3(.04),m.albedo,m.metal);
  vec3 F=srF_Schlick(max(dot(n,v),0.),f0);
  col += F*skyCol*(1.-m.rough*.85)*ao*smoothstep(-.2,.3,r.y);
  col += m.albedo*vec3(.35,.3,.25)*sunCol*.08*clamp(-n.y*.5+.5,0.,1.)*ao;   // ground bounce
  if(m.sss>0.){ // wrapped diffuse + back scatter, tinted red like skin
    float wrap=max((dot(n,sunDir)+.5)/1.5,0.);
    float back=pow(clamp(dot(v,-sunDir),0.,1.),3.)*.6;
    col += m.albedo*vec3(1.,.35,.25)*m.sss*(wrap*.35*sh+back)*sunCol*ao;
  }
  col += pow(1.-max(dot(n,v),0.),4.)*skyCol*.25*ao;   // rim
  return col + m.emit;
}
