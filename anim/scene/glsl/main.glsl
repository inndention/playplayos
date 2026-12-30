// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== scene-render entry point (appended after the world) =====
// Same camera convention as the older main.glsl, plus a G-buffer and a real depth value so meshes,
// depth of field and the sprite outlines line up with the raymarched scene.
layout(location=0) out vec4 fragColor;   // linear HDR colour
layout(location=1) out vec4 fragG;       // x view-space z (metres), y object id, zw world normal xy
uniform float uNear, uFar;
void main(){
  vec2 uv=(gl_FragCoord.xy-.5*R)/R.y;
  vec3 ro, ta; float fov, roll;
  camera(ro,ta,fov,roll);
  vec3 ww=normalize(ta-ro);
  vec3 up=vec3(sin(roll),cos(roll),0.);
  vec3 uu=normalize(cross(ww,up)), vv=cross(uu,ww);
  float f=1./tan(radians(fov)*.5);
  vec3 rd=normalize(uv.x*uu+uv.y*vv+f*ww);
  vec3 col=shade(ro,rd);
  col=max(col,vec3(0)); col=min(col,vec3(64.));
  float z = min(gDepth*dot(rd,ww), uFar*.999);
  fragColor=vec4(col,1.);
  fragG=vec4(z, gId, gN.xy);
  // perspective depth, so the mesh pass can depth-test against the raymarched scene
  float ndc=(uFar+uNear)/(uFar-uNear) - 2.*uFar*uNear/((uFar-uNear)*max(z,uNear));
  gl_FragDepth=clamp(ndc*.5+.5,0.,1.);
}
