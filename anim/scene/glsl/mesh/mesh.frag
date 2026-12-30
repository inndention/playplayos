#version 450
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// mesh shading: diffuse map, close-up detail texture, bump from the height map, GGX sun + sky
in vec3 gPos; in vec3 gNrm; in vec2 gUV; noperspective in vec3 gBary;
layout(location=0) out vec4 fragColor;
layout(location=1) out vec4 fragG;
uniform sampler2D uTex0, uTex1, uTex2; uniform vec4 uTexOn;
uniform vec3 uCamPos, uCamFwd, uSunDir, uSunCol, uSkyCol, uAlbedo;
uniform float uRough, uMetal, uUVScale, uDetailScale, uDetailNear, uDetailFar, uBump, uWire, uId;
const float PI=3.14159265;
float D(float nh,float a){ float a2=a*a; float d=nh*nh*(a2-1.)+1.; return a2/(PI*d*d); }
void main(){
  vec3 n=normalize(gNrm);
  vec3 v=normalize(uCamPos-gPos);
  float dist=length(uCamPos-gPos);
  vec2 uv=gUV*uUVScale;
  // bump: height-map gradient turned into a normal with a tangent frame built from screen derivatives
  if(uTexOn.z>.5 && uBump>0.){
    vec3 dp1=dFdx(gPos), dp2=dFdy(gPos); vec2 du1=dFdx(uv), du2=dFdy(uv);
    vec3 dp2p=cross(dp2,n), dp1p=cross(n,dp1);
    vec3 T=dp2p*du1.x+dp1p*du2.x, B=dp2p*du1.y+dp1p*du2.y;
    float inv=inversesqrt(max(dot(T,T),dot(B,B))+1e-12);
    vec2 ts=1./vec2(textureSize(uTex2,0));
    float h=texture(uTex2,uv).r, hx=texture(uTex2,uv+vec2(ts.x,0)).r, hy=texture(uTex2,uv+vec2(0,ts.y)).r;
    vec2 g=vec2(hx-h,hy-h)*uBump*64.;
    n=normalize(n-(T*inv)*g.x-(B*inv)*g.y);
  }
  vec3 alb=uTexOn.x>.5 ? pow(texture(uTex0,uv).rgb,vec3(2.2))*uAlbedo : uAlbedo;
  if(uTexOn.y>.5){ float k=1.-smoothstep(uDetailNear,uDetailFar,dist); alb*=mix(vec3(1.),texture(uTex1,uv*uDetailScale).rgb*2.,k); }
  vec3 l=normalize(uSunDir), hv=normalize(v+l);
  float nl=max(dot(n,l),0.), nv=max(dot(n,v),1e-3), nh=max(dot(n,hv),0.);
  float a=max(uRough*uRough,.003);
  vec3 f0=mix(vec3(.04),alb,uMetal);
  vec3 F=f0+(1.-f0)*pow(1.-max(dot(v,hv),0.),5.);
  float k=(uRough+1.)*(uRough+1.)/8.;
  float G=nv/(nv*(1.-k)+k)*nl/(nl*(1.-k)+k);
  vec3 col=((1.-F)*(1.-uMetal)*alb/PI+D(nh,a)*G*F/max(4.*nv*nl,1e-3))*nl*uSunCol*PI;
  col+=alb*(1.-uMetal)*uSkyCol*(.5+.5*n.y)+F*uSkyCol*(1.-uRough)*.5;
  if(uWire>0.){ float e=min(gBary.x,min(gBary.y,gBary.z)); float w=1.-smoothstep(0.,fwidth(e)*1.2,e); col=mix(col,vec3(.15,.9,.5)*.9,w*uWire); }
  fragColor=vec4(col,1.);
  fragG=vec4(dot(gPos-uCamPos,normalize(uCamFwd)),uId,n.xy);
}
