# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Fluid procedural character animation for the 20-joint rig in shaders/lib/character.glsl.

What makes it move well rather than robotically:
  * feet stay planted: footsteps are placed on the ground along the root path and the legs reach them with
    two-bone IK, so there is no foot sliding even on curves or while speeding up
  * one shared gait phase that speeds up and slows down smoothly, so walk -> run blends stay in step
  * every pose channel goes through its own critically damped spring: the head and arms lag the body a
    little and settle, which gives overlap and follow-through for free
  * clips blend by weight (walk, run, idle, wave, dance, point, crouch, look) and layer (a wave on top of a walk)
  * counter-rotation of shoulders against hips, hip sway, vertical bob, breathing, head stabilisation

Use:
  a = Animator(root_path=lambda t: (x, z, heading))
  joints = a.update(t, dt, {'walk': 1.})            # (20,3) world-space joints for shot['rigs']
"""
import math
import numpy as np

JOINTS = ['pelvis', 'spine', 'chest', 'neck', 'head', 'l_shoulder', 'l_elbow', 'l_wrist', 'r_shoulder', 'r_elbow',
          'r_wrist', 'l_hip', 'l_knee', 'l_ankle', 'r_hip', 'r_knee', 'r_ankle', 'l_toe', 'r_toe', 'nose']
J = {n: i for i, n in enumerate(JOINTS)}
BONES = [(0, 1), (1, 2), (2, 3), (3, 4), (4, 19), (2, 5), (5, 6), (6, 7), (2, 8), (8, 9), (9, 10), (0, 11), (11, 12), (12, 13),
         (0, 14), (14, 15), (15, 16), (13, 17), (16, 18)]

UPPER, FORE, THIGH, SHIN = .28, .25, .43, .43
PELVIS_H = .95
ANKLE_H = .08


def rx(a):
    c, s = math.cos(a), math.sin(a); return np.array([[1, 0, 0], [0, c, -s], [0, s, c]])


def ry(a):
    c, s = math.cos(a), math.sin(a); return np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]])


def rz(a):
    c, s = math.cos(a), math.sin(a); return np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])


def two_bone_ik(hip, target, pole, l1, l2):
    d = target - hip; dist = np.linalg.norm(d)
    dist = min(max(dist, 1e-3), l1 + l2 - 1e-4)
    dirv = d / (np.linalg.norm(d) + 1e-9)
    a = (l1 * l1 - l2 * l2 + dist * dist) / (2 * dist)
    h = math.sqrt(max(l1 * l1 - a * a, 0.))
    pv = pole - hip; pv -= dirv * np.dot(pv, dirv); pv /= np.linalg.norm(pv) + 1e-9
    knee = hip + dirv * a + pv * h
    end = hip + dirv * dist
    return knee, end


# ---------------- pose channels ----------------
CHANNELS = dict(  # name: (default, spring half-life in seconds)
    pelvis_h=(0., .05), pelvis_pitch=(0., .08), pelvis_roll=(0., .08), pelvis_twist=(0., .08), sway=(0., .08),
    spine_pitch=(0., .1), spine_roll=(0., .1), spine_twist=(0., .1),
    head_pitch=(0., .16), head_yaw=(0., .18), head_roll=(0., .16),
    l_sh_pitch=(0., .07), l_sh_abd=(.12, .08), l_elbow=(.15, .06), r_sh_pitch=(0., .07), r_sh_abd=(.12, .08), r_elbow=(.15, .06),
    crouch=(0., .12), stride=(0., .25), lift=(0., .15),
)


class Spring:
    """critically damped spring toward a moving target (half-life h)."""
    def __init__(self, x, h):
        self.x, self.v, self.h = x, 0., h

    def step(self, target, dt):
        if self.h <= 0: self.x = target; return target
        w = 2 * math.log(2) / self.h
        e = math.exp(-w * dt)
        j = self.x - target
        j2 = self.v + j * w
        self.x = target + (j + j2 * dt) * e
        self.v = (self.v - j2 * w * dt) * e
        return self.x


# ---------------- clips: each returns (channels dict, gait settings dict) ----------------
def clip_idle(t, ph):
    br = math.sin(t * 2 * math.pi * .25)
    shift = math.sin(t * 2 * math.pi * .11)
    return dict(spine_pitch=.03 * br, pelvis_roll=.03 * shift, sway=.02 * shift, head_pitch=.04 * math.sin(t * .7),
                head_yaw=.15 * math.sin(t * .31), l_sh_abd=.15 + .02 * br, r_sh_abd=.15 + .02 * br, l_elbow=.2, r_elbow=.2,
                pelvis_h=.005 * br), dict(period=1.1, stride=0., lift=0., duty=1.)


def clip_walk(t, ph):
    s = math.sin(2 * math.pi * ph); c = math.cos(2 * math.pi * ph)
    s2 = math.cos(4 * math.pi * ph)
    return dict(pelvis_h=-.03 + .022 * s2, pelvis_roll=.04 * s, sway=.025 * s, pelvis_twist=.09 * s, spine_twist=-.14 * s,
                spine_pitch=.04, l_sh_pitch=.42 * s, r_sh_pitch=-.42 * s, l_elbow=.25 + .25 * max(s, 0), r_elbow=.25 + .25 * max(-s, 0),
                l_sh_abd=.1, r_sh_abd=.1, head_pitch=-.03 * s2), dict(period=1.05, stride=1., lift=.09, duty=.6)


def clip_run(t, ph):
    s = math.sin(2 * math.pi * ph); s2 = math.cos(4 * math.pi * ph)
    return dict(pelvis_h=-.06 + .05 * s2, pelvis_roll=.05 * s, sway=.02 * s, pelvis_twist=.13 * s, spine_twist=-.2 * s,
                spine_pitch=.2, pelvis_pitch=.08, l_sh_pitch=.9 * s, r_sh_pitch=-.9 * s, l_elbow=1.45 - .2 * s, r_elbow=1.45 + .2 * s,
                l_sh_abd=.18, r_sh_abd=.18, head_pitch=-.12), dict(period=.68, stride=1., lift=.22, duty=.36)


def clip_wave(t, ph):   # layer: right arm waves
    return dict(r_sh_abd=2.55, r_sh_pitch=.25, r_elbow=.9 + .45 * math.sin(t * 2 * math.pi * 1.6),
                head_roll=.06 * math.sin(t * 3.2), head_yaw=.1), None


def clip_point(t, ph):  # layer: left arm points forward
    return dict(l_sh_pitch=1.45, l_sh_abd=.15, l_elbow=.05, head_pitch=.05), None


def clip_dance(t, ph, bpm=110.):
    b = t * bpm / 60.; s = math.sin(2 * math.pi * b); h = math.sin(math.pi * b)
    return dict(pelvis_h=-.08 + .06 * abs(h), pelvis_roll=.12 * s, sway=.08 * s, spine_roll=-.18 * s, spine_twist=.25 * math.sin(math.pi * b),
                spine_pitch=.1, l_sh_abd=1.2 + .9 * max(s, 0), r_sh_abd=1.2 + .9 * max(-s, 0), l_elbow=1.2 + .5 * s, r_elbow=1.2 - .5 * s,
                l_sh_pitch=.5 * math.cos(2 * math.pi * b), r_sh_pitch=-.5 * math.cos(2 * math.pi * b),
                head_roll=.15 * s, head_pitch=.12 * abs(h) - .05, crouch=.25 * abs(h)), dict(period=120 / bpm, stride=.0, lift=.06, duty=.5)


def clip_crouch(t, ph):
    return dict(crouch=1., spine_pitch=.45, pelvis_pitch=.2, l_sh_pitch=.6, r_sh_pitch=.6, l_elbow=.8, r_elbow=.8, head_pitch=.35), None


def clip_look(t, ph, yaw=.7, pitch=.1):  # layer: turn head and chest toward something
    return dict(head_yaw=yaw * .65, head_pitch=pitch, spine_twist=yaw * .35), None


CLIPS = dict(idle=clip_idle, walk=clip_walk, run=clip_run, wave=clip_wave, point=clip_point, dance=clip_dance,
             crouch=clip_crouch, look=clip_look)
LAYERS = {'wave', 'point', 'look', 'crouch'}   # added on top of the base motion instead of replacing it


class Animator:
    """root_path(t) -> (x, z, heading radians; heading 0 faces +z). Speed is measured from the path."""
    def __init__(self, root_path, hip_w=.1):
        self.root_path = root_path
        self.springs = {k: Spring(v[0], v[1]) for k, v in CHANNELS.items()}
        self.phase = 0.; self.t = None; self.hip_w = hip_w
        self.plants = {}   # (foot, cycle) -> plant position

    def _root(self, t):
        x, z, h = self.root_path(t); return np.array([x, 0., z]), h

    def _blend(self, t, weights):
        base = {k: 0. for k in CHANNELS}; tot = 0.; gait = dict(period=0., stride=0., lift=0., duty=0.); gw = 0.
        layers = []
        for name, w in weights.items():
            if w <= 0: continue
            fn = CLIPS[name]
            ch, g = fn(t, self.phase)
            if name in LAYERS:
                layers.append((ch, w)); continue
            for k, v in ch.items(): base[k] += v * w
            for k in gait: gait[k] += g[k] * w
            tot += w; gw += w
        if tot > 0:
            base = {k: v / tot for k, v in base.items()}
            gait = {k: v / gw for k, v in gait.items()}
        else:
            gait = dict(period=1.1, stride=0., lift=0., duty=1.)
        for k in ('l_sh_abd', 'r_sh_abd'):
            if base[k] == 0.: base[k] = CHANNELS[k][0]
        for ch, w in layers:   # layers override the channels they touch, by their weight
            for k, v in ch.items(): base[k] = base[k] * (1 - w) + v * w if k not in ('head_yaw', 'spine_twist') else base[k] + v * w
        return base, gait

    def _foot(self, t, side, gait, root_now, heading):
        """planted footstep position for this foot (side -1 left, +1 right) at time t."""
        T = max(gait['period'], .2); duty = gait['duty']
        u = (self.phase + (0. if side < 0 else .5)) % 1.
        n = math.floor(self.phase + (0. if side < 0 else .5))
        def plant(cycle):
            key = (side, cycle)
            if key not in self.plants:
                # time of mid-stance of this cycle, assuming the current period
                tm = t + ((cycle + duty * .5) - (self.phase + (0. if side < 0 else .5))) * T
                r, hh = self._root(tm)
                lat = np.array([math.cos(hh), 0, -math.sin(hh)]) * side * self.hip_w
                fwd = np.array([math.sin(hh), 0, math.cos(hh)])
                self.plants[key] = r + lat + fwd * .02
            return self.plants[key]
        if gait['stride'] < .05 or duty >= .999:
            lat = np.array([math.cos(heading), 0, -math.sin(heading)]) * side * (self.hip_w + .02)
            return root_now + lat, 0.
        if u < duty:
            return plant(n), 0.
        s = (u - duty) / (1 - duty)
        a, b = plant(n), plant(n + 1)
        e = s * s * (3 - 2 * s)
        p = a + (b - a) * e
        return p, math.sin(math.pi * s) * gait['lift']

    def update(self, t, dt, weights):
        base, gait = self._blend(t, weights)
        T = max(gait['period'], .2)
        if self.t is not None: self.phase += dt / T
        self.t = t
        ch = {k: self.springs[k].step(base[k], dt) for k in CHANNELS}
        root, heading = self._root(t)
        Ry = ry(heading)
        # pelvis
        crouch = ch['crouch']
        pel = root + np.array([0., PELVIS_H + ch['pelvis_h'] - .32 * crouch, 0.]) + Ry @ np.array([ch['sway'], 0, 0])
        R_root = Ry @ ry(ch['pelvis_twist']) @ rx(ch['pelvis_pitch']) @ rz(ch['pelvis_roll'])
        R_chest = R_root @ ry(ch['spine_twist'] - ch['pelvis_twist']) @ rx(ch['spine_pitch']) @ rz(ch['spine_roll'] - ch['pelvis_roll'] * 1.4)
        out = np.zeros((20, 3))
        out[0] = pel
        out[1] = pel + R_root @ np.array([0, .15, 0])
        out[2] = out[1] + R_chest @ np.array([0, .2, 0])
        out[3] = out[2] + R_chest @ np.array([0, .17, 0])
        # head stabilises: it partly cancels the body's bob and roll
        R_head = R_chest @ rx(-ch['spine_pitch'] * .6 - ch['pelvis_pitch'] * .5) @ ry(ch['head_yaw']) @ rx(ch['head_pitch']) @ rz(ch['head_roll'] + ch['pelvis_roll'] * .7)
        out[4] = out[3] + R_head @ np.array([0, .15, 0])
        out[19] = out[4] + R_head @ np.array([0, -.01, .12])
        for side, (s, e, w, pre) in ((-1, (5, 6, 7, 'l')), (1, (8, 9, 10, 'r'))):
            sh = out[2] + R_chest @ np.array([.19 * side, .1, 0])
            R_up = R_chest @ rx(-ch[pre + '_sh_pitch']) @ rz(ch[pre + '_sh_abd'] * side)   # + pitch swings forward
            el = sh + R_up @ np.array([0, -UPPER, 0])
            R_fore = R_up @ rx(-ch[pre + '_elbow'])   # elbows bend forward
            wr = el + R_fore @ np.array([0, -FORE, 0])
            out[s], out[e], out[w] = sh, el, wr
        # legs: IK to planted feet
        fwd = np.array([math.sin(heading), 0, math.cos(heading)])
        for side, (h, k, a, toe) in ((-1, (11, 12, 13, 17)), (1, (14, 15, 16, 18))):
            hip = pel + R_root @ np.array([self.hip_w * side, -.03, 0])
            fp, lift = self._foot(t, side, gait, root, heading)
            target = fp + np.array([0, ANKLE_H + lift, 0])
            if crouch > 0: target += fwd * .12 * crouch
            pole = hip + R_root @ np.array([0, -.2, .6]) + fwd * .3
            knee, ank = two_bone_ik(hip, target, pole, THIGH, SHIN)
            out[h], out[k], out[a] = hip, knee, ank
            pitch = .5 * lift / max(gait['lift'], 1e-3) if lift > 0 else 0.
            out[toe] = ank + fwd * .15 * math.cos(pitch) + np.array([0, -.06 + .1 * math.sin(pitch), 0])
        # forget footsteps far in the past
        if len(self.plants) > 64:
            cyc = math.floor(self.phase)
            self.plants = {k: v for k, v in self.plants.items() if k[1] >= cyc - 2}
        return out


def line_path(start, end, t0, t1, ease=True):
    """root path along a straight line between two times (x,z pairs); holds at the ends."""
    start, end = np.array(start, float), np.array(end, float)
    heading = math.atan2(end[0] - start[0], end[1] - start[1])
    def f(t):
        u = min(max((t - t0) / (t1 - t0), 0.), 1.)
        if ease: u = u * u * (3 - 2 * u)
        p = start + (end - start) * u
        return p[0], p[1], heading
    return f


def circle_path(center, radius, speed, phase0=0.):
    def f(t):
        a = phase0 + t * speed / radius
        return center[0] + radius * math.sin(a), center[1] + radius * math.cos(a), a + math.pi / 2
    return f
