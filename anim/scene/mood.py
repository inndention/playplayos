# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Mood-based colour grading.

Three ways to pick a grade:
  grade('awe')                                  a named mood
  grade({'joy': .7, 'nostalgia': .3})           a blend of moods
  grade({'valence': .6, 'arousal': -.2})        a point on the mood circle (valence = unhappy..happy,
                                                arousal = calm..excited), blended from the nearest moods
AutoGrade adds the automatic part: it reads the audio (loudness -> arousal, brightness -> valence) and the
frame itself (average brightness -> exposure, colour cast -> white balance) and moves smoothly from frame
to frame so the grade never jumps.

export_cube(params, path) writes the display part of a grade as a 33-point .cube LUT.
"""
import math, json
import numpy as np

KEYS_V3 = ('wb', 'lift', 'gamma', 'gain', 'shadow_tint', 'high_tint')
NEUTRAL = dict(exposure=1., wb=(1, 1, 1), contrast=1., pivot=.45, sat=1., vibrance=0., lift=(0, 0, 0), gamma=(1, 1, 1),
               gain=(1, 1, 1), shadow_tint=(1, 1, 1), high_tint=(1, 1, 1), split_bal=0., bloom=.55, halation=0.,
               toe=0., vignette=.55, grain=.03)

# (valence, arousal) place each mood on the circle; values are deltas from NEUTRAL.
MOODS = {
    'neutral':    ((0., 0.), {}),
    'joy':        ((.8, .5), dict(wb=(1.06, 1.0, .92), sat=1.18, vibrance=.25, contrast=1.06, lift=(.02, .015, 0), gain=(1.03, 1.01, .97), bloom=.7)),
    'euphoria':   ((.7, .95), dict(sat=1.35, vibrance=.4, contrast=1.12, shadow_tint=(.95, .85, 1.15), high_tint=(1.08, .98, 1.05), bloom=.95, halation=.25)),
    'awe':        ((.45, .6), dict(shadow_tint=(.85, 1.0, 1.12), high_tint=(1.1, 1.02, .88), contrast=1.1, sat=1.08, bloom=.9, exposure=1.05)),
    'romance':    ((.6, .1), dict(wb=(1.08, .98, .95), high_tint=(1.08, .95, 1.0), contrast=.92, sat=1.05, bloom=.85, halation=.45, toe=.03)),
    'calm':       ((.45, -.65), dict(wb=(.96, 1.0, 1.04), contrast=.9, sat=.9, shadow_tint=(.95, 1.02, 1.04), toe=.02, vignette=.35)),
    'nostalgia':  ((.25, -.35), dict(wb=(1.07, 1.02, .88), sat=.78, contrast=.88, toe=.07, high_tint=(1.06, 1.02, .9), shadow_tint=(1.0, .96, 1.02), grain=.06, halation=.2)),
    'melancholy': ((-.6, -.55), dict(wb=(.93, .98, 1.08), sat=.68, contrast=.92, lift=(0, .01, .03), toe=.04, gain=(.96, .98, 1.0), exposure=.9, vignette=.7)),
    'tension':    ((-.5, .7), dict(shadow_tint=(.88, 1.06, 1.0), high_tint=(1.02, 1.04, .94), contrast=1.22, sat=.82, gamma=(.95, .97, .95), vignette=.8, grain=.05)),
    'dread':      ((-.85, .35), dict(wb=(1.04, .92, .9), sat=.6, contrast=1.3, gamma=(.88, .86, .86), shadow_tint=(1.1, .85, .85), exposure=.8, vignette=1.0, grain=.07)),
    'anger':      ((-.7, .9), dict(wb=(1.12, .95, .85), sat=1.15, contrast=1.3, shadow_tint=(1.15, .9, .8), high_tint=(1.08, .98, .85), bloom=.8, vignette=.85)),
    'mystery':    ((-.15, -.1), dict(wb=(.92, .98, 1.1), shadow_tint=(.85, .95, 1.2), high_tint=(1.0, 1.0, 1.05), contrast=1.08, sat=.85, exposure=.85, vignette=.9)),
}


def _add(base, delta, w):
    out = dict(base)
    for k, v in delta.items():
        n = NEUTRAL[k]
        if isinstance(n, tuple):
            out[k] = tuple(out[k][i] + (v[i] - n[i]) * w for i in range(3))
        else:
            out[k] = out[k] + (v - n) * w
    return out


def blend(weights):
    """weights: {'mood': weight}. Returns a full parameter dict."""
    tot = sum(max(0., w) for w in weights.values()) or 1.
    out = dict(NEUTRAL)
    for name, w in weights.items():
        out = _add(out, MOODS[name][1], max(0., w) / tot)
    return out


def from_circle(valence, arousal, intensity=1.):
    """Blend the moods nearest a (valence, arousal) point, inverse-distance weighted."""
    ws = {}
    for name, ((v, a), _) in MOODS.items():
        d = math.hypot(v - valence, a - arousal)
        ws[name] = 1. / (d * d + .02) ** 1.5
    top = sorted(ws.items(), key=lambda kv: -kv[1])[:3]
    p = blend(dict(top))
    return scale(p, intensity)


def scale(p, k):
    """k=0 neutral, 1 full look, >1 stronger."""
    out = {}
    for key, n in NEUTRAL.items():
        v = p.get(key, n)
        out[key] = tuple(n[i] + (v[i] - n[i]) * k for i in range(3)) if isinstance(n, tuple) else n + (v - n) * k
    return out


def grade(spec, intensity=1.):
    if spec is None:
        return dict(NEUTRAL)
    if isinstance(spec, str):
        return scale(blend({spec: 1.}), intensity)
    if 'valence' in spec or 'arousal' in spec:
        return from_circle(spec.get('valence', 0.), spec.get('arousal', 0.), spec.get('intensity', intensity))
    return scale(blend(spec), intensity)


class AutoGrade:
    """Automatic, smoothed grade.

    update(frame_stats, audio=None, mood=None, dt=1/30) -> params
      frame_stats: dict(mean_log_lum=..., mean_rgb=(r,g,b)) measured from the rendered frame (the renderer
                   does this from the smallest mip level, so it costs nothing).
      audio: dict(env=0..1.5, hi=0..1.2, low=0..1.2) from the beat analysis, optional.
      mood: an explicit mood/blend/circle point to lean on; the audio then moves it around that point.
    """
    def __init__(self, key=.18, adapt=1.5, wb_strength=.5, audio_strength=.6):
        self.key, self.adapt, self.wbk, self.ak = key, adapt, wb_strength, audio_strength
        self.exp = 1.; self.wb = np.ones(3); self.va = np.zeros(2); self.first = True

    def update(self, stats, audio=None, mood=None, dt=1 / 30):
        a = 1. - math.exp(-dt * self.adapt) if not self.first else 1.
        target_exp = self.key / max(math.exp(stats.get('mean_log_lum', math.log(self.key))), 1e-4)
        target_exp = min(max(target_exp, .35), 3.)
        self.exp += (target_exp - self.exp) * a
        m = np.array(stats.get('mean_rgb', (1, 1, 1)), float) + 1e-4
        grey = m.mean() / m                                  # grey-world white balance, partly applied
        target_wb = np.clip(1. + (grey - 1.) * self.wbk, .8, 1.25)
        self.wb += (target_wb - self.wb) * a
        base = np.array([0., 0.])
        if isinstance(mood, dict) and ('valence' in mood or 'arousal' in mood):
            base = np.array([mood.get('valence', 0.), mood.get('arousal', 0.)])
        elif isinstance(mood, str):
            base = np.array(MOODS[mood][0])
        if audio:
            ar = np.clip(audio.get('env', .5) * 1.4 - .6 + audio.get('low', 0.) * .3, -1, 1)
            va = np.clip((audio.get('hi', .3) - audio.get('low', .3)) * 1.2, -1, 1)
            base = base * (1 - self.ak) + np.array([va, ar]) * self.ak
        self.va += (base - self.va) * a
        self.first = False
        if isinstance(mood, (str,)) or (isinstance(mood, dict) and 'valence' not in mood and 'arousal' not in mood and mood):
            p = grade(mood) if not audio else from_circle(*self.va)
        else:
            p = from_circle(*self.va)
        p = dict(p)
        p['exposure'] = p['exposure'] * self.exp
        p['wb'] = tuple(float(p['wb'][i] * self.wb[i]) for i in range(3))
        return p


def uniforms(p):
    """Grade parameters -> grade.glsl uniform values."""
    return dict(uExposure=p['exposure'], uWB=tuple(p['wb']), uContrast=p['contrast'], uPivot=p['pivot'], uSat=p['sat'],
                uVibrance=p['vibrance'], uLift=tuple(p['lift']), uGamma=tuple(p['gamma']), uGain=tuple(p['gain']),
                uShadowTint=tuple(p['shadow_tint']), uHighTint=tuple(p['high_tint']), uSplitBal=p['split_bal'],
                uBloom=p['bloom'], uHalation=p['halation'], uToe=p['toe'])


def _display_grade(col, p):
    """numpy copy of the display-referred half of grade.glsl (col: (...,3) in 0..1, already tone mapped)."""
    lw = np.array([.2126, .7152, .0722])
    l = (col @ lw)[..., None]
    def ss(a, b, x): t = np.clip((x - a) / (b - a), 0, 1); return t * t * (3 - 2 * t)
    col = col + (col * np.array(p['shadow_tint']) - col) * (1 - ss(0., .5 + p['split_bal'] * .3, l))
    col = col + (col * np.array(p['high_tint']) - col) * ss(.45 + p['split_bal'] * .3, 1., l)
    col = (col - p['pivot']) * p['contrast'] + p['pivot']
    col = np.maximum(col * np.array(p['gain']) + np.array(p['lift']) * (1 - col), 0) ** (1. / np.maximum(np.array(p['gamma']), .05))
    l = (col @ lw)[..., None]
    s = (col.max(-1) - col.min(-1))[..., None]
    col = l + (col - l) * (p['sat'] * (1 + p['vibrance'] * (1 - s)))
    col = p['toe'] + col * (1 - p['toe'])
    return np.clip(col, 0, 1)


def export_cube(p, path, size=33, title='scene-render grade'):
    """Write the display-referred grade (everything after tone mapping) as a .cube 3D LUT."""
    g = np.linspace(0, 1, size)
    b, gg, r = np.meshgrid(g, g, g, indexing='ij')        # .cube order: red changes fastest
    rgb = np.stack([r, gg, b], -1).reshape(-1, 3)
    # white balance + exposure are scene-referred; approximate them in display space for the LUT
    lin = rgb ** 2.2 * p['exposure'] * np.array(p['wb'])
    rgb = np.clip(lin, 0, 1) ** (1 / 2.2)
    out = _display_grade(rgb, p)
    with open(path, 'w') as f:
        f.write(f'TITLE "{title}"\nLUT_3D_SIZE {size}\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n')
        for row in out:
            f.write(f'{row[0]:.6f} {row[1]:.6f} {row[2]:.6f}\n')
    return path


if __name__ == '__main__':
    import sys, os
    out = sys.argv[1] if len(sys.argv) > 1 else 'luts'
    os.makedirs(out, exist_ok=True)
    for name in MOODS:
        export_cube(grade(name), os.path.join(out, f'{name}.cube'), title=name)
    print('wrote', len(MOODS), 'LUTs to', out)
