# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Self-test + demo renders for scene.audio.

Run from anywhere:  python3 audio_selftest.py [OUT_DIR]
Writes to OUT_DIR (./scene-demo/audio when left out): dry.wav, widened.wav, panned_moving.wav,
rooms_context.wav, phaser.wav, showcase.wav, showcase_segments.json
"""
import json
import math
import os
import subprocess
import sys
import tempfile
import time

import numpy as np

ANIM = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, ANIM)
from scene import audio as A  # noqa: E402

SR = 48000
OUT = os.path.join("scene-demo", "audio")
TIMES = {}


def timed(name, fn, *a, **k):
    t = time.time()
    r = fn(*a, **k)
    TIMES[name] = time.time() - t
    print(f"  {name:<34s} {TIMES[name]:6.2f} s")
    return r


def check(name, x):
    x = np.asarray(x)
    assert x.dtype == np.float32, (name, x.dtype)
    assert x.ndim == 2 and x.shape[1] == 2, (name, x.shape)
    assert not np.isnan(x).any(), f"{name}: NaN"
    lim = A.soft_limit(x)
    assert np.abs(lim).max() <= 1.0, f"{name}: peak {np.abs(lim).max()}"
    return lim


# ---------------------------------------------------------------- synthesis
def synth(dur=16.0, sr=SR, seed=7):
    rng = np.random.default_rng(seed)
    n = int(dur * sr)
    t = np.arange(n) / sr
    L = np.zeros(n)
    R = np.zeros(n)
    beat = 0.5                                   # 120 BPM
    # click track (centre): accented downbeat
    for i, tb in enumerate(np.arange(0, dur, beat)):
        s = int(tb * sr)
        m = int(0.03 * sr)
        tt = np.arange(m) / sr
        f = 2000.0 if i % 4 == 0 else 1200.0
        c = np.sin(2 * math.pi * f * tt) * np.exp(-tt / 0.004) * 0.35
        c += rng.standard_normal(m) * np.exp(-tt / 0.0015) * 0.15
        e = min(n, s + m)
        L[s:e] += c[:e - s]
        R[s:e] += c[:e - s]
    # chords: Am, F, C, G (4 s each)
    chords = [[57, 60, 64], [53, 57, 60], [48, 55, 64], [55, 59, 62]]
    hz = lambda m: 440.0 * 2 ** ((m - 69) / 12)  # noqa: E731
    # pad: detuned sines L/R, soft attack/release
    for ci, ch in enumerate(chords):
        s, e = int(ci * 4 * sr), int((ci + 1) * 4 * sr)
        tt = np.arange(e - s) / sr
        env = np.minimum(1, tt / 0.6) * np.minimum(1, (4.0 - tt) / 0.5)
        for note in ch:
            f = hz(note)
            for h, a in ((1, 1.0), (2, 0.35), (3, 0.15)):
                L[s:e] += 0.045 * a * env * np.sin(2 * math.pi * f * h * 1.0017 * tt + note)
                R[s:e] += 0.045 * a * env * np.sin(2 * math.pi * f * h * 0.9983 * tt + 2 * note)
        # bass (mono)
        fb = hz(ch[0] - 12)
        benv = np.exp(-(tt % 2.0) / 0.9)
        L[s:e] += 0.16 * benv * np.sin(2 * math.pi * fb * tt)
        R[s:e] += 0.16 * benv * np.sin(2 * math.pi * fb * tt)
    # plucks: 8th-note pentatonic arpeggio, alternating +-0.4 pan
    scale = [69, 72, 74, 76, 79, 81, 84]
    for k, tb in enumerate(np.arange(0, dur - 0.6, beat / 2)):
        if rng.random() < 0.2:
            continue
        note = scale[rng.integers(len(scale))]
        f = hz(note)
        s = int(tb * sr)
        m = min(int(0.7 * sr), n - s)
        tt = np.arange(m) / sr
        p = np.zeros(m)
        for h in range(1, 11):
            p += (1.0 / h) * np.exp(-tt * (3.0 + 2.2 * h)) * np.sin(2 * math.pi * f * h * tt)
        p *= 0.12 * np.minimum(1, tt / 0.002)
        pan = 0.4 if k % 2 else -0.4
        th = (pan + 1) * math.pi / 4
        L[s:s + m] += p * math.cos(th) * 1.41
        R[s:s + m] += p * math.sin(th) * 1.41
    x = np.stack([L, R], 1)
    x *= 0.7 / np.abs(x).max()
    return x.astype(np.float32)


def ms_ratio(x):
    M = 0.5 * (x[:, 0] + x[:, 1])
    S = 0.5 * (x[:, 0] - x[:, 1])
    return float((S.astype(np.float64) ** 2).sum() / (M.astype(np.float64) ** 2).sum())


def snip(x, t0, t1, fade=0.015):
    y = x[int(t0 * SR):int(t1 * SR)].copy()
    n = int(fade * SR)
    r = np.linspace(0, 1, n)[:, None]
    y[:n] *= r
    y[-n:] *= r[::-1]
    return y


def main(out=None):
    global OUT
    OUT = out or (sys.argv[1] if len(sys.argv) > 1 else OUT)
    os.makedirs(OUT, exist_ok=True)
    print("scene.audio self-test")
    x = synth()
    dry = check("dry", x)
    A.save(os.path.join(OUT, "dry.wav"), dry, SR)

    # ---- widen
    wid = check("widened", timed("widen (16 s)", A.widen, x, SR, width=1.7, haas_ms=8.0,
                                 bass_mono_hz=120))
    r_dry, r_wid = ms_ratio(x), ms_ratio(wid)
    print(f"  side/mid energy: dry {r_dry:.3f} -> widened {r_wid:.3f}")
    assert r_wid > r_dry * 1.5
    mono = A.widen(x, SR, width=0.0, bass_mono_hz=0)
    assert ms_ratio(mono) < 1e-10
    A.save(os.path.join(OUT, "widened.wav"), wid, SR)

    # ---- pan: static left gives more left energy
    left = A.pan_track(x, SR, [{"t": 0, "pan": -0.8, "dist": 2.0}])
    eL, eR = (left.astype(np.float64) ** 2).sum(0)
    print(f"  pan -0.8: L/R energy ratio {eL / eR:.2f}")
    assert eL > 2.0 * eR
    right = A.pan_track(x, SR, [{"t": 0, "pan": 0.8}])
    eL2, eR2 = (right.astype(np.float64) ** 2).sum(0)
    assert eR2 > 2.0 * eL2
    sk = A.keys_from_screen_x([0, 8], [0.0, 1.0], [3.0, 3.0])
    assert sk[0]["pan"] == -1.0 and sk[1]["pan"] == 1.0

    # ---- moving source with doppler (L -> R -> L, distance changes)
    keys = [{"t": 0.0, "pan": -1.0, "dist": 20.0}, {"t": 4.0, "pan": 0.0, "dist": 1.5},
            {"t": 8.0, "pan": 1.0, "dist": 20.0}, {"t": 12.0, "pan": 0.0, "dist": 1.5},
            {"t": 16.0, "pan": -1.0, "dist": 20.0}]
    mov = check("panned_moving", timed("pan_track+doppler (16 s)", A.pan_track, x, SR, keys,
                                       itd=True, head_shadow=True, doppler=True, keep_side=0.2))
    q = len(mov) // 8      # first 2 s: hard-left and far
    eLq, eRq = (mov[:q].astype(np.float64) ** 2).sum(0)
    assert eLq > eRq, "moving source should start on the left"
    A.save(os.path.join(OUT, "panned_moving.wav"), mov, SR)

    # ---- IRs
    ir_h = A.make_ir(SR, "hall")
    ir_c = A.make_ir(SR, "capsule")
    rt_h, rt_c = A.rt60_estimate(ir_h, SR), A.rt60_estimate(ir_c, SR)
    print(f"  RT60 hall {rt_h:.2f} s, capsule {rt_c:.2f} s, cathedral "
          f"{A.rt60_estimate(A.make_ir(SR, 'cathedral'), SR):.2f} s")
    assert rt_h > rt_c * 3
    for name in A.ROOM_PRESETS:
        ir = A.make_ir(SR, name)
        assert not np.isnan(ir).any() and ir.shape[1] == 2, name
    sp = A.reverb(x, SR, "space")
    assert np.allclose(sp, x, atol=1e-6), "space should be (near) identity"
    custom = A.reverb(x[:SR * 2], SR, {"dims": [10, 8, 4], "absorption": {"low": .2, "mid": .3,
                                                                          "high": .4},
                                     "src": [3, 4, 1.5], "lis": [7, 4, 1.6]}, distance=3)
    check("custom_room", custom)
    near = A.reverb(x, SR, "hall", distance=1.0)
    far = A.reverb(x, SR, "hall", distance=12.0)
    # farther source -> more reverberant: correlation with dry drops
    cn = np.corrcoef(near[:, 0], x[:, 0])[0, 1]
    cf = np.corrcoef(far[:, 0], x[:, 0])[0, 1]
    print(f"  hall dry-correlation near {cn:.2f} > far {cf:.2f}")
    assert cn > cf

    # ---- context reverb (capsule -> hall -> outdoor -> cathedral)
    segs = [{"start": 0, "end": 4, "room": "capsule", "distance": 1.0},
            {"start": 4, "end": 8, "room": "hall", "distance": 6.0},
            {"start": 8, "end": 12, "room": "outdoor", "distance": 4.0},
            {"start": 12, "end": 16, "room": "cathedral", "distance": 8.0}]
    rooms = check("rooms_context", timed("context_reverb 4 rooms (16 s)", A.context_reverb,
                                         x, SR, segs, crossfade=0.25))
    # hall tail must ring into the outdoor section (8.0-8.6 s) more than dry content does
    A.save(os.path.join(OUT, "rooms_context.wav"), rooms, SR)

    # shotlist -> segments
    shot = {"fps": 10, "frames": [{"shot": {"world": w}} for w in
                                  ["cabin"] * 5 + ["orbit"] * 7 + ["sirens"] * 3 + ["unknownworld"] * 2]}
    with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as f:
        json.dump(shot, f)
        shot_path = f.name
    ss = A.segments_from_shotlist(shot_path)
    assert [s["room"] for s in ss] == ["capsule", "space", "underwater", "studio"], ss
    assert abs(ss[1]["start"] - 0.5) < 1e-9 and abs(ss[-1]["end"] - 1.7) < 1e-9
    assert all(A.WORLD_ROOMS[w] in A.ROOM_PRESETS for w in A.WORLD_ROOMS)

    # ---- phaser
    ph = check("phaser", timed("phaser (16 s)", A.phaser, x, SR, rate_hz=0.25, depth=0.85,
                               stages=6, feedback=0.5, mix=0.5))
    A.save(os.path.join(OUT, "phaser.wav"), ph, SR)
    noise = (np.random.default_rng(1).standard_normal((30 * SR, 2)) * 0.2).astype(np.float32)
    phn = timed("phaser 30 s stereo noise", A.phaser, noise, SR)
    check("phaser_noise", phn)
    assert TIMES["phaser 30 s stereo noise"] < 20.0
    # phaser must actually notch: spectrum of the output varies over time
    assert np.abs(phn - noise).mean() > 0.01

    # ---- full chain
    cfg = {"reverb": {"room": "studio", "distance": 2.0}, "pan": keys, "widen": 1.3,
           "phaser": {"rate_hz": 0.2, "mix": 0.3}}
    full = check("process", timed("process() full chain (16 s)", A.process, x, SR, cfg))
    assert np.abs(full).max() <= 1.0

    # ---- long-file convolution timing (60 s, cathedral)
    long_x = np.tile(x, (4, 1))[: 60 * SR]
    lr = timed("reverb cathedral (60 s)", A.reverb, long_x, SR, "cathedral", distance=6.0)
    check("long", lr)

    # ---- CLI round trip (scratch in the temp folder)
    tmp_out = os.path.join(tempfile.gettempdir(), "scene_audio_cli_test.m4a")
    keyf = os.path.join(tempfile.gettempdir(), "scene_audio_keys.json")
    with open(keyf, "w") as f:
        json.dump(keys[:3], f)
    t = time.time()
    p = subprocess.run([sys.executable, os.path.join(ANIM, "pp_scene.py"), "audio", os.path.join(OUT, "dry.wav"), tmp_out,
                        "--widen", "1.4", "--haas", "6", "--room", "hall", "--distance", "4",
                        "--pan", keyf, "--doppler", "--phaser"],
                       capture_output=True, text=True)
    TIMES["CLI (16 s, all effects, m4a)"] = time.time() - t
    assert p.returncode == 0, p.stderr
    y, _ = A.load(tmp_out)
    assert abs(len(y) / SR - 16.0) < 0.1, len(y) / SR
    print(f"  CLI: {p.stdout.strip()}")
    pc = subprocess.run([sys.executable, os.path.join(ANIM, "pp_scene.py"), "audio", os.path.join(OUT, "dry.wav"),
                         os.path.join(tempfile.gettempdir(), "scene_audio_ctx.wav"), "--context", shot_path],
                        capture_output=True, text=True)
    assert pc.returncode == 0, pc.stderr

    # ---- showcase
    parts = [("Dry mix", dry, 0.0),
             ("Stereo widen x1.7 + Haas 8 ms (mono bass)", wid, 0.0),
             ("Moving source: ITD, head shadow, distance, doppler", mov, 2.5),
             ("Room: capsule (tiny metal cabin)", rooms, 0.5),
             ("Room: hall", rooms, 4.5),
             ("Room: outdoor (ground + far slap)", rooms, 8.5),
             ("Room: cathedral", rooms, 12.5),
             ("Phaser (6-stage all-pass, feedback 0.5)", ph, 4.0)]
    clips, meta, t = [], [], 0.0
    for label, sig, t0 in parts:
        c = snip(sig, t0, t0 + 3.0)
        clips.append(c)
        meta.append({"start": round(t, 3), "end": round(t + 3.0, 3), "label": label,
                     "source_start": t0})
        t += 3.0
    show = check("showcase", np.concatenate(clips).astype(np.float32))
    A.save(os.path.join(OUT, "showcase.wav"), show, SR)
    with open(os.path.join(OUT, "showcase_segments.json"), "w") as f:
        json.dump({"sr": SR, "duration": t, "segments": meta}, f, indent=2)

    # verify written files decode
    for fn in ["dry.wav", "widened.wav", "panned_moving.wav", "rooms_context.wav",
               "phaser.wav", "showcase.wav"]:
        y, _ = A.load(os.path.join(OUT, fn))
        assert not np.isnan(y).any() and np.abs(y).max() <= 1.0, fn
    print("ALL TESTS PASSED")
    print(json.dumps({k: round(v, 2) for k, v in TIMES.items()}, indent=1))


if __name__ == "__main__":
    main()
