#version 330
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== depth of field: thin-lens circle of confusion + scatter-as-gather bokeh =====
// Reads the scene colour and G-buffer (x = view z in metres). Physical controls like a real lens:
// focus distance (m), focal length (mm), f-stop, sensor width (mm). Bright points bloom into bokeh discs
// (circle or 6-blade hexagon), sharp foreground never gets smeared by the blurry background behind it.
#define PI 3.14159265
uniform sampler2D uCol, uG;
uniform vec2 R;
uniform float uFocus, uFocal, uFstop, uSensor, uMaxCoc, uBokeh, uHighlight, uCatEye;
out vec4 o;
float coc(float z){ // signed CoC in pixels (negative = in front of focus)
  float f=uFocal*.001, zf=max(uFocus,f*1.01), zz=max(z,.01);
  float A=f/uFstop;
  float c=A*f*(zz-zf)/(zz*(zf-f));          // metres on the sensor
  return clamp(c/(uSensor*.001)*R.x,-uMaxCoc,uMaxCoc);
}
float hexScale(float a){ // radius of a unit hexagon in direction a
  float s=PI/3.; float m=mod(a,s)-s*.5; return cos(s*.5)/cos(m);
}
void main(){
  vec2 uv=gl_FragCoord.xy/R;
  float z0=texture(uG,uv).x;
  float c0=coc(z0);
  vec3 c=texture(uCol,uv).rgb;
  vec3 acc=c; float wsum=1.;
  const int N=96;
  const float GA=2.39996323;
  float maxR=uMaxCoc;
  for(int i=0;i<N;i++){
    float fi=float(i)+.5;
    float r=sqrt(fi/float(N))*maxR;
    float a=fi*GA;
    if(uBokeh>.5) r*=hexScale(a+.3);
    vec2 off=vec2(cos(a),sin(a))*r;
    vec2 suv=uv+off/R;
    // cat's-eye vignetting: discs near the frame edge are clipped like a real lens
    if(uCatEye>0.){ vec2 cc=(uv-.5)*2.; if(length(off/maxR+cc*uCatEye*.6)>1.25) continue; }
    vec3 sc=texture(uCol,suv).rgb;
    float zs=texture(uG,suv).x;
    float cs=coc(zs);
    // a farther sample cannot blur over a nearer, sharper centre
    if(zs>z0) cs=clamp(cs,-abs(c0),abs(c0));
    float cover=smoothstep(r-1.5,r+.5,abs(cs));
    float lum=dot(sc,vec3(.2126,.7152,.0722));
    float w=cover*(1.+uHighlight*max(lum-1.,0.));
    acc+=sc*w; wsum+=w;
  }
  c=acc/wsum;   // foreground discs spill over sharp centres; background is held back by the clamp above
  o=vec4(c, abs(c0)/max(uMaxCoc,1.));
}
