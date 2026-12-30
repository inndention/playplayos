#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""PlayPlay Studio scene renderer: raymarched GLSL worlds with looks, motion, fluids and meshes.

Passes per frame
  1. scene   world GLSL (core or legacy common + world + main) -> HDR colour, G-buffer (view z, id, normal), depth
  2. meshes  optional tessellated triangle meshes, depth-tested against the raymarched scene
  3. dof     optional thin-lens depth of field with bokeh (post/dof.glsl)
  4. sprite  optional flat "sprite" style: Kuwahara flattening, cel bands, ink lines (post/sprite.glsl)
  5. grade   exposure, white balance, bloom, tone map, mood grade (post/grade.glsl, sr/mood.py)
  6. finish  letterbox, shake, grain, vignette, flash/fade, phase split ... (post/finish.glsl)
  7. nes     optional NES picture rules on the CPU (sr/looks.py)

Shot dicts are the same as the older music-video shot lists (world, t, p, seed, var, v, env, ons, low, hi, beat, sec,
time) plus optional: cam, rigs, rig_look, blobs, fluid, tex, k, meshes, light. A shot's 'look' (or the look
passed to frame()) picks the passes. Old shots with only 'post' render the way they did, through grade+finish.

Use:
  playplay-studio scene still WORLD [out.png] [--look '{"style":"sprite"}']
  playplay-studio scene render shotlist.json out.mp4 [--start F --end F] [--legacy-common path/common.glsl]
"""
import os, sys, json, math, time, re, subprocess
import numpy as np
import moderngl
from . import mood as moodlib, looks, mesh as meshlib

PKG = os.path.dirname(os.path.abspath(__file__))
SH = os.path.join(PKG, 'glsl')
VS = '#version 330\nin vec2 p; void main(){ gl_Position=vec4(p,0,1); }'
NEAR, FAR = .05, 4000.

FINISH_DEFAULTS = dict(uFlash=0., uFade=0., uGrain=.035, uCA=1., uStatic=0., uFlashCol=(1, 1, 1), uShake=(0., 0.),
                       uShakeRot=0., uTunnel=0., uZoomBlur=0., uHeat=0., uBlur=0., uVignette=.55, uPhaseSplit=0.)
LEGACY_GRADE = ('uExposure', 'uTint', 'uLift', 'uSat')


def _read(path):
    with open(path) as f: return f.read()


def preprocess(src, search, seen=None):
    """#include "lib/x.glsl" (include-once), searched in the given folders."""
    seen = set() if seen is None else seen
    def rep(m):
        name = m.group(1)
        for d in search:
            p = os.path.join(d, name)
            if os.path.exists(p):
                rp = os.path.realpath(p)
                if rp in seen: return '// (already included) ' + name
                seen.add(rp)
                return f'// ---- {name} ----\n' + preprocess(_read(p), search, seen)
        raise FileNotFoundError(f'#include "{name}" not found in {search}')
    return re.sub(r'^[ \t]*#include\s+"([^"]+)"', rep, src, flags=re.M)


