#version 330
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== finishing: the older post effects on the graded picture =====
// letterbox band, camera shake, heat shimmer, chromatic aberration, zoom blur, g-force tunnel, vignette,
// grain, TV static, flash and fade. Uniform names match the older post.glsl so old shot lists still work.
uniform sampler2D tex; uniform vec2 R; uniform vec2 S;
uniform float uFlash, uFade, uGrain, uTime, uCA, uStatic, uVignette;
uniform vec3 uFlashCol;
uniform vec2 uShake; uniform float uShakeRot, uTunnel, uZoomBlur, uHeat, uBlur;
uniform float uPhaseSplit;   // phasing: RGB channels pulled apart along a jittering axis (0..1)
out vec4 o;
float h(vec2 p){ return fract(sin(dot(p,vec2(12.9898,78.233)))*43758.5453); }
float n2(vec2 p){ vec2 i=floor(p),f=fract(p); f=f*f*(3.-2.*f); return mix(mix(h(i),h(i+vec2(1,0)),f.x),mix(h(i+vec2(0,1)),h(i+vec2(1,1)),f.x),f.y); }
vec3 samp(vec2 uv, float lod){ return textureLod(tex,clamp(uv,.001,.999),lod).rgb; }
void main(){
  vec2 px=gl_FragCoord.xy;
  float bar=(R.y-S.y)*.5;
  if(px.y<bar||px.y>R.y-bar){ o=vec4(0,0,0,1); return; }
  vec2 uv0=(px-vec2(0,bar))/S;
  float mag=length(uShake)+abs(uShakeRot)*.6;
  float zoom=1.+min(mag*2.2,.12);
  vec2 c0=(uv0-.5)*vec2(S.x/S.y,1.);
  float cr=cos(uShakeRot), sr=sin(uShakeRot);
  c0=mat2(cr,sr,-sr,cr)*c0/zoom;
  vec2 uv=c0/vec2(S.x/S.y,1.)+.5+uShake;
  if(uHeat>0.){ uv+=uHeat*.006*vec2(n2(uv*vec2(18.,9.)+vec2(0,uTime*9.))-.5, n2(uv*vec2(14.,22.)-vec2(uTime*7.,0))-.5); }
  vec2 cc=uv-.5;
  float ca=uCA*(.0025+uZoomBlur*.006)*dot(cc,cc)*4.;
  float lod=uBlur*3.5;
  vec3 col;
  vec2 ps=uPhaseSplit*.012*vec2(cos(uTime*7.3),sin(uTime*5.1))*(.6+.4*h(vec2(floor(uTime*24.),3.)));
  col.r=samp(uv-cc*ca+ps,lod).r; col.g=samp(uv,lod).g; col.b=samp(uv+cc*ca-ps,lod).b;
  if(uZoomBlur>0.){
    vec3 acc=col; float w=1.;
    for(int i=1;i<9;i++){ float k=float(i)/8.; acc+=samp(uv-cc*k*uZoomBlur*.12,1.+k*1.5)*(1.-k*.5); w+=1.-k*.5; }
    col=acc/w;
  }
  vec2 vc=(uv0-.5)*vec2(1.,.75);
  col*=1.-uVignette*pow(length(vc),2.2);
  if(uTunnel>0.){
    float r=length((uv0-.5)*vec2(S.x/S.y,1.));
    float edge=mix(1.4,.16,uTunnel);
    float grey=smoothstep(edge*.55,edge,r);
    float l2=dot(col,vec3(.299,.587,.114));
    col=mix(col,vec3(l2)*.8,grey*min(1.,uTunnel*1.6));
    col*=1.-smoothstep(edge*.75,edge*1.25,r);
  }
  float g=h(px+fract(uTime*7.13)*vec2(91.,37.))-.5; col+=g*uGrain;
  if(uStatic>0.){ float s=h(floor(px/2.)+floor(uTime*30.)*vec2(3.1,7.7)); float sl=.8+.2*sin(px.y*.9+uTime*60.); col=mix(col,vec3(s*sl),uStatic); }
  col=mix(col,uFlashCol,clamp(uFlash,0.,1.));
  col*=1.-clamp(uFade,0.,1.);
  o=vec4(col,1.);
}
