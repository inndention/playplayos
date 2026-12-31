#version 330
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== colour grade: exposure, white balance, bloom/halation, tone map, then display grading =====
// Values come from sr/mood.py (a mood preset, a blend of moods, or the automatic grade). The same maths runs
// in numpy for .cube LUT export, so a look made here can be loaded into Resolve, OBS or ffmpeg's lut3d.
uniform sampler2D uCol;
uniform vec2 R;
uniform float uExposure, uContrast, uPivot, uSat, uVibrance, uSplitBal, uBloom, uHalation, uToe;
uniform vec3 uWB, uLift, uGamma, uGain, uShadowTint, uHighTint, uTint, uLiftL;
uniform float uSatL;   // legacy uSat (applied after the grade so old shot lists look the same)
out vec4 o;
vec3 aces(vec3 x){ const float a=2.51,b=.03,c=2.43,d=.59,e=.14; return clamp((x*(a*x+b))/(x*(c*x+d)+e),0.,1.); }
float luma(vec3 c){ return dot(c,vec3(.2126,.7152,.0722)); }
void main(){
  vec2 uv=gl_FragCoord.xy/R;
  vec3 col=texture(uCol,uv).rgb;
  // bloom from the mip chain (bright parts only) + red halation like film
  vec3 bl=textureLod(uCol,uv,3.).rgb*.5+textureLod(uCol,uv,4.5).rgb*.35+textureLod(uCol,uv,6.).rgb*.3;
  vec3 glow=max(bl-.6,0.);
  col+=glow*uBloom + glow*vec3(1.,.25,.1)*uHalation;
  // scene-referred: exposure + white balance
  col*=uExposure*uWB*uTint;
  col=aces(col);
  col=pow(col,vec3(1./2.2));
  // display-referred grade
  float l=luma(col);
  col=mix(col, col*uShadowTint, (1.-smoothstep(0.,.5+uSplitBal*.3,l)));
  col=mix(col, col*uHighTint, smoothstep(.45+uSplitBal*.3,1.,l));
  col=(col-uPivot)*uContrast+uPivot;                       // contrast around a pivot
  col=pow(max(col*uGain+uLift*(1.-col),0.),1./max(uGamma,vec3(.05)));   // lift / gamma / gain
  col=max(col,0.);
  l=luma(col);
  float s=max(max(col.r,col.g),col.b)-min(min(col.r,col.g),col.b);
  col=mix(vec3(l),col,uSat*(1.+uVibrance*(1.-s)));        // saturation + vibrance (protects already-rich colour)
  col=uToe+col*(1.-uToe);                                   // faded blacks
  // legacy shot-list controls
  l=luma(col); col=mix(vec3(l),col,uSatL);
  col=uLiftL+col*(1.-uLiftL);
  o=vec4(clamp(col,0.,1.),1.);
}
