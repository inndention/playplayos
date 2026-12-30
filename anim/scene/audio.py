# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""scene.audio - self-contained audio effects for the scene renderer.

numpy only (no scipy). Every effect takes and returns float32 arrays shaped
(n, 2) at sample rate ``sr``. All effects are optional and can be chained by
``process(x, sr, cfg)`` or from the CLI:

    playplay-studio scene audio IN OUT [--widen 1.4] [--haas 8] [--room hall]
        [--distance 4] [--context shotlist.json] [--pan keys.json]
        [--phaser] [--doppler] [--no-limit]

Public API
----------
load(path, sr=48000) -> (x, sr)
save(path, x, sr, limit=True)
soft_limit(x, ceiling_db=-1.0)
widen(x, sr, width=1.0, haas_ms=0.0, bass_mono_hz=120)
pan_track(x, sr, keys, itd=True, head_shadow=True, doppler=False,
          ref_dist=2.0, keep_side=0.5)
keys_from_screen_x(times, xs, dists=None)
make_ir(sr, room, seed=0, return_info=False)
rt60_estimate(ir, sr)
reverb(x, sr, room, distance=2.0, wet=None, keep_tail=False)
context_reverb(x, sr, segments, crossfade=0.25)
segments_from_shotlist(path, default_room='studio', distance=2.0)
phaser(x, sr, rate_hz=0.3, depth=0.7, stages=6, feedback=0.4, mix=0.5)
process(x, sr, cfg)
ROOM_PRESETS, WORLD_ROOMS
"""
from __future__ import annotations

import argparse
import json
import math
import subprocess
import sys
import time

import numpy as np

FFMPEG = "/usr/bin/ffmpeg"
SR = 48000
C_AIR = 343.0
C_WATER = 1480.0

__all__ = [
    "load", "save", "soft_limit", "widen", "pan_track", "keys_from_screen_x",
    "make_ir", "rt60_estimate", "reverb", "context_reverb",
    "segments_from_shotlist", "phaser", "process", "ROOM_PRESETS", "WORLD_ROOMS",
]


# ----------------------------------------------------------------------------
# helpers
# ----------------------------------------------------------------------------
def _as_stereo(x) -> np.ndarray:
    x = np.asarray(x, dtype=np.float32)
    if x.ndim == 1:
        x = np.stack([x, x], axis=1)
    if x.ndim != 2:
        raise ValueError("audio must be (n, 2)")
    if x.shape[1] == 1:
        x = np.repeat(x, 2, axis=1)
    elif x.shape[1] > 2:
        x = x[:, :2]
    return np.ascontiguousarray(x)


def _f32(x) -> np.ndarray:
    return np.ascontiguousarray(np.nan_to_num(x, nan=0.0, posinf=0.0, neginf=0.0),
                                dtype=np.float32)


def _smoothstep(u):
    u = np.clip(u, 0.0, 1.0)
    return u * u * (3.0 - 2.0 * u)


def _next_pow2(n: int) -> int:
    return 1 << max(1, int(n - 1).bit_length())


# ----------------------------------------------------------------------------
# I/O
# ----------------------------------------------------------------------------
def load(path: str, sr: int = SR):
    """Decode any ffmpeg-readable file to float32 stereo at ``sr``."""
    cmd = [FFMPEG, "-v", "error", "-nostdin", "-i", str(path), "-vn",
           "-f", "f32le", "-acodec", "pcm_f32le", "-ac", "2", "-ar", str(sr), "-"]
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if p.returncode != 0:
        raise RuntimeError(f"ffmpeg decode failed: {p.stderr.decode(errors='replace')[-500:]}")
    x = np.frombuffer(p.stdout, dtype="<f4").reshape(-1, 2)
    return np.array(x, dtype=np.float32), sr


def soft_limit(x, ceiling_db: float = -1.0) -> np.ndarray:
    """Transparent below the knee (default -1 dBFS); tanh soft-clip above,
    asymptotically approaching (never exceeding) 0 dBFS."""
    x = np.asarray(x, dtype=np.float32)
    t = np.float32(10.0 ** (ceiling_db / 20.0))
    a = np.abs(x)
    over = a > t
    if not over.any():
        return _f32(x)
    y = x.copy()
    head = np.float32(1.0) - t
    y[over] = np.sign(x[over]) * (t + head * np.tanh((a[over] - t) / head))
    return _f32(np.clip(y, -1.0, 1.0))


def save(path: str, x, sr: int = SR, limit: bool = True, bitrate: str = "256k"):
    """Encode via ffmpeg; codec chosen by extension (.wav 24-bit, .m4a/.aac AAC,
    .mp3, .flac)."""
    x = _as_stereo(x)
    if limit:
        x = soft_limit(x)
    else:
        x = np.clip(x, -1.0, 1.0)
    ext = str(path).lower().rsplit(".", 1)[-1]
    codec = {
        "wav": ["-c:a", "pcm_s24le"],
        "m4a": ["-c:a", "aac", "-b:a", bitrate],
        "aac": ["-c:a", "aac", "-b:a", bitrate],
        "mp4": ["-c:a", "aac", "-b:a", bitrate],
        "mp3": ["-c:a", "libmp3lame", "-b:a", bitrate],
        "flac": ["-c:a", "flac"],
    }.get(ext, [])
    cmd = [FFMPEG, "-v", "error", "-nostdin", "-y", "-f", "f32le", "-ar", str(sr),
           "-ac", "2", "-i", "-"] + codec + [str(path)]
    p = subprocess.run(cmd, input=_f32(x).tobytes(), stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE)
    if p.returncode != 0:
        raise RuntimeError(f"ffmpeg encode failed: {p.stderr.decode(errors='replace')[-500:]}")
    return path


# ----------------------------------------------------------------------------
# Block state-space filtering (exact recursion, vectorised in numpy)
# ----------------------------------------------------------------------------
def _ss_from_step(step, n_states: int):
    """Derive (A, B, C, D) of a single-input single-output linear system from a
    step function ``step(state, x) -> (new_state, y)``."""
    A = np.zeros((n_states, n_states))
    C = np.zeros(n_states)
    for i in range(n_states):
        e = np.zeros(n_states)
        e[i] = 1.0
        s2, y = step(e, 0.0)
        A[:, i] = s2
        C[i] = y
    s2, y = step(np.zeros(n_states), 1.0)
    return A, s2.copy(), C, float(y)


def _ss_tables(systems, B: int):
    """Precompute block matrices for each quantised level."""
    L = len(systems)
    n = systems[0][0].shape[0]
    A = np.stack([s[0] for s in systems])            # (L,n,n)
    Bv = np.stack([s[1] for s in systems])           # (L,n)
    C = np.stack([s[2] for s in systems])            # (L,n)
    D = np.array([s[3] for s in systems])            # (L,)
    h = np.zeros((L, B))
    Om = np.zeros((L, B, n))
    Cb = np.zeros((L, n, B))
    h[:, 0] = D
    P = np.broadcast_to(np.eye(n), (L, n, n)).copy()  # A^k
    for k in range(B):
        Om[:, k, :] = np.einsum("li,lij->lj", C, P)               # C A^k
        if k + 1 < B:
            h[:, k + 1] = np.einsum("lj,lj->l", Om[:, k, :], Bv)  # C A^k B
        Cb[:, :, B - 1 - k] = np.einsum("lij,lj->li", P, Bv)      # A^k B
        P = np.einsum("lij,ljk->lik", A, P)
    AB = P                                                          # A^B
    i = np.arange(B)
    lag = i[:, None] - i[None, :]
    Hm = np.where(lag >= 0, h[:, np.clip(lag, 0, B - 1)], 0.0)    # (L,B,B)
    return Hm, Om, Cb, AB


def _ss_filter(x, tables, level_idx, B: int):
    """Filter 1-D x block-wise; level_idx gives the system level per block."""
    Hm, Om, Cb, AB = tables
    x = np.asarray(x, dtype=np.float64)
    N = len(x)
    nb = (N + B - 1) // B
    X = np.zeros(nb * B)
    X[:N] = x
    X = X.reshape(nb, B)
    level_idx = np.asarray(level_idx, dtype=np.int64)
    if level_idx.ndim == 0:
        level_idx = np.full(nb, int(level_idx))
    level_idx = level_idx[:nb]
    n = AB.shape[1]
    Y = np.empty((nb, B))
    Z = np.empty((nb, n))
    levels = np.unique(level_idx)
    groups = [(l, np.nonzero(level_idx == l)[0]) for l in levels]
    for l, sel in groups:
        Y[sel] = X[sel] @ Hm[l].T
        Z[sel] = X[sel] @ Cb[l].T
    S = np.empty((nb, n))
    if n == 1:
        a = AB[:, 0, 0][level_idx].tolist()
        z = Z[:, 0].tolist()
        s = 0.0
        out = [0.0] * nb
        for j in range(nb):
            out[j] = s
            s = a[j] * s + z[j]
        S[:, 0] = out
    else:
        s = np.zeros(n)
        ABl = AB[level_idx]
        for j in range(nb):
            S[j] = s
            s = ABl[j] @ s + Z[j]
    for l, sel in groups:
        Y[sel] += S[sel] @ Om[l].T
    return Y.reshape(-1)[:N]


_ONEPOLE_CACHE: dict = {}


def _onepole_lp(x, sr: int, fc: float, order: int = 1):
    """Fixed one-pole low-pass (6 dB/oct per order), exact recursion."""
    key = (sr, round(float(fc), 3))
    if key not in _ONEPOLE_CACHE:
        c = math.exp(-2.0 * math.pi * fc / sr)

        def step(s, xin):
            y = (1.0 - c) * xin + c * s[0]
            return np.array([y]), y
        _ONEPOLE_CACHE[key] = _ss_tables([_ss_from_step(step, 1)], 256)
    y = np.asarray(x, dtype=np.float64)
    for _ in range(order):
        y = _ss_filter(y, _ONEPOLE_CACHE[key], 0, 256)
    return y


def _lp_channels(x, sr, fc, order=1):
    return np.stack([_onepole_lp(x[:, c], sr, fc, order) for c in range(x.shape[1])], 1)


# ----------------------------------------------------------------------------
# variable (fractional) delay line, 4-point cubic Hermite interpolation
# ----------------------------------------------------------------------------
def _vdelay(x1d, delay_samples):
    x1d = np.asarray(x1d, dtype=np.float64)
    N = len(x1d)
    d = np.broadcast_to(np.asarray(delay_samples, dtype=np.float64), (N,))
    pad = 4
    xp = np.concatenate([np.zeros(pad), x1d, np.zeros(pad)])
    pos = np.arange(N, dtype=np.float64) - d + pad
    pos = np.clip(pos, 1.0, N + pad - 1.0)
    i = np.floor(pos).astype(np.int64)
    f = pos - i
    xm1, x0, x1, x2 = xp[i - 1], xp[i], xp[i + 1], xp[np.minimum(i + 2, len(xp) - 1)]
    c1 = 0.5 * (x1 - xm1)
    c2 = xm1 - 2.5 * x0 + 2.0 * x1 - 0.5 * x2
    c3 = 0.5 * (x2 - xm1) + 1.5 * (x0 - x1)
    return ((c3 * f + c2) * f + c1) * f + x0


# ----------------------------------------------------------------------------
# 2. stereo width
# ----------------------------------------------------------------------------
def widen(x, sr: int, width: float = 1.0, haas_ms: float = 0.0,
          bass_mono_hz: float = 120):
    """Mid/side width (0 = mono, 1 = unchanged, up to 2), optional Haas delay
    on the right channel's upper band, and mono bass below ``bass_mono_hz``."""
    x = _as_stereo(x).astype(np.float64)
    width = float(np.clip(width, 0.0, 2.0))
    M = 0.5 * (x[:, 0] + x[:, 1])
    S = 0.5 * (x[:, 0] - x[:, 1])
    if bass_mono_hz and bass_mono_hz > 0:
        S = S - _onepole_lp(S, sr, bass_mono_hz, order=2)   # complementary split
    S = width * S
    L = M + S
    R = M - S
    if haas_ms and haas_ms > 0:
        d = haas_ms * 1e-3 * sr
        if bass_mono_hz and bass_mono_hz > 0:
            R_low = _onepole_lp(R, sr, bass_mono_hz, order=2)
            R = R_low + _vdelay(R - R_low, d)
        else:
            R = _vdelay(R, d)
    return _f32(np.stack([L, R], 1))


