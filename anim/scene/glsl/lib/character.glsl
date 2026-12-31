// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
// ===== lib/character.glsl : detailed characters driven by a 20-joint skeleton =====
// Joints come from Python (sr/anim.py for animation, sr/ragdoll.py for physics) in uJ[rig*20 + i]:
//  0 pelvis 1 spine 2 chest 3 neck 4 head-centre 5 L shoulder 6 L elbow 7 L wrist 8 R shoulder 9 R elbow 10 R wrist
//  11 L hip 12 L knee 13 L ankle 14 R hip 15 R knee 16 R ankle 17 L toe 18 R toe 19 nose tip (face direction)
// Because the body is built from the joint positions every frame, the same model works for keyframed motion,
// procedural gaits, blends and a falling ragdoll, and limbs flow into each other with smooth unions.
// Materials: 20 skin, 21 shirt, 22 trousers, 23 hair, 24 eye white, 25 iris, 26 shoes, 27 lips
#define RIG_SKIN 20.
#define RIG_SHIRT 21.
#define RIG_PANTS 22.
#define RIG_HAIR 23.
#define RIG_EYE 24.
#define RIG_IRIS 25.
#define RIG_SHOE 26.
#define RIG_LIPS 27.

vec3 rj(int b, int i){ return uJ[b+i]; }
// ellipsoid in a local frame (r=right, u=up, f=forward)
float srEllF(vec3 q, vec3 r, vec3 u, vec3 f, vec3 rad){ return sdEllipsoid(vec3(dot(q,r),dot(q,u),dot(q,f)),rad); }
// keep the nearest of two (distance, material) pairs, blending the distance smoothly
vec2 srBlend(vec2 a, vec2 b, float k){ float d=smin(a.x,b.x,k); return vec2(d, a.x<b.x?a.y:b.y); }

