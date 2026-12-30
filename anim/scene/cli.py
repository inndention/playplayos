# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""playplay-studio scene: one command for the scene renderer, looks, spatial audio and the review timeline.

  playplay-studio scene render SHOTLIST.json OUT.mp4 [--look JSON] [--w 1920 --h 804 --ow 1920 --oh 1080] [--legacy-common common.glsl]
                 [--audio SONG.wav] [--audio-fx JSON]       render a shot list (older shot lists work)
  playplay-studio scene look IN.mp4 OUT.mp4 [--mood awe | --auto | --circle V,A] [--style sprite|nes] [--intensity 1] [--keep-audio]
                                                            grade / restyle existing footage (any clip from Star Edit)
  playplay-studio scene audio IN OUT [--widen 1.4 --haas 8 --room hall --distance 4 --context shots.json --pan keys.json --phaser --doppler]
  playplay-studio scene review [FOLDER] [--port 8790]               timed-notes review page for the renders in FOLDER
  playplay-studio scene notes-to-starproj NOTES.json PROJECT.starproj   review notes -> Star Edit markers
  playplay-studio scene notes-by-shot NOTES.json SHOTLIST.json       which shots have open notes (re-render only those)
  playplay-studio scene luts [FOLDER]                                every mood as a .cube LUT
  playplay-studio scene place PROJECT.starproj MEDIA [--at SECONDS] [--track V1]   add a render to a Star Edit timeline (uses playplay-staredit)
  playplay-studio scene still WORLD OUT.png [--shot JSON] [--look JSON] [--w 1280 --h 720]   one frame of a world
  playplay-studio scene notes-vtt NOTES.json OUT.vtt          review notes as captions
  playplay-studio scene demo [clip ...] [--out DIR]           render the feature test clips (to ./scene-demo)