# ----------------------------------------------------------------------------
# 3. spatial panning / "shifting"
# ----------------------------------------------------------------------------
def _interp_keys(keys, n, sr, field, default):
    keys = sorted(keys, key=lambda k: float(k.get("t", 0.0)))
    ts = np.array([float(k.get("t", 0.0)) for k in keys])
    vs = np.array([float(k.get(field, default)) for k in keys])
    t = np.arange(n, dtype=np.float64) / sr
    if len(keys) == 1:
        return np.full(n, vs[0])
    j = np.clip(np.searchsorted(ts, t, side="right") - 1, 0, len(ts) - 2)
    t0, t1 = ts[j], ts[j + 1]
    u = np.where(t1 > t0, (t - t0) / np.maximum(t1 - t0, 1e-12), 0.0)
    u = np.where(t >= ts[-1], 1.0, u)
    return vs[j] + (vs[j + 1] - vs[j]) * _smoothstep(u)


def keys_from_screen_x(times, xs, dists=None):
    """Map normalised screen x (0 = left edge, 1 = right edge) to pan keys."""
    times = list(times)
    xs = list(xs)
    if dists is None:
        dists = [2.0] * len(times)
    elif np.isscalar(dists):
        dists = [float(dists)] * len(times)
    return [{"t": float(t), "pan": float(np.clip(2.0 * x - 1.0, -1, 1)), "dist": float(d)}
            for t, x, d in zip(times, xs, dists)]


