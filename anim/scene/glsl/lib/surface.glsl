// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== lib/surface.glsl : diffuse maps, close-up detail textures, bump mapping, SDF tessellation =====
// Textures come from shot['tex'] = {'uTex0': 'stone_diffuse.png', 'uTex1': 'grain_detail.png', 'uTex2': 'stone_height.png'}.
// t = ray distance of the hit (for mip choice and fading), scale = texture repeats per metre.

// Mip level so a texture never shimmers in the distance: one texel per pixel footprint.
float srTexLod(sampler2D s, float t, float scale){
  float px = t*tan(radians(uFov>0.?uFov:45.)*.5)/R.y;   // metres covered by one pixel at distance t (main.glsl lens)
  float texel = 1./(scale*float(textureSize(s,0).x));
  return max(0., log2(px/texel));
}
// Triplanar projection: no UVs needed on raymarched shapes.
vec3 srTriplanar(sampler2D s, vec3 p, vec3 n, float scale, float lod){
  vec3 w=pow(abs(n),vec3(6.)); w/=w.x+w.y+w.z;
  return textureLod(s,p.yz*scale,lod).rgb*w.x + textureLod(s,p.zx*scale,lod).rgb*w.y + textureLod(s,p.xy*scale,lod).rgb*w.z;
}
// --- diffuse (albedo) map; falls back to a procedural stone when uTex0 is not bound ---
vec3 srDiffuse(vec3 p, vec3 n, float t, float scale){
  if(uTexOn.x>.5){
    vec3 c=srTriplanar(uTex0,p,n,scale,srTexLod(uTex0,t,scale));
    return pow(c,vec3(2.2));            // textures are sRGB; light in linear
  }
  float f=fbm3(p*scale*4.);
  return mix(vec3(.32,.3,.28),vec3(.55,.5,.44),f);
}
// --- close-up detail texture: a fine second layer that fades in as the camera gets near ---
// Returns a multiplier around 1. near: distance where the detail is full, far: where it is gone.
vec3 srDetail(vec3 p, vec3 n, float t, float scale, float near, float far){
  float k=smoothstep(far,near,t);
  if(k<=0.) return vec3(1.);
  vec3 d = uTexOn.y>.5 ? srTriplanar(uTex1,p,n,scale,srTexLod(uTex1,t,scale))*2.
                       : vec3(.75+.5*noise3(p*scale*6.));
  return mix(vec3(1.),d,k);
}
// --- height lookups (texture or procedural) ---
float srHeightTex(vec3 p, vec3 n, float scale, float lod){ return dot(srTriplanar(uTex2,p,n,scale,lod),vec3(.333)); }
// --- bump mapping from the height texture: perturbs the normal without changing the shape ---
vec3 srBumpTex(vec3 n, vec3 p, float t, float scale, float strength){
  if(uTexOn.z<.5) return n;
  float lod=srTexLod(uTex2,t,scale);
  float e=.5/(scale*float(textureSize(uTex2,0).x))*exp2(lod);
  vec3 a=normalize(abs(n.y)<.9?cross(n,vec3(0,1,0)):cross(n,vec3(1,0,0)));
  vec3 b=cross(n,a);
  float h0=srHeightTex(p,n,scale,lod);
  float ha=srHeightTex(p+a*e,n,scale,lod), hb=srHeightTex(p+b*e,n,scale,lod);
  vec3 g=(a*(ha-h0)+b*(hb-h0))/e;
  return normalize(n-strength*.01*g);
}
// --- procedural bump (any frequency): good for skin pores, cloth weave, plaster, metal brushing ---
vec3 srBumpNoise(vec3 n, vec3 p, float freq, float strength){
  float e=.15/freq;
  float h0=fbm3(p*freq);
  vec3 g=vec3(fbm3((p+vec3(e,0,0))*freq)-h0, fbm3((p+vec3(0,e,0))*freq)-h0, fbm3((p+vec3(0,0,e))*freq)-h0)/e;
  g-=n*dot(g,n);
  return normalize(n-strength*g/freq);
}
// --- SDF "tessellation": distance-adaptive displacement ---
// Real triangles get tessellated in the mesh pass (shaders/mesh). For raymarched shapes the same idea is
// to add finer displacement octaves only where the camera is close, so far surfaces stay cheap and smooth
// and near surfaces gain real silhouette detail. Use inside map(): d += srDisplace(p, camDist, amp, freq);
// then march with a step factor of ~.6 because displacement breaks the distance bound a little.
float srTessOctaves(float camDist, float freq){ return clamp(7.-log2(max(camDist*freq,1e-3)), 1., 7.); }
float srDisplace(vec3 p, float camDist, float amp, float freq){
  float oct=srTessOctaves(camDist,freq);
  float s=0., a=amp, f=freq, w=0.;
  for(int i=0;i<7;i++){
    float on=clamp(oct-float(i),0.,1.);   // octaves fade in smoothly (no popping)
    if(on<=0.) break;
    s+=on*a*(noise3(p*f+float(i)*7.31)-.5);
    a*=.5; f*=2.03;
  }
  return s;
}
// --- parallax occlusion mapping: bricks, cobbles, panels look deep without extra geometry ---
// h: height texture (white = high). uv: surface uv. v: direction from surface to eye in tangent space
// (x along u, y along v, z out of the surface). depth: how deep the relief is in uv units (~.03..08).
// Returns the shifted uv; shadow gets a soft self-shadow factor toward the light l (tangent space).
vec2 srPOM(sampler2D h, vec2 uv, vec3 v, vec3 l, float depth, out float shadow){
  float n=mix(32.,8.,abs(v.z));                     // more steps at grazing angles
  vec2 dUV=-v.xy/max(v.z,.15)*depth/n;
  float layer=1./n, cur=1., hgt=texture(h,uv).r;
  vec2 st=uv;
  for(int i=0;i<32;i++){ if(float(i)>=n||hgt>=cur) break; st+=dUV; cur-=layer; hgt=texture(h,st).r; }
  // refine between the last two samples
  vec2 prev=st-dUV; float after=hgt-cur, before=texture(h,prev).r-(cur+layer);
  float w=after/(after-before+1e-5); st=mix(st,prev,clamp(w,0.,1.));
  // self shadow: march toward the light and look for higher ground
  shadow=1.; float h0=texture(h,st).r;
  if(l.z>0.){ for(int i=1;i<9;i++){ vec2 q=st+l.xy/l.z*depth*float(i)/16.; float hh=texture(h,q).r-(h0+float(i)/16.*1.); shadow=min(shadow,1.-clamp(hh*6.,0.,1.)); } }
  return st;
}
// tangent frame for an axis-aligned face (raymarched walls, floors, boxes): returns uv and builds T,B
vec2 srPlanarUV(vec3 p, vec3 n, float scale, out vec3 T, out vec3 B){
  vec3 a=abs(n);
  if(a.x>a.y&&a.x>a.z){ T=vec3(0,0,-sign(n.x)); B=vec3(0,1,0); return vec2(dot(p,T),p.y)*scale; }
  if(a.y>a.z){ T=vec3(1,0,0); B=vec3(0,0,-sign(n.y)); return vec2(p.x,dot(p,B))*scale; }
  T=vec3(sign(n.z),0,0); B=vec3(0,1,0); return vec2(dot(p,T),p.y)*scale;
}
// rounded-edge highlight for hard SDF edges: tilt the normal toward the edge so speculars catch a rim.
// edge: distance to the nearest edge (e.g. from the box's local coordinates), r: bevel width.
vec3 srBevel(vec3 n, vec3 edgeDir, float edge, float r){ return normalize(n+edgeDir*(1.-smoothstep(0.,r,edge))*.8); }