class Renderer:
    def __init__(self, width=1280, height=720, out_w=None, out_h=None, scale=1.0, legacy_common=None, world_dirs=()):
        try:
            self.ctx = moderngl.create_standalone_context(require=450)
        except Exception:
            self.ctx = moderngl.create_standalone_context()
        s = scale
        self.sw, self.sh = int(width * s) // 2 * 2, int(height * s) // 2 * 2
        self.ow, self.oh = int((out_w or width) * s) // 2 * 2, int((out_h or height) * s) // 2 * 2
        self.legacy_common = legacy_common
        self.world_dirs = [os.path.abspath(d) for d in world_dirs] + [os.path.join(PKG, 'demo'), SH]
        c = self.ctx
        self.vbo = c.buffer(np.array([-1, -1, 3, -1, -1, 3], 'f4').tobytes())
        # scene targets
        self.col = c.texture((self.sw, self.sh), 4, dtype='f2'); self._mip(self.col)
        self.gbuf = c.texture((self.sw, self.sh), 4, dtype='f4'); self.gbuf.filter = (moderngl.NEAREST, moderngl.NEAREST)
        self.depth = c.depth_texture((self.sw, self.sh))
        self.fbo = c.framebuffer([self.col, self.gbuf], self.depth)
        # ping-pong HDR targets for dof / sprite
        self.tA = c.texture((self.sw, self.sh), 4, dtype='f2'); self._mip(self.tA)
        self.tB = c.texture((self.sw, self.sh), 4, dtype='f2'); self._mip(self.tB)
        self.fA = c.framebuffer([self.tA]); self.fB = c.framebuffer([self.tB])
        self.tC = c.texture((self.sw, self.sh), 4, dtype='f2'); self._mip(self.tC); self.fC = c.framebuffer([self.tC])
        self.otex = c.texture((self.ow, self.oh), 3); self.ofbo = c.framebuffer([self.otex])
        self.post = {}
        for name in ('dof', 'sprite', 'grade', 'finish'):
            prog = c.program(vertex_shader=VS, fragment_shader=_read(os.path.join(SH, 'post', name + '.glsl')))
            self.post[name] = (prog, c.simple_vertex_array(prog, self.vbo, 'p'))
        self.worlds = {}; self.texcache = {}
        self.dummy = c.texture((1, 1), 4, np.array([128, 128, 128, 255], 'u1').tobytes())
        self.fluid_tex = None
        self.mesh_prog = None; self.mesh_vaos = {}
        self.autograde = moodlib.AutoGrade()
        self.focus_state = None

    @staticmethod
    def _mip(t):
        t.filter = (moderngl.LINEAR_MIPMAP_LINEAR, moderngl.LINEAR); t.repeat_x = t.repeat_y = False

    # ---------- programs ----------
    def world_path(self, name):
        if os.path.isfile(name): return os.path.abspath(name)
        for d in self.world_dirs:
            for cand in (f'world_{name}.glsl', name, name + '.glsl'):
                p = os.path.join(d, cand)
                if os.path.isfile(p): return p
        raise FileNotFoundError(f'world {name!r} not found in {self.world_dirs}')

    def world(self, name):
        if name not in self.worlds:
            wp = self.world_path(name)
            search = [os.path.dirname(wp), SH]
            prelude = _read(self.legacy_common) if self.legacy_common else _read(os.path.join(SH, 'core.glsl'))
            src = ('#version 330\n' + prelude + '\n' + preprocess('#include "lib/sr.glsl"', [SH]) + '\n#line 1 1\n'
                   + preprocess(_read(wp), search) + '\n' + _read(os.path.join(SH, 'main.glsl')))
            try:
                prog = self.ctx.program(vertex_shader=VS, fragment_shader=src)
            except Exception as e:
                dump = f'/tmp/sr_failed_{os.path.basename(wp)}'
                open(dump, 'w').write(src)
                raise RuntimeError(f'compile failed for {wp} (full source in {dump}):\n{e}')
            self.worlds[name] = (prog, self.ctx.simple_vertex_array(prog, self.vbo, 'p'))
        return self.worlds[name]

    def texture(self, path):
        if path not in self.texcache:
            from PIL import Image
            im = Image.open(path).convert('RGBA')
            t = self.ctx.texture(im.size, 4, im.tobytes())
            t.build_mipmaps(); t.filter = (moderngl.LINEAR_MIPMAP_LINEAR, moderngl.LINEAR); t.anisotropy = 8.
            self.texcache[path] = t
        return self.texcache[path]

    # ---------- uniforms ----------
    @staticmethod
    def _set(prog, vals):
        for k, v in vals.items():
            if k not in prog: continue
            u = prog[k]
            if isinstance(v, np.ndarray):
                u.write(v.astype('f4').tobytes())
            elif isinstance(v, (list, tuple)):
                u.value = tuple(float(x) for x in v)
            else:
                u.value = v

    def camera_matrices(self, cam):
        ro = np.array(cam['pos'], float); ta = np.array(cam['target'], float)
        roll = cam.get('roll', 0.); fov = cam.get('fov', 45.)
        view = meshlib.look_at(ro, ta, (math.sin(roll), math.cos(roll), 0))
        f = 1 / math.tan(math.radians(fov) / 2)
        a = self.sw / self.sh
        proj = np.zeros((4, 4), np.float32)   # matches main.glsl: uv in [-.5,.5] vertically, focal f
        proj[0, 0] = 2 * f / a; proj[1, 1] = 2 * f
        proj[2, 2] = (FAR + NEAR) / (NEAR - FAR); proj[2, 3] = 2 * FAR * NEAR / (NEAR - FAR); proj[3, 2] = -1
        return view, proj, ro, (ta - ro) / np.linalg.norm(ta - ro)

    def scene_uniforms(self, shot):
        vals = dict(R=(self.sw, self.sh), iTime=shot.get('time', 0.), uT=shot.get('t', 0.), uDur=shot.get('dur', 1.),
                    uP=shot.get('p', .5), uSeed=shot.get('seed', .5), uVar=int(shot.get('var', 0)),
                    uV=tuple(shot.get('v', [.5, .5, .5, .5])), uEnv=shot.get('env', .5), uOns=shot.get('ons', 0.),
                    uLow=shot.get('low', 0.), uHi=shot.get('hi', 0.), uBeat=shot.get('beat', 0.), uSec=shot.get('sec', .5),
                    uNear=NEAR, uFar=FAR, uK=tuple(shot.get('k', [0, 0, 0, 0])))
        cam = shot.get('cam')
        if cam:
            vals.update(uCamPos=tuple(cam['pos']), uCamTarget=tuple(cam['target']), uFov=float(cam.get('fov', 45.)),
                        uRoll=float(cam.get('roll', 0.)))
        rigs = shot.get('rigs') or []
        J = np.zeros((40, 3), np.float32)
        for i, r in enumerate(rigs[:2]): J[i * 20:(i + 1) * 20] = np.asarray(r, np.float32).reshape(20, 3)
        vals.update(uJ=J, uRigN=len(rigs[:2]))
        lk = np.array((shot.get('rig_look') or [[.2, .6, .8, .5], [.6, .1, .3, .5]]) + [[.5] * 4] * 2, np.float32)[:2]
        vals['uRigLook'] = lk
        blobs = np.asarray(shot.get('blobs', np.zeros((0, 4))), np.float32).reshape(-1, 4)[:64]
        B = np.zeros((64, 4), np.float32); B[:len(blobs)] = blobs
        vals.update(uBlob=B, uBlobN=len(blobs))
        return vals

    def bind_textures(self, prog, shot):
        tex = shot.get('tex', {})
        on = [0., 0., 0., 0.]
        for i in range(4):
            name = f'uTex{i}'
            t = self.texture(tex[name]) if name in tex else self.dummy
            if name in tex: on[i] = 1.
            t.use(1 + i)
            if name in prog: prog[name].value = 1 + i
        if 'uTexOn' in prog: prog['uTexOn'].value = tuple(on)
        f = shot.get('fluid')
        if f is not None:
            f = np.ascontiguousarray(f, np.float32)
            if self.fluid_tex is None or self.fluid_tex.size != (f.shape[1], f.shape[0]):
                self.fluid_tex = self.ctx.texture((f.shape[1], f.shape[0]), 4, dtype='f4')
                self.fluid_tex.repeat_x = self.fluid_tex.repeat_y = False
            self.fluid_tex.write(f.tobytes()); self.fluid_tex.use(5)
        else:
            self.dummy.use(5)
        if 'uFluid' in prog: prog['uFluid'].value = 5
        if 'uFluidOn' in prog: prog['uFluidOn'].value = 1. if f is not None else 0.

    # ---------- meshes ----------
    def _mesh_program(self):
        if self.mesh_prog is None:
            r = lambda n: _read(os.path.join(SH, 'mesh', n))
            self.mesh_prog = self.ctx.program(vertex_shader=r('mesh.vert'), tess_control_shader=r('mesh.tesc'),
                                              tess_evaluation_shader=r('mesh.tese'), geometry_shader=r('mesh.geom'),
                                              fragment_shader=r('mesh.frag'))
        return self.mesh_prog

    def draw_meshes(self, shot):
        prog = self._mesh_program()
        view, proj, ro, fwd = self.camera_matrices(shot['cam'])
        light = shot.get('light', {})
        self.ctx.enable(moderngl.DEPTH_TEST)
        for i, m in enumerate(shot['meshes']):
            key = id(m['mesh'])
            if key not in self.mesh_vaos:
                mm = m['mesh']
                vb = self.ctx.buffer(mm.interleaved().tobytes()); ib = self.ctx.buffer(mm.idx.astype('i4').tobytes())
                self.mesh_vaos[key] = self.ctx.vertex_array(prog, [(vb, '3f 3f 2f', 'inPos', 'inNrm', 'inUV')], ib)
            tex = m.get('tex', {}); on = [0.] * 4
            for k in range(3):
                name = f'uTex{k}'
                (self.texture(tex[name]) if name in tex else self.dummy).use(1 + k)
                if name in tex: on[k] = 1.
                if name in prog: prog[name].value = 1 + k
            tess = m.get('tess', {})
            self._set(prog, dict(uModel=np.asarray(m.get('model', np.eye(4)), np.float32).T.copy(), uView=view.T.copy(),
                                 uProj=proj.T.copy(), uCamPos=tuple(ro), uCamFwd=tuple(fwd), uTexOn=tuple(on),
                                 uTessMax=float(tess.get('max', 32)), uTessNear=float(tess.get('near', 1.5)),
                                 uTessFar=float(tess.get('far', 25.)), uDisp=float(tess.get('disp', .15)),
                                 uPhong=float(tess.get('phong', .75)), uHasHeight=on[2],
                                 uUVScale=float(m.get('uv_scale', 1.)), uDetailScale=float(m.get('detail_scale', 8.)),
                                 uDetailNear=float(m.get('detail_near', 1.)), uDetailFar=float(m.get('detail_far', 4.)),
                                 uBump=float(m.get('bump', 1.)), uWire=float(m.get('wire', 0.)), uId=float(m.get('id', 50 + i)),
                                 uAlbedo=tuple(m.get('albedo', (1, 1, 1))), uRough=float(m.get('rough', .7)),
                                 uMetal=float(m.get('metal', 0.)),
                                 uSunDir=tuple(np.array(light.get('sun', (.5, .7, .3))) / np.linalg.norm(light.get('sun', (.5, .7, .3)))),
                                 uSunCol=tuple(light.get('sun_col', (3., 2.8, 2.5))), uSkyCol=tuple(light.get('sky', (.35, .45, .6)))))
            self.ctx.patch_vertices = 3
            self.mesh_vaos[key].render(moderngl.PATCHES)
        self.ctx.disable(moderngl.DEPTH_TEST)

    # ---------- frame ----------
    def _pass(self, name, fbo, vals, textures):
        prog, vao = self.post[name]
        for unit, (uname, t) in enumerate(textures.items()):
            t.use(unit)
            if uname in prog: prog[uname].value = unit
        self._set(prog, vals)
        fbo.use(); vao.render()

    def read_depth_at(self, x, y):
        """view-space z (metres) at a scene pixel (x right, y up from bottom)."""
        x = int(min(max(x, 0), self.sw - 1)); y = int(min(max(y, 0), self.sh - 1))
        d = np.frombuffer(self.fbo.read(viewport=(x, y, 1, 1), components=4, attachment=1, dtype='f4'), 'f4')
        return float(d[0])

    def frame_stats(self, tex, level=4):
        lv = min(level, int(math.log2(min(self.sw, self.sh))) - 1)
        w, h = max(1, self.sw >> lv), max(1, self.sh >> lv)
        a = np.frombuffer(tex.read(level=lv, alignment=1), 'f2').astype(np.float32).reshape(h, w, 4)[..., :3]
        lum = a @ np.array([.2126, .7152, .0722], np.float32)
        return dict(mean_log_lum=float(np.log(lum + 1e-4).mean()), mean_rgb=tuple(a.reshape(-1, 3).mean(0)))

    def frame(self, shot, look=None, post=None, want_alpha=False, dt=1 / 30):
        look = dict(look or shot.get('look') or {})
        post = dict(post or shot.get('post') or {})
        c = self.ctx
        self.ctx.disable(moderngl.DEPTH_TEST)
        # 1 scene
        prog, vao = self.world(shot['world'])
        self._set(prog, self.scene_uniforms(shot))
        self.bind_textures(prog, shot)
        self.fbo.use()
        self.fbo.clear(0, 0, 0, 1, depth=1.)
        self.gbuf_clear()
        c.enable(moderngl.DEPTH_TEST); c.depth_func = '1'      # always: the world writes gl_FragDepth
        vao.render()
        c.depth_func = '<'; c.disable(moderngl.DEPTH_TEST)
        # 2 meshes
        if shot.get('meshes'):
            self.fbo.use(); self.draw_meshes(shot)
        return self.post_chain(shot, look, post, want_alpha, dt)

    def frame_from_image(self, rgb, look=None, post=None, time_s=0., dt=1 / 30, audio=None):
        """Run the look passes (grade, mood, auto grade, sprite, NES, finish) on existing footage.
        rgb: HxWx3 uint8 (any size; scaled to the renderer size). No depth, so depth of field is skipped and
        sprite ink lines come from colour edges only."""
        from PIL import Image
        if rgb.shape[1] != self.sw or rgb.shape[0] != self.sh:
            rgb = np.asarray(Image.fromarray(rgb).resize((self.sw, self.sh), Image.LANCZOS))
        y = np.clip((rgb.astype(np.float32) / 255.) ** 2.2, 0, .985)
        # exact inverse of the grade's ACES curve, so neutral settings give back the same picture
        a_, b_, c_, d_, e_ = 2.51, .03, 2.43, .59, .14
        A = y * c_ - a_; B = y * d_ - b_; C = y * e_
        lin = (-B - np.sqrt(np.maximum(B * B - 4 * A * C, 0))) / (2 * A)
        a = np.concatenate([lin, np.ones(lin.shape[:2] + (1,), np.float32)], -1)[::-1]
        self.col.write(np.ascontiguousarray(a).astype('f2').tobytes())
        self.gbuf.write(self._gclear())
        look = dict(look or {}); look.pop('dof', None)
        shot = dict(time=time_s, **(audio or {}))
        return self.post_chain(shot, look, post or {}, False, dt)

    def post_chain(self, shot, look, post, want_alpha=False, dt=1 / 30):
        cur = self.col
        cur.build_mipmaps()   # a mipmapped texture without its levels samples as black
        # 3 depth of field
        dof = look.get('dof')
        if dof:
            focus = dof.get('focus', 'auto')
            if isinstance(focus, dict) and 'point' in focus:      # focus on a world point (e.g. a rig's head joint)
                cam = shot['cam']; ro = np.array(cam['pos'], float); fwd = np.array(cam['target'], float) - ro
                focus = float(np.dot(np.array(focus['point'], float) - ro, fwd / np.linalg.norm(fwd)))
            if focus == 'auto' or isinstance(focus, (list, tuple)):
                fx, fy = (.5, .5) if focus == 'auto' else focus
                target = self.read_depth_at(fx * self.sw, fy * self.sh)
                target = min(target, 1000.)
                if self.focus_state is None or not dof.get('smooth', True): self.focus_state = target
                self.focus_state += (target - self.focus_state) * (1 - math.exp(-dt * dof.get('speed', 4.)))
                focus = self.focus_state
            self._pass('dof', self.fA, dict(R=(self.sw, self.sh), uFocus=float(focus), uFocal=float(dof.get('focal', 50.)),
                                            uFstop=float(dof.get('fstop', 2.)), uSensor=float(dof.get('sensor', 36.)),
                                            uMaxCoc=float(dof.get('max_px', 24.)) * self.sw / 1920.,
                                            uBokeh=1. if dof.get('bokeh', 'circle') == 'hex' else 0.,
                                            uHighlight=float(dof.get('highlight', 2.)), uCatEye=float(dof.get('cat_eye', 0.))),
                       dict(uCol=cur, uG=self.gbuf))
            cur = self.tA
        # 4 sprite style
        style = look.get('style', 'film')
        if style == 'sprite':
            sp = look.get('sprite', {})
            dst, fdst = (self.tB, self.fB) if cur is self.tA else (self.tA, self.fA)
            self._pass('sprite', fdst, dict(R=(self.sw, self.sh), uRadius=float(sp.get('radius', 3)), uBands=float(sp.get('bands', 4)),
                                            uInk=float(sp.get('ink', 1.)), uInkWidth=float(sp.get('ink_width', 1.5)) * self.sw / 1920.,
                                            uSatBoost=float(sp.get('sat', 1.15)), uShadowHue=float(sp.get('shadow_hue', .6)),
                                            uInkCol=tuple(sp.get('ink_col', (.02, .02, .03)))),
                       dict(uCol=cur, uG=self.gbuf))
            cur = dst
        # 5 grade (mood or auto), with legacy shot-list post values folded in
        cur.build_mipmaps()
        g = look.get('grade')
        if isinstance(g, dict) and g.get('auto'):
            p = self.autograde.update(self.frame_stats(cur), audio=dict(env=shot.get('env', .5), hi=shot.get('hi', .3),
                                      low=shot.get('low', .3)) if g.get('audio', True) else None, mood=g.get('mood'), dt=dt)
            p = moodlib.scale(p, g.get('intensity', 1.))
        else:
            cfg = isinstance(g, dict) and bool({'mood', 'intensity'} & set(g))   # {'mood': ..., 'intensity': ...}
            spec = g.get('mood') if cfg else g                                    # else a mood name, blend or circle point
            p = moodlib.grade(spec, g.get('intensity', 1.) if cfg else 1.)
        gv = moodlib.uniforms(p)
        gv.update(R=(self.sw, self.sh), uTint=tuple(post.get('uTint', (1, 1, 1))), uLiftL=tuple(post.get('uLift', (0, 0, 0))),
                  uSatL=float(post.get('uSat', 1.)))
        gv['uExposure'] *= float(post.get('uExposure', 1.))
        if style == 'sprite': gv['uBloom'] *= .4
        self._pass('grade', self.fC, gv, dict(uCol=cur))
        # 6 finish
        fv = dict(FINISH_DEFAULTS); fv.update(uVignette=p.get('vignette', .55), uGrain=p.get('grain', .035))
        if style in ('sprite', 'nes', 'clean'): fv.update(uGrain=0., uCA=0., uVignette=0.)
        fv.update({k: v for k, v in post.items() if k not in LEGACY_GRADE})
        fv.update(look.get('finish', {}))
        fv.update(R=(self.ow, self.oh), S=(self.sw, self.sh), uTime=shot.get('time', 0.))
        self.tC.build_mipmaps()
        self._pass('finish', self.ofbo, fv, dict(tex=self.tC))
        rgb = np.frombuffer(self.ofbo.read(components=3), np.uint8).reshape(self.oh, self.ow, 3)[::-1].copy()
        if style == 'nes':
            ns = look.get('nes', {})
            rgb = looks.nes(rgb, width=ns.get('width', 256), dither=ns.get('dither', .45), scanlines=ns.get('scanlines', .1),
                            colours_on_screen=ns.get('colours', 12))
        if want_alpha:
            g = np.frombuffer(self.gbuf.read(), 'f4').reshape(self.sh, self.sw, 4)[::-1, :, 0]
            alpha = (g < FAR * .99).astype(np.uint8) * 255
            return rgb, alpha
        return rgb

    def gbuf_clear(self):
        # colour attachment 1 must read "nothing here" (far depth) where the world does not set gDepth
        # moderngl clears all colour attachments to the same value; give the G-buffer far depth with a write
        self.gbuf.write(self._gclear())

    def _gclear(self):
        if not hasattr(self, '_gc'):
            a = np.zeros((self.sh, self.sw, 4), np.float32); a[..., 0] = FAR
            self._gc = a.tobytes()
        return self._gc