def pan_track(x, sr: int, keys, itd: bool = True, head_shadow: bool = True,
              doppler: bool = False, ref_dist: float = 2.0, keep_side: float = 0.5,
              itd_max_ms: float = 0.65, shadow_hz: float = 1800.0,
              shadow_depth: float = 0.75):
    """Move the (mono) source along ``keys`` = [{t, pan(-1..1), dist(m)}].

    Equal-power pan (+3 dB so centre keeps the original level), ITD up to
    ``itd_max_ms`` on the far ear via fractional delay, far-ear head-shadow
    (high-shelf cut, deeper with |pan|), distance gain ref_dist/d clamped to
    [0.05, 2], and optional doppler from a distance-driven delay line (343 m/s).
    The stereo side component (e.g. reverb ambience) is kept at ``keep_side``.
    """
    x = _as_stereo(x).astype(np.float64)
    n = len(x)
    if not keys:
        return _f32(x)
    pan = np.clip(_interp_keys(keys, n, sr, "pan", 0.0), -1.0, 1.0)
    dist = np.maximum(_interp_keys(keys, n, sr, "dist", 2.0), 0.1)
    m = 0.5 * (x[:, 0] + x[:, 1])
    side = 0.5 * (x[:, 0] - x[:, 1])
    theta = (pan + 1.0) * (math.pi / 4.0)
    gL = np.cos(theta) * math.sqrt(2.0)
    gR = np.sin(theta) * math.sqrt(2.0)
    g_dist = np.clip(ref_dist / dist, 0.05, 2.0)

    base = dist * sr / C_AIR if doppler else np.zeros(n)
    if doppler:
        # keep the delay-line read speed physical (|d'| < 1 sample/sample)
        dd = np.diff(base, prepend=base[0])
        if np.abs(dd).max() > 0.9:
            dd = np.clip(dd, -0.9, 0.9)
            base = base[0] + np.cumsum(dd)
    itd_s = itd_max_ms * 1e-3 * sr if itd else 0.0
    dL = base + itd_s * np.maximum(pan, 0.0)    # source right -> left ear late
    dR = base + itd_s * np.maximum(-pan, 0.0)
    if itd or doppler:
        mL = _vdelay(m, dL)
        mR = _vdelay(m, dR)
    else:
        mL = mR = m
    if head_shadow:
        lpL = _onepole_lp(mL, sr, shadow_hz)
        lpR = _onepole_lp(mR, sr, shadow_hz)
        wL = shadow_depth * np.maximum(pan, 0.0)
        wR = shadow_depth * np.maximum(-pan, 0.0)
        mL = mL + wL * (lpL - mL)
        mR = mR + wR * (lpR - mR)
    L = mL * gL * g_dist + keep_side * side
    R = mR * gR * g_dist - keep_side * side
    return _f32(np.stack([L, R], 1))


# ----------------------------------------------------------------------------
# 4. reverb
# ----------------------------------------------------------------------------
ROOM_PRESETS = {
    "capsule": {"dims": [2.2, 1.8, 1.9], "absorption": {"low": 0.22, "mid": 0.16, "high": 0.20},
                "src": [0.7, 0.8, 1.1], "lis": [1.5, 1.0, 1.2]},
    "small_room": {"dims": [4.5, 3.8, 2.6], "absorption": {"low": 0.22, "mid": 0.28, "high": 0.35},
                   "src": [1.4, 1.6, 1.4], "lis": [3.1, 2.0, 1.5]},
    "studio": {"dims": [7.0, 5.5, 3.2], "absorption": {"low": 0.30, "mid": 0.40, "high": 0.50},
               "src": [2.2, 2.6, 1.5], "lis": [4.8, 2.9, 1.6]},
    "control_room": {"dims": [5.0, 4.2, 2.8], "absorption": {"low": 0.45, "mid": 0.60, "high": 0.65},
                     "src": [1.2, 2.1, 1.3], "lis": [3.4, 2.1, 1.3]},
    "hall": {"dims": [40.0, 25.0, 15.0], "absorption": {"low": 0.18, "mid": 0.22, "high": 0.30},
             "src": [10.0, 12.5, 2.0], "lis": [24.0, 11.0, 2.5]},
    "cathedral": {"dims": [80.0, 30.0, 30.0], "absorption": {"low": 0.11, "mid": 0.14, "high": 0.24},
                  "src": [15.0, 15.0, 2.0], "lis": [45.0, 13.0, 1.7]},
    "cave": {"dims": [30.0, 15.0, 12.0], "absorption": {"low": 0.08, "mid": 0.10, "high": 0.16},
             "src": [8.0, 7.0, 1.6], "lis": [17.0, 8.5, 1.7]},
    "outdoor": {"kind": "outdoor", "ground_absorption": 0.35, "crit_dist": 25.0,
                "src": [0.0, 0.0, 1.6], "lis": [3.0, 0.0, 1.7],
                "slaps": [[0.105, 0.30], [0.185, 0.20], [0.27, 0.14], [0.43, 0.08]]},
    "forest": {"kind": "forest", "ground_absorption": 0.6, "crit_dist": 9.0,
               "src": [0.0, 0.0, 1.6], "lis": [3.0, 0.0, 1.7],
               "rt60": {"low": 0.5, "mid": 1.1, "high": 1.4}, "scatterers": 420},
    "underwater": {"kind": "underwater", "dims": [14.0, 9.0, 6.0],
                   "absorption": {"low": 0.05, "mid": 0.15, "high": 0.40},
                   "src": [4.0, 4.0, 3.0], "lis": [9.0, 5.0, 3.0], "crit_dist": 3.0,
                   "lowpass_hz": 900.0, "mod_hz": 0.27, "mod_ms": 1.6},
    "space": {"kind": "space", "shimmer": False},
}