GPU commands start a virtual display (xvfb-run) when there is none. Needs moderngl and numpy; the
audio, review and notes commands need only numpy and ffmpeg.
"""
import os, sys, json, subprocess, shutil, time

PKG = os.path.dirname(os.path.abspath(__file__))
ANIM = os.path.dirname(PKG)


def _opt(a, name, d):
    if name in a:
        v = a[a.index(name) + 1]
        return json.loads(v) if isinstance(d, (dict, list)) else type(d)(v)
    return d


def _xvfb(argv):
    """GL needs a display; re-run under xvfb-run when there is none."""
    if not os.environ.get('DISPLAY') and not os.environ.get('PP_SCENE_NO_XVFB') and shutil.which('xvfb-run'):
        os.environ['PP_SCENE_NO_XVFB'] = '1'
        sys.exit(subprocess.call(['xvfb-run', '-a', sys.executable, os.path.join(ANIM, 'pp_scene.py')] + argv))


def cmd_render(a):
    _xvfb(['render'] + a)
    from .render import Renderer, VideoOut
    sl = json.load(open(a[0])); out = a[1]; fps = sl['fps']; frames = sl['frames']
    r = Renderer(_opt(a, '--w', 1920), _opt(a, '--h', 804), _opt(a, '--ow', 1920), _opt(a, '--oh', 1080),
                 legacy_common=_opt(a, '--legacy-common', '') or None, world_dirs=[d for d in _opt(a, '--world-dir', '').split(',') if d])
    song = _opt(a, '--audio', '')
    if song and _opt(a, '--audio-fx', {}):
        from . import audio as au
        x, sr = au.load(song); x = au.process(x, sr, _opt(a, '--audio-fx', {}))
        song = out + '.fx.wav'; au.save(song, x, sr)
    v = VideoOut(out, r.ow, r.oh, fps, audio=song or None)
    look = _opt(a, '--look', {}); t0 = time.time()
    for i, fr in enumerate(frames):
        v.write(r.frame(fr['shot'], fr.get('look') or look, fr.get('post'), dt=1 / fps))
        if i % 150 == 0: print(f'frame {i}/{len(frames)} {(time.time() - t0) / (i + 1):.2f}s/f', flush=True)
    v.close(); print('done', out)


def cmd_look(a):
    _xvfb(['look'] + a)
    import numpy as np
    from .render import Renderer, VideoOut
    src, out = a[0], a[1]
    probe = json.loads(subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'stream=width,height,r_frame_rate',
                                       '-of', 'json', src], capture_output=True, text=True).stdout)['streams'][0]
    w, h = probe['width'], probe['height']; n, d = probe['r_frame_rate'].split('/'); fps = float(n) / float(d)
    look = dict(style=_opt(a, '--style', 'film'))
    if '--auto' in a: look['grade'] = dict(auto=True, audio=False, mood=_opt(a, '--mood', '') or None, intensity=_opt(a, '--intensity', 1.))
    elif '--circle' in a:
        va, ar = (float(x) for x in _opt(a, '--circle', '0,0').split(','))
        look['grade'] = dict(mood=dict(valence=va, arousal=ar), intensity=_opt(a, '--intensity', 1.))
    else: look['grade'] = dict(mood=_opt(a, '--mood', 'neutral'), intensity=_opt(a, '--intensity', 1.))
    look['finish'] = dict(uGrain=_opt(a, '--grain', 0.), uVignette=_opt(a, '--vignette', .3))
    r = Renderer(w, h)
    dec = subprocess.Popen(['ffmpeg', '-v', 'error', '-i', src, '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], stdout=subprocess.PIPE)
    v = VideoOut(out, r.ow, r.oh, round(fps, 3), audio=src if '--keep-audio' in a else None)
    i = 0
    while True:
        buf = dec.stdout.read(w * h * 3)
        if len(buf) < w * h * 3: break
        v.write(r.frame_from_image(np.frombuffer(buf, np.uint8).reshape(h, w, 3), look, time_s=i / fps, dt=1 / fps)); i += 1
    v.close(); print('done', out, i, 'frames')


def main(argv=None):
    a = list(sys.argv[1:] if argv is None else argv)
    if not a or a[0] in ('-h', '--help', 'help'): print(__doc__); return
    c, rest = a[0], a[1:]
    if c == 'render': cmd_render(rest)
    elif c == 'look': cmd_look(rest)
    elif c == 'audio':
        from . import audio; sys.argv = ['audio'] + rest; audio.main()
    elif c == 'review':
        from . import review
        review.serve(rest[0] if rest and not rest[0].startswith('--') else '.', _opt(rest, '--port', 8790), _opt(rest, '--host', '127.0.0.1'))
    elif c == 'notes-to-starproj':
        from . import review; print('markers now', review.to_starproj(review.load(rest[0]), rest[1], _opt(rest, '--offset', 0.)))
    elif c == 'still':
        _xvfb(['still'] + rest)
        from .render import Renderer
        from PIL import Image
        r = Renderer(_opt(rest, '--w', 1280), _opt(rest, '--h', 720), world_dirs=[d for d in _opt(rest, '--world-dir', '').split(',') if d])
        shot = dict(world=rest[0], p=.5, t=1.5, dur=3., time=10.); shot.update(_opt(rest, '--shot', {}))
        Image.fromarray(r.frame(shot, _opt(rest, '--look', {}))).save(rest[1]); print(rest[1])
    elif c == 'notes-vtt':
        from . import review; review.to_vtt(review.load(rest[0]), rest[1]); print('wrote', rest[1])
    elif c == 'notes-by-shot':
        from . import review; print(json.dumps(review.by_shot(review.load(rest[0]), review.shots_from_shotlist(rest[1])), indent=1))
    elif c == 'luts':
        from . import mood
        out = rest[0] if rest else 'luts'; os.makedirs(out, exist_ok=True)
        for m in mood.MOODS: mood.export_cube(mood.grade(m), os.path.join(out, m + '.cube'), title=m)
        print('wrote', len(mood.MOODS), 'LUTs to', out)
    elif c == 'place':
        proj, media = rest[0], rest[1]
        se = shutil.which('playplay-staredit')
        dur = float(subprocess.run(['ffprobe', '-v', 'error', '-show_entries', 'format=duration', '-of', 'csv=p=0', media],
                                   capture_output=True, text=True).stdout.strip() or 10)
        cmds = [[se or 'playplay-staredit', 'add-media', proj, os.path.abspath(media), '--seconds', f'{dur:.3f}']]
        if not se:
            print('playplay-staredit is not on this machine; run these where it is:')
            print(' '.join(cmds[0])); print(f'playplay-staredit place {proj} <media id it prints> {_opt(rest, "--track", "V1")} {_opt(rest, "--at", 0.)}'); return
        mid = subprocess.run(cmds[0], capture_output=True, text=True, check=True).stdout.strip().split()[-1]
        subprocess.run([se, 'place', proj, mid, _opt(rest, '--track', 'V1'), str(_opt(rest, '--at', 0.))], check=True)
        print('placed', media, 'as', mid)
    elif c == 'demo':
        _xvfb(['demo'] + rest)
        sys.argv = ['build_demo'] + rest
        sys.path.insert(0, os.path.join(PKG, 'demo')); import build_demo; build_demo.main()
    else:
        print(__doc__); sys.exit(2)


if __name__ == '__main__':
    main()
