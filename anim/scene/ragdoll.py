# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Ragdoll physics for the 20-joint rig (position-based / Verlet, numpy).

The ragdoll takes over from the animation at any frame: it starts from the animated joints with their
current velocities, so a hit or a trip carries the motion through. Bones keep their length, the torso and
head are braced so they stay rigid, knees and elbows cannot fold the wrong way or collapse, and joints
collide with the ground and with simple obstacles (spheres, boxes, steps) with friction.

  rd = Ragdoll(joints_now, joints_prev, dt)        # hand over from the animation
  rd.impulse(point, velocity, radius=.4)           # e.g. a ball hits the chest
  joints = rd.step(dt)                             # every frame after that
  joints = blend(anim_joints, rd_joints, w)        # optional: partial ragdoll (stumble), w 0..1
"""
import numpy as np
from .motion import BONES

RADIUS = np.array([.12, .13, .15, .06, .11, .07, .05, .05, .07, .05, .05, .09, .06, .05, .09, .06, .05, .04, .04, .03])
MASS = np.array([12, 8, 14, 2, 5, 2, 1.5, .8, 2, 1.5, .8, 6, 3.5, 1.2, 6, 3.5, 1.2, .4, .4, .3])
BRACES = [(0, 2), (5, 8), (11, 14), (5, 11), (8, 14), (5, 14), (8, 11), (2, 5), (2, 8), (0, 11), (0, 14), (1, 5), (1, 8),
          (3, 5), (3, 8), (2, 4), (3, 19), (2, 19), (1, 11), (1, 14), (12, 17), (15, 18), (1, 4)]
# min distances that act as joint limits: (a, b, fraction of the rest distance that is the minimum)
LIMITS = [(11, 13, .55), (14, 16, .55), (5, 7, .35), (8, 10, .35), (0, 4, .75), (12, 17, .7), (15, 18, .7), (0, 12, .7), (0, 15, .7)]
# knees bend forward only: ankle must stay behind the hip->knee line projected on the body's forward axis


class Ragdoll:
    def __init__(self, joints, prev=None, dt=1 / 30, gravity=-9.81, friction=.6, bounce=.1, substeps=8, iters=6):
        self.x = np.array(joints, float)
        v = (self.x - np.array(prev, float)) / dt if prev is not None else np.zeros_like(self.x)
        self.v = v
        self.g = np.array([0, gravity, 0]); self.friction = friction; self.bounce = bounce
        self.sub = substeps; self.iters = iters
        self.inv_m = 1. / MASS
        pairs = BONES + BRACES
        self.cons = np.array(pairs)
        self.rest = np.linalg.norm(self.x[self.cons[:, 0]] - self.x[self.cons[:, 1]], axis=1)
        stiff = np.ones(len(pairs)); stiff[len(BONES):] = .9
        self.stiff = stiff
        cnt = np.bincount(self.cons.ravel(), minlength=20).astype(float)
        self.relax = (1.6 / np.maximum(cnt, 1.))[:, None]     # Jacobi averaging so many constraints on one joint stay stable
        self.lim = np.array([(a, b) for a, b, _ in LIMITS])
        self.lim_min = np.array([np.linalg.norm(self.x[a] - self.x[b]) * f for a, b, f in LIMITS])
        self.obstacles = []
        self.ground = 0.

    def add_sphere(self, c, r): self.obstacles.append(('s', np.array(c, float), float(r))); return self

    def add_box(self, c, half): self.obstacles.append(('b', np.array(c, float), np.array(half, float))); return self

    def impulse(self, point, vel, radius=.4):
        d = np.linalg.norm(self.x - np.array(point, float), axis=1)
        w = np.clip(1 - d / radius, 0, 1) ** 2
        self.v += w[:, None] * np.array(vel, float)[None] * (self.inv_m / self.inv_m.max())[:, None] ** .3

    def _collide(self):
        x = self.x
        # ground
        pen = self.ground + RADIUS - x[:, 1]
        hit = pen > 0
        if hit.any():
            x[hit, 1] += pen[hit]
            self.v[hit, 1] = np.maximum(self.v[hit, 1], -self.v[hit, 1] * self.bounce)
            k = 1 - self.friction * .3     # per substep
            self.v[hit, 0] *= k; self.v[hit, 2] *= k
        for kind, c, s in self.obstacles:
            if kind == 's':
                d = x - c; n = np.linalg.norm(d, axis=1); pen = s + RADIUS - n
                m = pen > 0
                if m.any():
                    nn = d[m] / n[m][:, None]; x[m] += nn * pen[m][:, None]
                    vn = (self.v[m] * nn).sum(1); self.v[m] -= nn * np.minimum(vn, 0)[:, None] * (1 + self.bounce)
            else:
                q = x - c; cl = np.clip(q, -s, s)
                d = q - cl; n = np.linalg.norm(d, axis=1)
                inside = n < 1e-6
                pen = RADIUS - n
                m = (pen > 0) & ~inside
                if m.any():
                    nn = d[m] / n[m][:, None]; x[m] += nn * pen[m][:, None]
                    vn = (self.v[m] * nn).sum(1); self.v[m] -= nn * np.minimum(vn, 0)[:, None] * (1 + self.bounce)
                    tang = self.v[m] - nn * (self.v[m] * nn).sum(1)[:, None]; self.v[m] -= tang * self.friction * .3
                if inside.any():   # pushed out through the nearest face
                    qi = q[inside]; face = s - np.abs(qi); ax = face.argmin(1)
                    for k, a in enumerate(np.where(inside)[0]):
                        x[a, ax[k]] = c[ax[k]] + np.sign(qi[k, ax[k]]) * (s[ax[k]] + RADIUS[a])

    def _solve(self):
        x = self.x; a, b = self.cons[:, 0], self.cons[:, 1]
        for _ in range(self.iters):
            d = x[b] - x[a]; L = np.linalg.norm(d, axis=1) + 1e-9
            corr = ((L - self.rest) / L * self.stiff)[:, None] * d
            wa, wb = self.inv_m[a], self.inv_m[b]; ws = wa + wb
            dx = np.zeros_like(x)
            np.add.at(dx, a, corr * (wa / ws)[:, None]); np.add.at(dx, b, -corr * (wb / ws)[:, None])
            x += dx * self.relax
            la, lb = self.lim[:, 0], self.lim[:, 1]
            d = x[lb] - x[la]; L = np.linalg.norm(d, axis=1) + 1e-9
            short = L < self.lim_min
            if short.any():
                c = ((L - self.lim_min) / L)[:, None] * d * short[:, None]
                wa, wb = self.inv_m[la], self.inv_m[lb]; ws = wa + wb
                np.add.at(x, la, c * (wa / ws)[:, None]); np.add.at(x, lb, -c * (wb / ws)[:, None])
            self._knees()

    def _knees(self):
        x = self.x
        up = x[2] - x[0]; right = x[8] - x[5]
        fwd = np.cross(right, up); fwd /= np.linalg.norm(fwd) + 1e-9
        for h, k, a in ((11, 12, 13), (14, 15, 16)):
            mid = (x[h] + x[a]) * .5
            bend = np.dot(x[k] - mid, fwd)
            if bend < 0: x[k] -= fwd * bend * .5     # knee may only point forward

    def step(self, dt):
        h = dt / self.sub
        for _ in range(self.sub):
            prev = self.x.copy()
            self.v += self.g * h
            self.v *= .999
            self.x += self.v * h
            self._solve()
            self._collide()
            self.v = (self.x - prev) / h
        return self.x.copy()


def blend(a, b, w):
    return np.asarray(a) * (1 - w) + np.asarray(b) * w