WORLD_ROOMS = {
    # space-flight worlds
    "cabin": "capsule", "control": "control_room", "pad": "outdoor", "ignite": "outdoor",
    "ascent": "outdoor", "sky": "outdoor", "gforce": "capsule", "orbit": "space",
    "dock": "capsule", "desire": "hall",
    # story worlds
    "home": "small_room", "terrace": "outdoor", "ocean": "outdoor", "crowd": "hall",
    "abyss": "cave", "galaxy": "space", "hall": "cathedral", "history": "hall",
    "sirens": "underwater",
}


def _resolve_room(room) -> dict:
    if room is None:
        room = "studio"
    if isinstance(room, str):
        name = room
        if name not in ROOM_PRESETS and name in WORLD_ROOMS:
            name = WORLD_ROOMS[name]
        if name not in ROOM_PRESETS:
            raise ValueError(f"unknown room preset {room!r}; known: {sorted(ROOM_PRESETS)}")
        spec = json.loads(json.dumps(ROOM_PRESETS[name]))
        spec["name"] = name
        return spec
    if isinstance(room, dict):
        base = {}
        if "preset" in room:
            base = _resolve_room(room["preset"])
        spec = json.loads(json.dumps(base))
        spec.update(json.loads(json.dumps(room)))
        spec.setdefault("kind", base.get("kind", "shoebox"))
        spec.setdefault("name", room.get("preset", "custom"))
        return spec
    raise TypeError("room must be a preset name or dict")


def _absorb(spec):
    a = spec.get("absorption", {"low": 0.2, "mid": 0.25, "high": 0.3})
    if isinstance(a, (int, float)):
        a = {"low": a, "mid": a, "high": a}
    return np.clip(np.array([a.get("low", 0.2), a.get("mid", 0.25), a.get("high", 0.3)], float),
                   0.01, 0.99)


def _room_acoustics(spec, c=C_AIR):
    dims = np.array(spec.get("dims", [6.0, 5.0, 3.0]), float)
    Lx, Ly, Lz = dims
    V = Lx * Ly * Lz
    S = 2.0 * (Lx * Ly + Lx * Lz + Ly * Lz)
    alpha = _absorb(spec)
    air = np.array([0.0, 0.0005, 0.0025]) * (1.0 if c == C_AIR else 0.0)  # m^-1 (power)
    A = S * alpha + 4.0 * air * V
    rt = 0.161 * V / A * (C_AIR / c)      # Sabine, scaled for medium speed
    if isinstance(spec.get("rt60"), dict):
        r = spec["rt60"]
        rt = np.array([r.get("low", rt[0]), r.get("mid", rt[1]), r.get("high", rt[2])], float)
    rt = np.clip(rt, 0.05, 12.0)
    rc = spec.get("crit_dist")
    if rc is None:
        rc = 0.057 * math.sqrt(V / max(rt[1], 0.05))
    return dims, V, S, alpha, rt, float(rc)


_XO = (280.0, 3500.0)


def _band_masks(nfft, sr):
    """Three complementary (sum = 1) log-frequency masks for rfft bins."""
    f = np.fft.rfftfreq(nfft, 1.0 / sr)
    lf = np.log2(np.maximum(f, 1.0))

    def ramp(fc, width_oct=1.0):
        u = (lf - (math.log2(fc) - width_oct / 2)) / width_oct
        return 0.5 - 0.5 * np.cos(np.pi * np.clip(u, 0, 1))
    r1, r2 = ramp(_XO[0]), ramp(_XO[1])
    return np.stack([1 - r1, r1 * (1 - r2), r2])


def _add_impulses(buf, t_samp, amp):
    """Linear-split fractional impulses into 1-D buffer."""
    t_samp = np.asarray(t_samp, float)
    amp = np.asarray(amp, float)
    ok = (t_samp >= 0) & (t_samp < len(buf) - 1)
    t_samp, amp = t_samp[ok], amp[ok]
    i = np.floor(t_samp).astype(np.int64)
    f = t_samp - i
    np.add.at(buf, i, amp * (1 - f))
    np.add.at(buf, i + 1, amp * f)


def _image_sources(dims, src, lis, order=3):
    rng = range(-order - 1, order + 2)
    pts, cnt = [], []
    for nx in rng:
        for px in (0, 1):
            ox = abs(nx - px) + abs(nx)
            if ox > order:
                continue
            x = (1 - 2 * px) * src[0] + 2 * nx * dims[0]
            for ny in rng:
                for py in (0, 1):
                    oy = abs(ny - py) + abs(ny)
                    if ox + oy > order:
                        continue
                    y = (1 - 2 * py) * src[1] + 2 * ny * dims[1]
                    for nz in rng:
                        for pz in (0, 1):
                            oz = abs(nz - pz) + abs(nz)
                            o = ox + oy + oz
                            if o > order or o == 0:
                                continue
                            z = (1 - 2 * pz) * src[2] + 2 * nz * dims[2]
                            pts.append((x, y, z))
                            cnt.append(o)
    return np.array(pts, float), np.array(cnt, int)