class VideoOut:
    """Pipe frames to ffmpeg. Optional audio track muxed at the end."""
    def __init__(self, path, w, h, fps=30, crf=16, audio=None):
        self.path = path; self.audio = audio
        tmp = path if not audio else path + '.noaudio.mp4'
        self.tmp = tmp
        self.p = subprocess.Popen(['ffmpeg', '-v', 'error', '-y', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-s', f'{w}x{h}',
                                   '-r', str(fps), '-i', '-', '-c:v', 'libx264', '-preset', 'medium', '-crf', str(crf),
                                   '-pix_fmt', 'yuv420p', '-movflags', '+faststart', tmp], stdin=subprocess.PIPE)

    def write(self, rgb): self.p.stdin.write(np.ascontiguousarray(rgb).tobytes())

    def close(self):
        self.p.stdin.close(); self.p.wait()
        if self.audio:
            subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', self.tmp, '-i', self.audio, '-map', '0:v', '-map', '1:a?',
                            '-c:v', 'copy', '-c:a', 'aac', '-b:a', '256k', '-shortest', self.path], check=True)
            os.remove(self.tmp)


def _arg(name, default):
    if name in sys.argv:
        i = sys.argv.index(name); return type(default)(sys.argv[i + 1]) if not isinstance(default, dict) else json.loads(sys.argv[i + 1])
    return default


