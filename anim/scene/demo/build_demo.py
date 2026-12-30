#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Render the feature test clips.

  playplay-studio scene demo [clip ...] [--out DIR] [--scale .5] [--frames N] [--fps 24]
Writes to DIR (./scene-demo when left out); the test textures are painted there first.
Clips: surfaces mesh characters ragdoll fluids phasing looks audio reel
"""
import os, sys, math, json, time, subprocess
import numpy as np
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(HERE)))
sys.path.insert(0, HERE)
from scene.render import Renderer, VideoOut
from scene.motion import Animator, line_path, circle_path
from scene.ragdoll import Ragdoll
from scene.fluid import Smoke2D, Particles
from scene import mesh as M, mood
import make_assets

A = ''     # set in main(): DIR/assets/
OUT = ''   # set in main(): DIR
W, H = 960, 540
FPS = 24
FONT = ImageFont.truetype('/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf', 26)
FONT_S = ImageFont.truetype('/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf', 20)


def arg(name, default):
    if name in sys.argv:
        i = sys.argv.index(name); return type(default)(sys.argv[i + 1])
    return default


def label(rgb, title, sub=''):
    im = Image.fromarray(rgb); d = ImageDraw.Draw(im)
    s = im.width / 960
    f = FONT.font_variant(size=int(26 * s)); fs = FONT_S.font_variant(size=int(20 * s))
    for (x, y, t, ft) in ((int(20 * s), int(16 * s), title, f), (int(20 * s), im.height - int(40 * s), sub, fs)):
        if not t: continue
        d.text((x + 2, y + 2), t, font=ft, fill=(0, 0, 0)); d.text((x, y), t, font=ft, fill=(255, 255, 255))
    return np.asarray(im)


class Clip:
    def __init__(self, name, seconds, r):
        self.name, self.r = name, r
        self.n = min(int(seconds * FPS), arg('--frames', 10 ** 6))
        self.out = os.path.join(OUT, f'{name}.mp4')
        self.v = VideoOut(self.out, r.ow, r.oh, FPS)
        self.t0 = time.time()

    def put(self, rgb, title, sub=''):
        self.v.write(label(rgb, title, sub))

    def done(self):
        self.v.close(); print(f'{self.name}: {self.n} frames in {time.time() - self.t0:.0f}s -> {self.out}', flush=True)


TEX_STONE = dict(uTex0=A + 'stone_diffuse.png', uTex1=A + 'grain_detail.png', uTex2=A + 'stone_height.png')


def clip_surfaces(r):
    c = Clip('01_surfaces', 7, r)
    for i in range(c.n):
        t = i / FPS; u = t / 7
        d = 6. - 4.6 * (u * u * (3 - 2 * u))
        ang = .5 - .35 * u
        cam = dict(pos=(math.sin(ang) * d, 1.1 + .5 * (1 - u), math.cos(ang) * d), target=(0, 1.2, 0), fov=65)
        stage = 0 if t < 2 else 1 if t < 4.2 else 2
        k = [[0, 0, 0, 0], [0, 1, 0, 0], [1, 1, 1, 0]][stage]
        tex = dict(TEX_STONE) if stage else {}
        subs = ['Plain shape, procedural colour', 'Diffuse map + bump map (light-only relief)',
                'Close-up detail texture + SDF tessellation (real relief in the outline)']
        rgb = r.frame(dict(world='demo', var=0, cam=cam, k=k, tex=tex, time=t), dict(grade='neutral'))
        c.put(rgb, 'Surfaces', subs[stage])
    c.done()


def clip_mesh(r):
    c = Clip('02_mesh_tessellation', 6, r)
    rock = M.rock(1, .35)   # 80 triangles; the GPU splits them up close
    for i in range(c.n):
        t = i / FPS; u = t / 6
        d = 4. - 3.2 * (u * u * (3 - 2 * u)); a = .9 + u * .8
        tgt = np.array((1.9, 1.05, .2))
        cam = dict(pos=tuple(tgt + np.array((math.sin(a) * d, .4 + .3 * (1 - u), math.cos(a) * d))), target=tuple(tgt), fov=60)
        wire = .3 if t < 3.5 else max(0., .3 - (t - 3.5) * .3)
        m = dict(mesh=rock, model=M.translate(*tgt) @ M.rot_y(t * .3), tex=TEX_STONE, tess=dict(max=20, near=.8, far=6., disp=.14),
                 wire=wire, uv_scale=2., detail_scale=10., detail_near=.6, detail_far=2., bump=1.2, rough=.8)
        rgb = r.frame(dict(world='demo', var=0, cam=cam, k=[0, 0, 0, 0], meshes=[m], time=t, light=dict(sun=(.48, .72, .35), sun_col=(1.55, 1.42, 1.25), sky=(.2, .26, .36))),
                      dict(grade='neutral'))
        c.put(rgb, 'Mesh tessellation', '80-triangle rock: GPU tessellation + height displacement, denser as the camera nears'
              if wire > 0 else 'Same mesh shaded: diffuse map, bump from height, close-up detail texture')
    c.done()


def clip_characters(r):
    c = Clip('03_characters', 9, r)
    a = Animator(circle_path((0, 0), 2.2, 1.0))
    b = Animator(lambda t: (.0, 0., .0))
    speed = [1.0]
    def path_a(t):
        return circle_path((0, 0), 2.2, 1.)(t)
    # speed up along the circle: integrate an increasing speed so the gait blends walk -> run
    dist = [0.]
    def pa(t):
        return (2.2 * math.sin(dist[0] / 2.2), 2.2 * math.cos(dist[0] / 2.2), dist[0] / 2.2 + math.pi / 2)
    a.root_path = lambda t: pa(t)
    for i in range(c.n):
        t = i / FPS
        run = min(max((t - 2.5) / 2., 0), 1)
        v = 1.3 + 2.4 * run
        dist[0] += v / FPS
        wa = dict(walk=1 - run, run=run)
        wave = 1. if 1. < t < 3.6 else 0.
        dance = min(max((t - 4.2) / .8, 0), 1)
        wb = dict(idle=1 - dance, dance=dance, wave=wave)
        ja = a.update(t, 1 / FPS, wa); jb = b.update(t, 1 / FPS, wb)
        cam = dict(pos=(math.sin(t * .15) * 5.5, 2.2, math.cos(t * .15) * 5.5), target=(0, .9, 0), fov=62)
        rgb = r.frame(dict(world='demo', var=1, cam=cam, rigs=[ja, jb], rig_look=[[.25, .42, .85, .5], [.7, .05, .2, .35]], time=t),
                      dict(grade='joy'))
        sub = (f'Left: walk {1 - run:.0%} / run {run:.0%} on planted feet. ' if True else '') + \
              ('Right: waving' if wave else 'Right: idle -> dance' if dance < 1 else 'Right: dancing')
        c.put(rgb, 'Character animation', sub)
    c.done()


def clip_ragdoll(r):
    c = Clip('04_ragdoll', 6, r)
    a = Animator(line_path((0, -2.5), (0, 3.), 0, 4.2, ease=False))
    ball = np.array([4., 1.3, -.2]); bv = np.array([-9., 1.2, .2]); R = .15
    rd = None; prev = None; hit_t = None
    for i in range(c.n):
        t = i / FPS; dt = 1 / FPS
        bv[1] -= 9.81 * dt * .3; ball += bv * dt
        if ball[1] < R: ball[1] = R; bv[1] = abs(bv[1]) * .5
        if rd is None:
            j = a.update(t, dt, dict(walk=1.))
            if np.linalg.norm(ball - j[2]) < .35:
                rd = Ragdoll(j, prev, dt)
                for s in range(3): rd.add_box((0., .12 + s * .24, 2.2 + s * .45), (1.2, .12 + s * .24, .23))
                rd.impulse(j[2], bv * .55 + np.array([0, .6, 0]), .55)
                bv = -bv * .25 + np.array([0, 1.5, 0]); hit_t = t
            prev = j.copy()
        else:
            j = rd.step(dt)
        cam = dict(pos=(3.6, 1.6, .2 + t * .25), target=(0, .7, .6 + t * .2), fov=62)
        rgb = r.frame(dict(world='demo', var=2, cam=cam, rigs=[j], k=[*ball, R], time=t), dict(grade='tension', finish=dict(uShake=(0., .004 * max(0, 1 - (t - hit_t) * 3)) if hit_t else (0., 0.))))
        c.put(rgb, 'Ragdoll', 'Animated walk' if hit_t is None else 'Hit -> ragdoll: carries the walk momentum, falls on the steps')
    c.done()


def clip_fluids(r):
    c = Clip('05_fluids', 7, r)
    sm = Smoke2D(112, buoyancy=7., vorticity=2.6)
    rng = np.random.default_rng(3)
    # a falling column of water that pours into the glass bowl
    n = 64
    pos = np.stack([-.8 + rng.normal(size=n) * .04, 1.3 + np.arange(n) * .06 + rng.random(n) * .02, rng.normal(size=n) * .04], 1)
    P = Particles(pos, vel=np.tile([0, -1.5, 0], (n, 1)), k=150., cohesion=.9)
    P.set_box((-1.12, .03, -.32), (-.48, 6, .32))
    for i in range(c.n):
        t = i / FPS
        sm.emit(.5, .07, .05, 1.2, 1.2 + .3 * math.sin(t * 9), (math.sin(t * 1.3) * .15, .5)); sm.step(1 / FPS, wind=.4 * math.sin(t * .5))
        P.step(1 / FPS)
        cam = dict(pos=(math.sin(-.3 + t * .06) * 4.6, 1.7, math.cos(-.3 + t * .06) * 4.6), target=(.2, .9, 0), fov=64)
        rgb = r.frame(dict(world='demo', var=3, cam=cam, fluid=sm.texture(), blobs=P.blobs(), time=t), dict(grade='calm'))
        c.put(rgb, 'Fluids', 'Left: particle liquid (metaballs). Right: stable-fluid smoke + fire. Pool: flow-mapped water, caustics, foam')
    c.done()


def clip_phasing(r):
    c = Clip('06_phasing', 6, r)
    a = Animator(line_path((0, -2.6), (0, 2.6), .3, 5.4, ease=False))
    b = Animator(line_path((0, -2.6), (0, 2.6), .3 + .28, 5.4 + .28, ease=False))
    ph = 0.
    for i in range(c.n):
        t = i / FPS
        ja = a.update(t, 1 / FPS, dict(walk=1.)); jb = b.update(t, 1 / FPS, dict(walk=1.))
        near = max(0., 1 - abs(ja[0][2]) / .6)
        cam = dict(pos=(3.4, 1.5, -1.2 + t * .5), target=(0, 1.1, ja[0][2] * .6), fov=62)
        rgb = r.frame(dict(world='demo', var=4, cam=cam, rigs=[ja, jb], k=[0, 0, 0, 1], time=t,
                           tex=dict(uTex0=A + 'brick_diffuse.png', uTex2=A + 'brick_height.png')),
                      dict(grade='mystery', finish=dict(uPhaseSplit=near * .8)))
        c.put(rgb, 'Phasing', 'Dissolve where the body meets the wall, glowing edge, hologram, ghost echo, RGB phase split')
    c.done()


def clip_looks(r):
    c = Clip('07_looks', 16, r)
    an = Animator(lambda t: (-.3, 1.2, .4))
    moods = ['joy', 'melancholy', 'tension', 'dread', 'romance', 'nostalgia', 'euphoria']
    for i in range(c.n):
        t = i / FPS
        j = an.update(t, 1 / FPS, dict(idle=1., wave=1. if 6 < t < 9 else 0.))
        cam = dict(pos=(math.sin(t * .05) * .5, 1.55, 3.4), target=(-.1, 1.4, 0), fov=60)
        look = dict(); sub = ''
        if t < 3.5:
            k = min(max((t - .8) / 2., 0), 1); k = k * k * (3 - 2 * k)
            head = j[4]; fz = float(np.dot(head - np.array(cam['pos']), np.array([0, 0, -1])))
            look = dict(dof=dict(focus=fz * (1 - k) + 15 * k, fstop=1.4, focal=85, bokeh='hex', max_px=30), grade='neutral')
            sub = f'Depth of field: 85 mm f/1.4 rack focus, hexagonal bokeh ({fz * (1 - k) + 15 * k:.1f} m)'
        elif t < 9.5:
            u = (t - 3.5) / 6 * len(moods); i0 = int(u); f = min(max((u - i0 - .7) / .3, 0), 1)
            m0 = moods[min(i0, len(moods) - 1)]; m1 = moods[min(i0 + 1, len(moods) - 1)]
            look = dict(dof=dict(focus={'point': tuple(j[4])}, fstop=2.8, focal=85), grade={m0: 1 - f, m1: f} if m0 != m1 else m0)
            sub = f'Mood grade: {m0 if f < .5 else m1}'
        elif t < 12.5:
            look = dict(style='sprite', grade='joy', sprite=dict(radius=3, bands=4))
            sub = 'Flat sprite style (Kuwahara + cel bands + ink lines)'
        else:
            look = dict(style='nes', grade='joy')
            sub = 'NES style: 256 px, PPU palette, 4 colours per 16x16 block, dithering'
        rgb = r.frame(dict(world='demo', var=5, cam=cam, rigs=[j], time=t, tex=dict(uTex0=A + 'stone_diffuse.png', uTex1=A + 'grain_detail.png')),
                      look, dt=1 / FPS)
        c.put(rgb, 'Looks', sub)
    c.done()


def clip_audio(_r):
    """Audio showcase: stereo vectorscope (shows width and panning) + waveform, captions from the segment list."""
    seg = json.load(open(os.path.join(OUT, 'audio', 'showcase_segments.json')))
    segs = seg['segments'] if isinstance(seg, dict) else seg
    wav = os.path.join(OUT, 'audio', 'showcase.wav')
    draws = []
    for s in segs:
        txt = s['label'].replace("'", '').replace(':', ' -')
        draws.append(f"drawtext=fontfile=/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf:text='{txt}':x=24:y=H-60:fontsize=30:fontcolor=white:enable='between(t,{s['start']},{s['end']})'")
    fc = (f"[0:a]asplit=2[a1][a2];[a1]avectorscope=s=540x540:zoom=1.3:draw=line:rc=40:gc=200:bc=255:rf=8:gf=8:bf=8[v1];"
          f"[a2]showwaves=s=420x540:mode=cline:split_channels=1:colors=0x66ccff|0xff9966[v2];"
          f"[v1][v2]hstack,drawtext=fontfile=/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf:text='Spatial audio':x=24:y=16:fontsize=30:fontcolor=white,"
          + ','.join(draws) + ',format=yuv420p[v]')
    out = os.path.join(OUT, '08_audio.mp4')
    subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', wav, '-filter_complex', fc, '-map', '[v]', '-map', '0:a', '-r', '30',
                    '-c:v', 'libx264', '-crf', '18', '-c:a', 'aac', '-b:a', '256k', out], check=True)
    print('audio clip ->', out)


def reel():
    names = ['01_surfaces', '02_mesh_tessellation', '03_characters', '04_ragdoll', '05_fluids', '06_phasing', '07_looks', '08_audio']
    parts = [os.path.join(OUT, n + '.mp4') for n in names if os.path.exists(os.path.join(OUT, n + '.mp4'))]
    inputs = []; fc = ''
    for k, p in enumerate(parts):
        inputs += ['-i', p]
        has_a = 'audio' in subprocess.run(['ffprobe', '-v', 'error', '-show_streams', p], capture_output=True, text=True).stdout and 'codec_type=audio' in subprocess.run(['ffprobe', '-v', 'error', '-show_streams', p], capture_output=True, text=True).stdout
        fc += f'[{k}:v]scale=960:540:force_original_aspect_ratio=decrease,pad=960:540:(ow-iw)/2:(oh-ih)/2,fps=24,setsar=1[v{k}];'
        if has_a: fc += f'[{k}:a]aresample=48000,aformat=channel_layouts=stereo[a{k}];'
        else: fc += f'anullsrc=r=48000:cl=stereo,atrim=duration={_dur(p)}[a{k}];'
    fc += ''.join(f'[v{k}][a{k}]' for k in range(len(parts))) + f'concat=n={len(parts)}:v=1:a=1[v][a]'
    out = os.path.join(OUT, 'feature_reel.mp4')
    subprocess.run(['ffmpeg', '-v', 'error', '-y', *inputs, '-filter_complex', fc, '-map', '[v]', '-map', '[a]', '-c:v', 'libx264',
                    '-crf', '18', '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-b:a', '256k', '-movflags', '+faststart', out], check=True)
    print('reel ->', out)


def _dur(p):
    return float(subprocess.run(['ffprobe', '-v', 'error', '-show_entries', 'format=duration', '-of', 'csv=p=0', p],
                                capture_output=True, text=True).stdout.strip())


CLIPS = dict(surfaces=clip_surfaces, mesh=clip_mesh, characters=clip_characters, ragdoll=clip_ragdoll, fluids=clip_fluids,
             phasing=clip_phasing, looks=clip_looks, audio=clip_audio)


def main():
    global FPS, OUT, A
    FPS = arg('--fps', 24)
    OUT = os.path.abspath(arg('--out', 'scene-demo')); A = os.path.join(OUT, 'assets') + '/'
    if not os.path.exists(A + 'stone_height.png'): make_assets.main(A)
    if 'audio' in sys.argv[1:] or len([x for x in sys.argv[1:] if not x.startswith('--')]) == 0:
        if not os.path.exists(os.path.join(OUT, 'audio', 'showcase.wav')):
            import audio_selftest; audio_selftest.main(os.path.join(OUT, 'audio'))
    vals = {sys.argv[i + 1] for i, x in enumerate(sys.argv[:-1]) if x.startswith('--')}
    names = [a for a in sys.argv[1:] if not a.startswith('--') and a not in vals] or list(CLIPS) + ['reel']
    os.makedirs(OUT, exist_ok=True)
    r = Renderer(W, H, scale=arg('--scale', 1.)) if any(n not in ('audio', 'reel') for n in names) else None
    for n in names:
        if n == 'reel': reel()
        else: CLIPS[n](r)


if __name__ == '__main__':
    main()