def _shoebox_bands(spec, sr, rng, c=C_AIR):
    dims, V, S, alpha, rt, rc = _room_acoustics(spec, c)
    src = np.array(spec.get("src", dims * [0.35, 0.5, 0.45]), float)
    lis = np.array(spec.get("lis", dims * [0.65, 0.45, 0.5]), float)
    src = np.clip(src, 0.05, dims - 0.05)
    lis = np.clip(lis, 0.05, dims - 0.05)
    d_direct = max(float(np.linalg.norm(src - lis)), 0.1)
    length = int(min(12.0, max(0.25, 1.15 * rt.max())) * sr)
    bands = np.zeros((3, 2, length))
    beta = np.sqrt(1.0 - alpha)                         # pressure reflection per band
    pts, order = _image_sources(dims, src, lis, int(spec.get("order", 3)))
    ears = [lis + [0.0, 0.09, 0.0], lis - [0.0, 0.09, 0.0]]
    first_t, mix_t = [], []
    for ch, ear in enumerate(ears):
        vec = pts - ear
        dist = np.linalg.norm(vec, axis=1)
        tt = (dist - d_direct) / c                     # t = 0 at direct arrival
        tt = np.maximum(tt, 0.0) + spec.get("predelay_ms", 0.0) * 1e-3
        # crude ear directivity: favour images on this ear's side
        side = (1 if ch == 0 else -1) * vec[:, 1] / np.maximum(dist, 1e-6)
        dirg = 0.8 + 0.2 * side
        for b in range(3):
            amp = (beta[b] ** order) / np.maximum(dist, 0.1) * dirg
            amp *= np.where(rng.random(len(amp)) < 0.5, 1.0, 0.92)   # mild diffusion jitter
            _add_impulses(bands[b, ch], tt * sr, amp)
        first_t.append(tt.min())
        mix_t.append(np.median(tt[order == order.max()]))
    t0 = float(min(first_t))
    t1 = float(max(np.mean(mix_t), t0 + 0.004))
    t = np.arange(length) / sr
    sigma0 = math.sqrt(4.0 * math.pi * c / (V * sr))   # statistical tail level (image density)
    onset = _smoothstep((t - t0) / max(t1 - t0, 1e-4))
    for ch in range(2):
        noise = rng.standard_normal(length)
        for b in range(3):
            env = sigma0 * np.exp(-6.9078 * t / rt[b]) * onset
            bands[b, ch] += noise * env
    info = {"kind": spec.get("kind", "shoebox"), "rt60": rt.tolist(), "volume": V,
            "surface": S, "crit_dist": rc, "direct_dist": d_direct,
            "predelay_s": t0, "mixing_s": t1}
    return bands, info


def _ground_reflection(spec, d_src):
    hs = float(spec.get("src", [0, 0, 1.6])[2])
    hl = float(spec.get("lis", [0, 0, 1.7])[2])
    direct = math.hypot(d_src, hs - hl)
    refl = math.hypot(d_src, hs + hl)
    g = math.sqrt(1.0 - float(spec.get("ground_absorption", 0.35))) * direct / refl
    return (refl - direct) / C_AIR, g


def _open_air_bands(spec, sr, rng):
    kind = spec["kind"]
    src = np.array(spec.get("src", [0, 0, 1.6]), float)
    lis = np.array(spec.get("lis", [3, 0, 1.7]), float)
    d = max(float(np.linalg.norm((src - lis)[:2])), 0.5)
    if kind == "outdoor":
        length = int(0.9 * sr)
        rt = np.array([0.3, 0.25, 0.2])
    else:
        rtd = spec.get("rt60", {"low": 0.5, "mid": 1.1, "high": 1.4})
        rt = np.array([rtd["low"], rtd["mid"], rtd["high"]], float)
        length = int(1.2 * rt.max() * sr)
    bands = np.zeros((3, 2, length))
    tg, gg = _ground_reflection(spec, d)
    band_g_ground = np.array([1.0, 0.95, 0.8]) * gg
    for ch in range(2):
        for b in range(3):
            _add_impulses(bands[b, ch], [tg * sr + ch * 0.2], [band_g_ground[b]])
    if kind == "outdoor":
        for k, (ts, a) in enumerate(spec.get("slaps", [])):
            for ch in range(2):
                n_burst = int(0.012 * sr)
                tt = ts * sr + (ch * 0.0017 * sr) + rng.random(24) * n_burst
                env = np.exp(-np.linspace(0, 4, 24))
                aa = a * env * rng.choice([-1, 1], 24) * 0.45
                for b, bg in enumerate((1.0, 0.75, 0.35)):   # distance soaks highs
                    _add_impulses(bands[b, ch], tt, aa * bg)
        info = {"kind": kind, "rt60": rt.tolist(), "crit_dist": float(spec.get("crit_dist", 25.0)),
                "predelay_s": tg}
        return bands, info
    # forest: sparse cloud of scattering trunks, density rising then decaying
    nscat = int(spec.get("scatterers", 400))
    for ch in range(2):
        r = rng.random(nscat)
        ts = 0.008 + (r ** 1.6) * rt.max() * 0.9
        sgn = rng.choice([-1.0, 1.0], nscat)
        base = 0.22 * sgn * (0.5 + rng.random(nscat))
        for b in range(3):
            amp = base * np.exp(-6.9078 * ts / rt[b]) * (0.55, 0.85, 1.0)[b]
            _add_impulses(bands[b, ch], ts * sr, amp)
    info = {"kind": kind, "rt60": rt.tolist(), "crit_dist": float(spec.get("crit_dist", 9.0)),
            "predelay_s": tg}
    return bands, info