def main():
    mode = sys.argv[1]
    legacy = _arg('--legacy-common', '') or None
    dirs = [d for d in _arg('--world-dir', '').split(',') if d]
    if mode == 'still':
        world = sys.argv[2]
        out = sys.argv[3] if len(sys.argv) > 3 and not sys.argv[3].startswith('--') else f'/tmp/{os.path.basename(world)}.png'
        r = Renderer(_arg('--w', 1280), _arg('--h', 720), legacy_common=legacy, world_dirs=dirs, scale=_arg('--scale', 1.))
        shot = dict(world=world, var=_arg('--var', 0), seed=.5, p=_arg('--p', .5), t=1.5, dur=3., time=_arg('--time', 10.))
        shot.update(_arg('--shot', {}))
        look = _arg('--look', {})
        r.frame(shot, look)
        t0 = time.time(); rgb = r.frame(shot, look); dt = time.time() - t0
        from PIL import Image
        Image.fromarray(rgb).save(out); print(out, f'{dt * 1000:.0f} ms/frame')
    elif mode == 'full':
        sl = json.load(open(sys.argv[2])); out = sys.argv[3]
        fps = sl['fps']; frames = sl['frames']
        a, b = _arg('--start', 0), _arg('--end', len(frames))
        r = Renderer(_arg('--w', 1920), _arg('--h', 804), _arg('--ow', 1920), _arg('--oh', 1080), legacy_common=legacy,
                     world_dirs=dirs, scale=_arg('--scale', 1.))
        look = _arg('--look', {})
        v = VideoOut(out, r.ow, r.oh, fps)
        t0 = time.time()
        for i in range(a, b):
            fr = frames[i]
            v.write(r.frame(fr['shot'], fr.get('look') or look, fr.get('post'), dt=1 / fps))
            if (i - a) % 150 == 0: print(f'frame {i}/{b} {(time.time() - t0) / (i - a + 1):.3f}s/f', flush=True)
        v.close(); print('done', out)


if __name__ == '__main__':
    main()
