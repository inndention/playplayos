#version 330
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== "ultra high resolution flat sprite" render style =====
// Turns the lit 3D frame into clean flat artwork: Kuwahara flattening (paint-like flat regions that keep
// edges), cel bands in luminance with the hue kept, and crisp ink lines from depth, object id, normals and
// colour. Render at 2x or more (look.sprite.supersample) and the lines come out razor sharp when scaled down.
uniform sampler2D uCol, uG;
uniform vec2 R;
uniform float uRadius, uBands, uInk, uInkWidth, uSatBoost, uShadowHue;
uniform vec3 uInkCol;
out vec4 o;
vec3 kuwahara(vec2 uv){
  int r=int(uRadius);
  vec3 m[4]; vec3 s[4];
  for(int k=0;k<4;k++){ m[k]=vec3(0); s[k]=vec3(0); }
  for(int j=-r;j<=r;j++) for(int i=-r;i<=r;i++){
    vec3 c=texture(uCol,uv+vec2(i,j)/R).rgb; c=c/(1.+c);   // compress HDR so highlights do not dominate
    if(i<=0&&j<=0){ m[0]+=c; s[0]+=c*c; }
    if(i>=0&&j<=0){ m[1]+=c; s[1]+=c*c; }
    if(i<=0&&j>=0){ m[2]+=c; s[2]+=c*c; }
    if(i>=0&&j>=0){ m[3]+=c; s[3]+=c*c; }
  }
  float n=float((r+1)*(r+1)); float best=1e9; vec3 res=vec3(0);
  for(int k=0;k<4;k++){ vec3 mu=m[k]/n; vec3 v=abs(s[k]/n-mu*mu); float vs=v.r+v.g+v.b; if(vs<best){best=vs;res=mu;} }
  return res/(1.-min(res,vec3(.999)));
}
float edgeAt(vec2 uv){
  vec4 g0=texture(uG,uv); float e=0.;
  vec3 c0=texture(uCol,uv).rgb; float l0=log2(dot(c0,vec3(.3,.59,.11))+1e-3);
  for(int k=0;k<8;k++){
    float a=float(k)*.785398;
    vec2 d=vec2(cos(a),sin(a))*uInkWidth/R;
    vec4 g=texture(uG,uv+d);
    float dz=abs(g.x-g0.x)/max(min(g.x,g0.x),.05);
    float did=abs(g.y-g0.y)>.5?1.:0.;
    float dn=length(g.zw-g0.zw);
    float l=log2(dot(texture(uCol,uv+d).rgb,vec3(.3,.59,.11))+1e-3);
    e=max(e, max(max(smoothstep(.06,.12,dz), did), max(smoothstep(.5,.9,dn)*.8, smoothstep(1.6,2.6,abs(l-l0))*.6)));
  }
  return e;
}
void main(){
  vec2 uv=gl_FragCoord.xy/R;
  vec3 c=uRadius>0.?kuwahara(uv):texture(uCol,uv).rgb;
  float L=dot(c,vec3(.2126,.7152,.0722))+1e-4;
  // cel bands in log luminance (equal steps to the eye); a soft knee keeps band edges anti-aliased
  float ll=log2(L)*uBands*.5;
  float q=floor(ll)+smoothstep(.45,.55,fract(ll));
  float Lq=exp2(q/(uBands*.5));
  vec3 cel=c*(Lq/L);
  float l2=dot(cel,vec3(.2126,.7152,.0722));
  cel=mix(vec3(l2),cel,uSatBoost);
  // painterly shadow hue shift: shadows lean cool, lights lean warm
  float sh=1.-smoothstep(.05,.5,l2);
  cel*=mix(vec3(1.),vec3(.8,.9,1.25),sh*uShadowHue);
  float e=edgeAt(uv)*uInk;
  float bg=texture(uG,uv).x>1e4?1.:0.;     // sky gets no ink fill
  o=vec4(mix(cel,uInkCol,clamp(e,0.,1.)), 1.);
}