def _combine_bands(bands, sr):
    length = bands.shape[-1]
    nfft = _next_pow2(length)
    masks = _band_masks(nfft, sr)
    out = np.zeros((length, 2))
    for ch in range(2):
        spec = np.zeros(nfft // 2 + 1, complex)
        for b in range(3):
            spec += np.fft.rfft(bands[b, ch], nfft) * masks[b]
        out[:, ch] = np.fft.irfft(spec, nfft)[:length]
    return out


def _lowpass_ir(ir, sr, fc, steep=3):
    nfft = _next_pow2(len(ir) * 2)
    f = np.fft.rfftfreq(nfft, 1.0 / sr)
    H = 1.0 / (1.0 + (f / fc) ** (2 * steep))
    out = np.fft.irfft(np.fft.rfft(ir, nfft, axis=0) * H[:, None], nfft, axis=0)
    return out[:len(ir)]


_IR_CACHE: dict = {}


def make_ir(sr: int, room, seed: int = 0, return_info: bool = False):
    """Build a stereo wet impulse response (n, 2), float32, unit energy per
    channel (direct sound excluded; t=0 is the direct arrival).

    ``room``: preset name (see ROOM_PRESETS / WORLD_ROOMS) or dict
    {dims:[L,W,H], absorption:{low,mid,high}, src:[x,y,z], lis:[x,y,z],
     kind, rt60 (override), crit_dist, predelay_ms, order, shimmer,...}.
    Shoebox rooms: image-source early reflections (order 3) + exponentially
    decaying noise tail with 3-band Sabine RT60. 'outdoor': ground reflection +
    sparse far slaps. 'forest': sparse scattering cloud. 'underwater': water
    sound speed, heavy low-pass. 'space': near-identity IR (delta), optional
    faint shimmer tail.
    """
    spec = _resolve_room(room)
    key = (sr, json.dumps(spec, sort_keys=True), seed)
    if key in _IR_CACHE:
        ir, info = _IR_CACHE[key]
        return (ir.copy(), dict(info)) if return_info else ir.copy()
    rng = np.random.default_rng(seed)
    kind = spec.get("kind", "shoebox")
    if kind == "space":
        n = int(3.0 * sr) if spec.get("shimmer") else 64
        ir = np.zeros((n, 2))
        ir[0, :] = 1.0
        if spec.get("shimmer"):
            t = np.arange(n) / sr
            noise = rng.standard_normal((n, 2))
            nfft = _next_pow2(n)
            f = np.fft.rfftfreq(nfft, 1.0 / sr)
            band = np.exp(-0.5 * ((np.log2(np.maximum(f, 1)) - math.log2(6000)) / 0.6) ** 2)
            noise = np.fft.irfft(np.fft.rfft(noise, nfft, axis=0) * band[:, None], nfft, axis=0)[:n]
            env = np.exp(-6.9078 * t / 2.8) * _smoothstep(t / 0.4)
            tail = noise * env[:, None]
            tail *= 0.06 / max(np.sqrt((tail ** 2).sum(0).mean()), 1e-12)
            ir += tail
        info = {"kind": "space", "rt60": [0.0, 0.0, 0.0], "crit_dist": float("inf"),
                "shimmer": bool(spec.get("shimmer"))}
        ir = ir.astype(np.float32)
        _IR_CACHE[key] = (ir, info)
        return (ir.copy(), dict(info)) if return_info else ir.copy()
    if kind in ("outdoor", "forest"):
        bands, info = _open_air_bands(spec, sr, rng)
    elif kind == "underwater":
        bands, info = _shoebox_bands(spec, sr, rng, c=C_WATER)
    else:
        bands, info = _shoebox_bands(spec, sr, rng)
    ir = _combine_bands(bands, sr)
    if kind == "underwater":
        ir = _lowpass_ir(ir, sr, float(spec.get("lowpass_hz", 900.0)))
    # fade the last 5 % to avoid truncation clicks, then unit energy
    nf = max(16, len(ir) // 20)
    ir[-nf:] *= np.linspace(1, 0, nf)[:, None]
    e = np.sqrt((ir ** 2).sum(0).mean())
    if e > 0:
        ir /= e
    info["name"] = spec.get("name")
    ir = ir.astype(np.float32)
    _IR_CACHE[key] = (ir, info)
    return (ir.copy(), dict(info)) if return_info else ir.copy()


def rt60_estimate(ir, sr: int) -> float:
    """Broadband RT60 by Schroeder backward integration (T20 fit, -5..-25 dB,
    falls back to EDT-style fit for short or sparse IRs)."""
    ir = np.asarray(ir, float)
    if ir.ndim == 2:
        e = (ir ** 2).mean(1)
    else:
        e = ir ** 2
    edc = np.cumsum(e[::-1])[::-1]
    if edc[0] <= 0:
        return 0.0
    db = 10 * np.log10(np.maximum(edc / edc[0], 1e-30))
    for lo, hi in ((-5, -25), (-1, -11)):
        idx = np.nonzero((db <= lo) & (db >= hi))[0]
        if len(idx) > 8:
            t = idx / sr
            slope = np.polyfit(t, db[idx], 1)[0]
            if slope < 0:
                return float(-60.0 / slope)
    return float(len(ir) / sr)


def _fftconv(x1d, ir, out_len=None):
    """Mono-in, (k-channel)-out overlap-add FFT convolution in blocks.
    x1d: (N,), ir: (M,) or (M,k). Returns (out_len, k)."""
    x1d = np.asarray(x1d, np.float64)
    ir = np.asarray(ir, np.float64)
    if ir.ndim == 1:
        ir = ir[:, None]
    N, M = len(x1d), len(ir)
    if out_len is None:
        out_len = N + M - 1
    nfft = max(1 << 14, _next_pow2(2 * M))
    blk = nfft - M + 1
    H = np.fft.rfft(ir, nfft, axis=0)                        # (bins,k)
    out = np.zeros((max(out_len, 0) + nfft, ir.shape[1]))
    for s in range(0, min(N, out_len), blk):
        seg = x1d[s:s + blk]
        if not seg.any():
            continue
        Y = np.fft.irfft(np.fft.rfft(seg, nfft)[:, None] * H, nfft, axis=0)
        out[s:s + nfft] += Y
    return out[:out_len]


def _mix_gains(info, distance, wet):
    if wet is not None:
        w = float(np.clip(wet, 0.0, 1.0))
        return math.cos(w * math.pi / 2), math.sin(w * math.pi / 2)
    rc = info.get("crit_dist", 3.0)
    if not np.isfinite(rc):
        return 1.0, 0.0
    drr = (rc / max(float(distance), 0.05)) ** 2      # direct-to-reverberant energy
    p = drr / (1.0 + drr)
    return math.sqrt(p), math.sqrt(1.0 - p)


def _modulate(y, sr, spec, t0_samples=0):
    """Slow pitch wobble (underwater) via a modulated delay, absolute-time LFO."""
    hz = float(spec.get("mod_hz", 0.0))
    ms = float(spec.get("mod_ms", 0.0))
    if hz <= 0 or ms <= 0:
        return y
    n = len(y)
    t = (np.arange(n) + t0_samples) / sr
    out = np.empty_like(y)
    for ch in range(y.shape[1]):
        lfo = 0.5 + 0.5 * np.sin(2 * math.pi * hz * t + ch * 1.3) * 0.7 \
            + 0.15 * np.sin(2 * math.pi * hz * 2.37 * t + ch)
        out[:, ch] = _vdelay(y[:, ch], ms * 1e-3 * sr * lfo + 2.0)
    return out


def _render_room(xseg, sr, room, distance, wet, t0_samples, out_len):
    """Return (out_len, 2) float64 = dry+wet render of segment input."""
    spec = _resolve_room(room)
    ir, info = make_ir(sr, spec, return_info=True)
    xseg = np.asarray(xseg, np.float64)
    kind = spec.get("kind", "shoebox")
    out = np.zeros((out_len, 2))
    n = min(len(xseg), out_len)
    if kind == "space":
        out[:n] += xseg[:n]
        if info.get("shimmer"):
            m = 0.5 * (xseg[:, 0] + xseg[:, 1])
            out += _fftconv(m, ir[1:], out_len)  # tail only (delta already added)
        return out
    gd, gw = _mix_gains(info, distance, wet)
    dry = xseg
    if kind == "underwater":
        dry = _lp_channels(dry, sr, float(spec.get("lowpass_hz", 900.0)) * 1.4, order=2)
    out[:n] += gd * dry[:n]
    m = 0.5 * (xseg[:, 0] + xseg[:, 1])
    out += gw * _fftconv(m, ir, out_len)
    if kind == "underwater":
        out = _modulate(out, sr, spec, t0_samples)
    return out


def reverb(x, sr: int, room="studio", distance: float = 2.0, wet=None,
           keep_tail: bool = False):
    """Convolution reverb in a room/preset. With ``wet=None`` the dry/wet
    balance follows the direct-to-reverberant ratio (crit_dist / distance)^2;
    otherwise ``wet`` in 0..1 is a constant-power mix."""
    x = _as_stereo(x)
    spec = _resolve_room(room)
    ir = make_ir(sr, spec)
    out_len = len(x) + (len(ir) if keep_tail else 0)
    y = _render_room(x, sr, spec, distance, wet, 0, out_len)
    return _f32(y)


def _gate(t, b_left, b_right, xf):
    """Amplitude-complementary raised-cosine gate between boundaries."""
    def ramp(tc):
        if tc is None:
            return np.ones_like(t)
        if xf <= 0:
            return (t >= tc).astype(float)
        u = (t - (tc - xf / 2)) / xf
        return 0.5 - 0.5 * np.cos(np.pi * np.clip(u, 0, 1))
    g = ramp(b_left)
    if b_right is not None:
        g = g * (1.0 - ramp(b_right))
    return g


def context_reverb(x, sr: int, segments, crossfade: float = 0.25):
    """Scene-aware reverb. ``segments`` = [{start, end, room, distance, wet?}].
    Each room renders its own wet path from its (crossfaded) slice of input and
    its tail keeps ringing after the cut, so rooms overlap naturally."""
    x = _as_stereo(x).astype(np.float64)
    N = len(x)
    if not segments:
        return _f32(x)
    segs = sorted([dict(s) for s in segments], key=lambda s: float(s.get("start", 0.0)))
    merged = []
    for s in segs:
        s.setdefault("distance", 2.0)
        s.setdefault("wet", None)
        if merged and merged[-1]["room"] == s["room"] and \
                merged[-1]["distance"] == s["distance"] and merged[-1]["wet"] == s["wet"]:
            merged[-1]["end"] = max(float(merged[-1]["end"]), float(s.get("end", 0.0)))
        else:
            merged.append(s)
    bounds = [0.5 * (float(merged[k]["end"]) + float(merged[k + 1]["start"]))
              for k in range(len(merged) - 1)]
    out = np.zeros((N, 2))
    for k, s in enumerate(merged):
        bl = bounds[k - 1] if k > 0 else None
        br = bounds[k] if k < len(bounds) else None
        a = 0 if bl is None else max(0, int((bl - crossfade / 2) * sr) - 1)
        b = N if br is None else min(N, int((br + crossfade / 2) * sr) + 2)
        if b <= a:
            continue
        t = np.arange(a, b) / sr
        g = _gate(t, bl, br, crossfade)
        xs = x[a:b] * g[:, None]
        out_len = N - a
        out[a:] += _render_room(xs, sr, s["room"], s["distance"], s["wet"], a, out_len)
    return _f32(out)


def segments_from_shotlist(path, default_room: str = "studio", distance: float = 2.0):
    """Read a shotlist JSON {fps, frames:[{shot:{world}}]} and return context
    segments, merging consecutive frames that share a world."""
    with open(path) as f:
        data = json.load(f)
    fps = float(data.get("fps", 30)) or 30.0
    frames = data.get("frames", []) or []

    def world_of(fr):
        if not isinstance(fr, dict):
            return None
        shot = fr.get("shot")
        if isinstance(shot, dict) and shot.get("world") is not None:
            return shot.get("world")
        return fr.get("world")

    def seg(w, i0, i1):
        room = WORLD_ROOMS.get(w, w if w in ROOM_PRESETS else default_room)
        return {"start": i0 / fps, "end": i1 / fps, "room": room, "world": w,
                "distance": distance}

    segs = []
    cur, start = None, 0
    for i, fr in enumerate(frames):
        w = world_of(fr)
        if i == 0:
            cur = w
            continue
        if w != cur:
            segs.append(seg(cur, start, i))
            cur, start = w, i
    if frames:
        segs.append(seg(cur, start, len(frames)))
    return segs


# ----------------------------------------------------------------------------
# 5. phaser
# ----------------------------------------------------------------------------
_PHASER_CACHE: dict = {}


def _phaser_tables(sr, stages, feedback, mix, fmin, fmax, levels, B):
    key = (sr, stages, round(feedback, 4), round(mix, 4), round(fmin, 2), round(fmax, 2), levels, B)
    if key in _PHASER_CACHE:
        return _PHASER_CACHE[key]
    systems = []
    for v in np.linspace(0.0, 1.0, levels):
        fc = fmin * (fmax / fmin) ** v
        w = math.tan(math.pi * min(fc, 0.45 * sr) / sr)
        a = (w - 1.0) / (w + 1.0)

        def step(s, xin, a=a):
            v_ = s[:stages].copy()
            wprev = s[stages]
            u = xin + feedback * wprev
            for k in range(stages):
                y = a * u + v_[k]
                v_[k] = u - a * y
                u = y
            ns = np.concatenate([v_, [u]])
            return ns, (1.0 - mix) * xin + mix * u
        systems.append(_ss_from_step(step, stages + 1))
    tabs = _ss_tables(systems, B)
    _PHASER_CACHE[key] = tabs
    return tabs


def phaser(x, sr: int, rate_hz: float = 0.3, depth: float = 0.7, stages: int = 6,
           feedback: float = 0.4, mix: float = 0.5, fmin: float = 180.0,
           fmax: float = 4200.0, stereo_phase: float = math.pi / 2):
    """Classic all-pass phaser: ``stages`` first-order all-pass sections with a
    sine LFO sweeping their break frequency (log scale), feedback around the
    chain, and wet/dry ``mix`` (0.5 = deepest notches). Coefficients are held
    per 128-sample block and the recursion is solved exactly per block in
    state-space form (vectorised numpy)."""
    x = _as_stereo(x).astype(np.float64)
    B, levels = 128, 192
    depth = float(np.clip(depth, 0.0, 1.0))
    feedback = float(np.clip(feedback, -0.95, 0.95))
    top = fmin * (fmax / fmin) ** depth
    tabs = _phaser_tables(sr, int(stages), feedback, float(mix), fmin, max(top, fmin * 1.01),
                          levels, B)
    nb = (len(x) + B - 1) // B
    tb = (np.arange(nb) * B + B / 2) / sr
    out = np.empty_like(x)
    for ch in range(2):
        lfo = 0.5 - 0.5 * np.cos(2 * math.pi * rate_hz * tb + ch * stereo_phase)
        idx = np.rint(lfo * (levels - 1)).astype(np.int64)
        out[:, ch] = _ss_filter(x[:, ch], tabs, idx, B)
    return _f32(out)


# ----------------------------------------------------------------------------
# 6. chain
# ----------------------------------------------------------------------------
def process(x, sr: int, cfg: dict):
    """Apply cfg in order: reverb/context -> pan -> widen -> phaser -> limiter.

    cfg keys (all optional):
      context: list of segments, or path to a shotlist JSON
      context_crossfade: seconds (default 0.25)
      reverb:  preset name, or {room, distance, wet}
      pan:     list of keys, or {keys, itd, head_shadow, doppler, ...}
      widen:   number (width) or {width, haas_ms, bass_mono_hz}
      phaser:  True or {rate_hz, depth, stages, feedback, mix}
      limit:   bool (default True)
    """
    x = _as_stereo(x)
    cfg = cfg or {}
    if cfg.get("context"):
        segs = cfg["context"]
        if isinstance(segs, str):
            segs = segments_from_shotlist(segs, distance=cfg.get("distance", 2.0))
        x = context_reverb(x, sr, segs, crossfade=cfg.get("context_crossfade", 0.25))
    elif cfg.get("reverb"):
        r = cfg["reverb"]
        if isinstance(r, str) or (isinstance(r, dict) and "dims" in r):
            r = {"room": r}
        x = reverb(x, sr, r.get("room", "studio"), distance=r.get("distance", 2.0),
                   wet=r.get("wet"))
    if cfg.get("pan"):
        p = cfg["pan"]
        if isinstance(p, list):
            p = {"keys": p}
        p = dict(p)
        keys = p.pop("keys")
        x = pan_track(x, sr, keys, **p)
    w = cfg.get("widen")
    if w is not None and w is not False:
        if isinstance(w, (int, float)):
            w = {"width": float(w)}
        x = widen(x, sr, **w)
    ph = cfg.get("phaser")
    if ph:
        x = phaser(x, sr, **(ph if isinstance(ph, dict) else {}))
    if cfg.get("limit", True):
        x = soft_limit(x)
    return _f32(x)


# ----------------------------------------------------------------------------
# 7. CLI
# ----------------------------------------------------------------------------
def main(argv=None):
    ap = argparse.ArgumentParser(prog="playplay-studio scene audio",
                                 description="Audio effects for scene-render")
    ap.add_argument("inp")
    ap.add_argument("out")
    ap.add_argument("--widen", type=float, default=None, help="stereo width 0..2")
    ap.add_argument("--haas", type=float, default=0.0, help="Haas delay ms")
    ap.add_argument("--bass-mono", type=float, default=120.0)
    ap.add_argument("--room", default=None, help="reverb preset/world name")
    ap.add_argument("--distance", type=float, default=2.0)
    ap.add_argument("--wet", type=float, default=None)
    ap.add_argument("--context", default=None, help="shotlist JSON for context reverb")
    ap.add_argument("--pan", default=None, help="JSON file with pan keys")
    ap.add_argument("--doppler", action="store_true")
    ap.add_argument("--phaser", action="store_true")
    ap.add_argument("--phaser-rate", type=float, default=0.3)
    ap.add_argument("--no-limit", action="store_true")
    a = ap.parse_args(argv)

    t0 = time.time()
    x, sr = load(a.inp)
    cfg: dict = {"limit": not a.no_limit}
    if a.context:
        cfg["context"] = segments_from_shotlist(a.context, distance=a.distance)
    elif a.room:
        cfg["reverb"] = {"room": a.room, "distance": a.distance, "wet": a.wet}
    if a.pan:
        with open(a.pan) as f:
            pk = json.load(f)
        if isinstance(pk, dict):
            pk = dict(pk)
        else:
            pk = {"keys": pk}
        if a.doppler:
            pk["doppler"] = True
        cfg["pan"] = pk
    if a.widen is not None or a.haas:
        cfg["widen"] = {"width": a.widen if a.widen is not None else 1.0,
                        "haas_ms": a.haas, "bass_mono_hz": a.bass_mono}
    if a.phaser:
        cfg["phaser"] = {"rate_hz": a.phaser_rate}
    y = process(x, sr, cfg)
    save(a.out, y, sr, limit=False)
    print(f"{a.out}: {len(y) / sr:.2f}s processed in {time.time() - t0:.2f}s "
          f"(peak {np.abs(y).max():.3f})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