// returns vec2(distance, material)
vec2 sdRig(vec3 p, int rig){
  int b=rig*20;
  vec3 pel=rj(b,0);
  float bnd=length(p-pel)-1.45;
  if(bnd>.3) return vec2(bnd,0.);
  float build = .9+.25*uRigLook[rig].w;
  // ---- body frame ----
  vec3 up=normalize(rj(b,2)-pel);
  vec3 rt=rj(b,8)-rj(b,5); rt=normalize(rt-up*dot(rt,up));
  vec3 fw=cross(rt,up);
  // ---- trousers: hips + legs ----
  vec2 pants=vec2(srEllF(p-pel+up*.02,rt,up,fw,vec3(.17,.13,.12)*build),RIG_PANTS);
  vec2 shoes=vec2(1e5,RIG_SHOE);
  for(int s=0;s<2;s++){
    int h=11+s*3;
    vec3 hp=rj(b,h), kn=rj(b,h+1), an=rj(b,h+2), to=rj(b,17+s);
    float leg=min(sdCapT(p,hp,kn,.085*build,.058), sdCapT(p,kn,an,.056,.042));
    // cloth: soft folds that bunch behind the knee and at the ankle
    vec3 kd=normalize(an-kn);
    float fold=.004*(noise3(vec3(dot(p-kn,kd)*18.,dot(p,rt)*6.,dot(p,fw)*6.))-.5)*smoothstep(.22,0.,length(p-kn));   // soft bunching behind the knee
    pants=srBlend(pants,vec2(leg+fold,RIG_PANTS),.04);
    // shoe: rounded toe box plus a flat sole
    vec3 sd=normalize(vec3(to.x-an.x,0.,to.z-an.z)+1e-4);
    float shoe=sdCapT(p,an+vec3(0,-.03,0)-sd*.03,to+vec3(0,-.005,0),.05,.04);
    shoes.x=min(shoes.x,shoe);
  }
  // ---- shirt: chest, belly, shoulders, upper arms ----
  vec3 ch=rj(b,2);
  float torso=srEllF(p-ch+up*.06,rt,up,fw,vec3(.19,.2,.12)*build);
  torso=smin(torso,srEllF(p-rj(b,1),rt,up,fw,vec3(.16,.16,.115)*build),.06);
  torso=smin(torso,sdCap(p,rj(b,5),rj(b,8),.065*build),.07);
  torso+= .0015*(noise3(p*vec3(9.,4.,9.))-.5);   // loose fabric, low frequency so it reads as cloth not stripes
  vec2 shirt=vec2(torso,RIG_SHIRT);
  vec2 skin=vec2(1e5,RIG_SKIN);
  for(int s=0;s<2;s++){
    int sh=5+s*3;
    vec3 a=rj(b,sh), e=rj(b,sh+1), w=rj(b,sh+2);
    float upper=sdCapT(p,a,e,.06*build,.05);
    float sleeve=sdCapT(p,a,mix(a,e,.85),.068*build,.058);
    shirt=srBlend(shirt,vec2(min(sleeve,upper),RIG_SHIRT),.035);
    float fore=sdCapT(p,e,w,.045,.034);
    // hand: palm + four fingers + thumb, curled a little
    vec3 dir=normalize(w-e);
    vec3 side=normalize(cross(dir,up)+1e-4)*(s==0?1.:-1.);
    vec3 palmC=w+dir*.045;
    vec3 nrm=cross(dir,side);
    float palm=srEllF(p-palmC,side,dir,nrm,vec3(.038,.045,.016));
    float hand=palm;
    for(int f=0;f<4;f++){
      float off=(float(f)-1.5)*.018;
      vec3 f0=palmC+dir*.035+side*off;
      vec3 f1=f0+dir*(.04-abs(off)*.4)+nrm*.012;
      hand=smin(hand,sdCapT(p,f0,f1,.0095,.0075),.008);
    }
    hand=smin(hand,sdCapT(p,palmC+side*.03-dir*.01,palmC+side*.055+dir*.03+nrm*.015,.011,.008),.01);
    skin=srBlend(skin,vec2(smin(fore,hand,.02),RIG_SKIN),.02);
  }
  // ---- neck + head with face ----
  vec3 hc=rj(b,4), nose=rj(b,19), nk=rj(b,3);
  vec3 hu=normalize(hc-nk);
  vec3 hf=nose-hc; hf=normalize(hf-hu*dot(hf,hu));
  vec3 hr=cross(hu,hf);
  vec3 q=p-hc;
  vec3 lq=vec3(dot(q,hr),dot(q,hu),dot(q,hf));          // head-local coordinates
  float neck=sdCapT(p,ch+up*.12,hc-hu*.06,.055,.048);
  float head=sdEllipsoid(lq-vec3(0,.01,0),vec3(.092,.115,.102));
  head=smin(head,sdEllipsoid(lq-vec3(0,-.06,.035),vec3(.07,.06,.065)),.04);        // jaw
  head=smin(head,sdEllipsoid(lq-vec3(0,.035,.07),vec3(.075,.03,.03)),.02);         // brow ridge
  vec3 aq=vec3(abs(lq.x),lq.yz);
  head=smin(head,sdEllipsoid(aq-vec3(.045,-.025,.085),vec3(.025,.02,.015)),.02);   // cheeks
  head=smin(head,sdCapT(lq,vec3(0,.015,.095),vec3(0,-.03,.118),.011,.016),.012);  // nose
  head=smin(head,sdEllipsoid(aq-vec3(.094,0.,-.005),vec3(.012,.03,.02)),.01);      // ears
  float eyeSock=sdEllipsoid(aq-vec3(.034,.018,.088),vec3(.022,.014,.014));
  head=max(head,-eyeSock+.002);                                                     // sockets
  float mouth=sdEllipsoid(lq-vec3(0,-.058,.092),vec3(.022,.006,.012));
  vec2 face=vec2(smin(head,neck,.03),RIG_SKIN);
  float lips=sdEllipsoid(lq-vec3(0,-.056,.095),vec3(.021,.009,.008));
  face.x=max(face.x,-mouth);
  if(lips<face.x+.002) face.y=RIG_LIPS;
  skin=srBlend(skin,face,.02);
  // eyes (separate so they stay crisp); iris looks along the face direction
  vec3 eq=aq-vec3(.034,.018,.083);
  float eye=length(eq)-.016;
  vec2 eyes=vec2(eye, eq.z>.009 ? RIG_IRIS : RIG_EYE);
  // hair: a shell over the top and back of the head with strand grooves
  vec3 hq=lq*vec3(1.,1.,1.);
  float hair=sdEllipsoid(hq-vec3(0,.025,-.01),vec3(.1,.123,.112));
  hair=max(hair, -(lq.y-.02+max(lq.z,0.)*.9-max(-lq.z,0.)*.6));
  float strands=noise3(vec3(atan(lq.x,lq.z)*14.,lq.y*6.,0.))*.006+.002*sin(atan(lq.x,lq.z)*60.);
  vec2 hairv=vec2(hair-strands,RIG_HAIR);
  // ---- assemble ----
  vec2 res=pants;
  res=srBlend(res,shirt,.05);
  res=srBlend(res,skin,.025);
  if(shoes.x<res.x) res=shoes;
  if(hairv.x<res.x) res=hairv;
  if(eyes.x<res.x) res=eyes;
  return res;
}
// nearest of all active rigs: vec3(distance, material, rig index)
vec3 sdRigs(vec3 p){
  vec3 r=vec3(1e5,0,0);
  for(int i=0;i<2;i++){ if(i>=uRigN) break; vec2 d=sdRig(p,i); if(d.x<r.x) r=vec3(d,float(i)); }
  return r;
}
// albedo + roughness + subsurface for rig materials
SrMat srRigMat(float m, int rig, vec3 p){
  vec4 lk=uRigLook[rig];
  vec3 skinC=mix(vec3(.95,.72,.58),vec3(.32,.19,.12),lk.x);
  if(m<RIG_SKIN+.5){ SrMat s=srMat(skinC*(.92+.08*noise3(p*40.)),.5,0.); s.sss=.9; return s; }
  if(m<RIG_SHIRT+.5){ vec3 c=.5+.5*cos(TAU*(lk.y+vec3(0,.33,.67))); return srMat(c*.6+.05,.8,0.); }
  if(m<RIG_PANTS+.5) return srMat(mix(vec3(.08,.1,.18),vec3(.3,.27,.22),lk.y>.5?1.:0.)*(.9+.2*noise3(p*90.)),.85,0.);
  if(m<RIG_HAIR+.5) return srMat(mix(vec3(.25,.14,.06),vec3(.03,.025,.02),lk.z),.45,0.);
  if(m<RIG_EYE+.5) return srMat(vec3(.9),.15,0.);
  if(m<RIG_IRIS+.5) return srMat(vec3(.05,.12,.2),.1,0.);
  if(m<RIG_SHOE+.5) return srMat(vec3(.05),.35,0.);
  SrMat s=srMat(skinC*vec3(1.,.6,.6),.4,0.); s.sss=.7; return s;
}
