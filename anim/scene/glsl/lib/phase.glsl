// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== lib/phase.glsl : phasing (passing through walls, dissolves, ghost echoes, holograms) =====
// Dissolve mask: solid where noise is above `amount`. Use in map():  d = srPhaseClip(d, p, amount, scale);
// It keeps a usable distance bound so the raymarch stays stable while the shape breaks apart.
float srPhaseNoise(vec3 p, float scale){ return fbm3(p*scale)*1.15-.08; }
float srPhaseClip(float d, vec3 p, float amount, float scale){
  if(amount<=0.) return d;
  float n=srPhaseNoise(p,scale);
  return max(d, (amount-n)*.35/scale);
}
// glowing rim on the edge of the dissolve (add to emission). width ~ .05
vec3 srPhaseEdge(vec3 p, float amount, float scale, float width, vec3 glowCol){
  if(amount<=0.) return vec3(0);
  float n=srPhaseNoise(p,scale);
  float e=1.-smoothstep(0.,width,n-amount);
  return glowCol*e*e*6.;
}
// How far "into" a wall plane a point is: 1 inside the wall slab, fading out over `soft` metres either side.
// Drive the dissolve amount with it and a body phases through the wall without a seam.
float srPhaseWall(vec3 p, vec3 planeN, float planeD, float halfThick, float soft){
  float s=abs(dot(p,planeN)-planeD)-halfThick;
  return 1.-smoothstep(0.,soft,s);
}
// Ghost / echo: while marching the main ray, also track the smallest distance to the ghost shape
// (for example rig 1 set to rig 0 a few frames ago). The glow from that minimum gives a see-through,
// volumetric-looking afterimage without a second full render.
vec3 srGhostGlow(float minDist, vec3 col, float strength){ return col*strength*exp(-minDist*28.)*.9 + col*strength*exp(-minDist*6.)*.12; }
// Hologram surface: scanlines + fresnel + flicker, for a phased-out / projected look.
vec3 srHolo(vec3 n, vec3 v, vec3 p, vec3 tint, float t){
  float fr=pow(1.-abs(dot(n,v)),2.);
  float scan=.6+.4*sin(p.y*220.-t*12.);
  float flick=.85+.15*step(.5,hash11(floor(t*18.)));
  return tint*(fr*3.+.25)*scan*flick;
}
