# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Fluid simulation for the renderer (numpy only).

Smoke2D  - Jos Stam "stable fluids": semi-Lagrangian advection, pressure projection (so the flow is
           incompressible and swirls instead of spreading like ink), vorticity confinement (keeps small
           curls alive), buoyancy from temperature (hot gas rises, cools, slows). Output: shot['fluid'] texture
           (r density, g temperature, b/a velocity) drawn by srSmokeVolume() in shaders/lib/fluid.glsl.
Particles - a small SPH-style liquid: pressure keeps particles apart at rest density, viscosity and surface
           cohesion make them clump into drops, gravity, box walls and sphere obstacles. Output: shot['blobs'],
           drawn as metaballs by sdBlobs() with water shading.
"""
import numpy as np


def _bilerp(f, x, y):
    h, w = f.shape[:2]
    x = np.clip(x, 0, w - 1.001); y = np.clip(y, 0, h - 1.001)
    x0 = x.astype(int); y0 = y.astype(int); fx = x - x0; fy = y - y0
    if f.ndim == 3: fx = fx[..., None]; fy = fy[..., None]
    return (f[y0, x0] * (1 - fx) * (1 - fy) + f[y0, x0 + 1] * fx * (1 - fy) + f[y0 + 1, x0] * (1 - fx) * fy + f[y0 + 1, x0 + 1] * fx * fy)


class Smoke2D:
    def __init__(self, n=128, buoyancy=6., cooling=.6, vorticity=2.2, dissipation=.25, iters=40):
        self.n = n
        self.u = np.zeros((n, n)); self.v = np.zeros((n, n))      # velocity (cells / second), v is up (+y = row index up)
        self.d = np.zeros((n, n)); self.T = np.zeros((n, n))
        self.buoy, self.cool, self.vort, self.diss, self.iters = buoyancy, cooling, vorticity, dissipation, iters
        self.gy, self.gx = np.mgrid[0:n, 0:n].astype(float)

    def emit(self, cx, cy, r, density=1., temp=1., vel=(0., 0.)):
        """cx, cy, r in 0..1 of the grid (y up)."""
        n = self.n
        m = np.exp(-(((self.gx - cx * n) ** 2 + (self.gy - cy * n) ** 2) / (r * n) ** 2))
        self.d = np.maximum(self.d, m * density); self.T = np.maximum(self.T, m * temp)
        self.u += m * vel[0] * n; self.v += m * vel[1] * n

    def _advect(self, f, dt):
        return _bilerp(f, self.gx - self.u * dt, self.gy - self.v * dt)

    def _project(self):
        n = self.n; u, v = self.u, self.v
        div = np.zeros((n, n))
        div[1:-1, 1:-1] = -.5 * (u[1:-1, 2:] - u[1:-1, :-2] + v[2:, 1:-1] - v[:-2, 1:-1])
        p = np.zeros((n, n))
        for _ in range(self.iters):
            p[1:-1, 1:-1] = (div[1:-1, 1:-1] + p[1:-1, 2:] + p[1:-1, :-2] + p[2:, 1:-1] + p[:-2, 1:-1]) * .25
        u[1:-1, 1:-1] -= .5 * (p[1:-1, 2:] - p[1:-1, :-2]); v[1:-1, 1:-1] -= .5 * (p[2:, 1:-1] - p[:-2, 1:-1])
        u[:, 0] = u[:, -1] = 0; v[0, :] = v[-1, :] = 0

    def _vorticity(self, dt):
        u, v = self.u, self.v
        w = np.zeros_like(u)
        w[1:-1, 1:-1] = .5 * (v[1:-1, 2:] - v[1:-1, :-2] - (u[2:, 1:-1] - u[:-2, 1:-1]))
        aw = np.abs(w)
        gx = np.zeros_like(u); gy = np.zeros_like(u)
        gx[1:-1, 1:-1] = .5 * (aw[1:-1, 2:] - aw[1:-1, :-2]); gy[1:-1, 1:-1] = .5 * (aw[2:, 1:-1] - aw[:-2, 1:-1])
        L = np.sqrt(gx * gx + gy * gy) + 1e-6; gx /= L; gy /= L
        self.u += self.vort * gy * w * dt * 1.; self.v -= self.vort * gx * w * dt * 1.

    def step(self, dt, wind=0.):
        sub = 2
        h = dt / sub
        for _ in range(sub):
            self.v += self.buoy * self.T * h * self.n * .1 - self.d * h * .4 * self.n * .02
            self.u += wind * h * self.n * .05
            self._vorticity(h)
            self._project()
            u2 = self._advect(self.u, h); v2 = self._advect(self.v, h); self.u, self.v = u2, v2
            self._project()
            self.d = self._advect(self.d, h) * (1 - self.diss * h)
            self.T = self._advect(self.T, h) * (1 - self.cool * h)

    def texture(self):
        """(n, n, 4) float32: r density, g temperature, b u, a v (row 0 = bottom, matches GL)."""
        s = 1. / self.n
        return np.stack([np.clip(self.d, 0, 4), np.clip(self.T, 0, 2), self.u * s, self.v * s], -1).astype(np.float32)


class Particles:
    """SPH-lite liquid. Units: metres, seconds."""
    def __init__(self, pos, vel=None, h=.16, rest=1., k=40., visc=.9, cohesion=.6, radius=.1):
        self.x = np.array(pos, float); self.v = np.zeros_like(self.x) if vel is None else np.array(vel, float)
        self.h, self.rest, self.k, self.visc, self.coh, self.r = h, rest, k, visc, cohesion, radius
        self.box = None; self.spheres = []; self.g = np.array([0, -9.81, 0])

    def set_box(self, lo, hi): self.box = (np.array(lo, float), np.array(hi, float)); return self

    def add_sphere(self, c, r): self.spheres.append((np.array(c, float), float(r))); return self

    def step(self, dt, sub=6):
        h = dt / sub
        for _ in range(sub):
            d = self.x[:, None, :] - self.x[None, :, :]
            r = np.linalg.norm(d, axis=2) + np.eye(len(self.x)) * 1e3
            q = np.clip(1 - r / self.h, 0, None)
            rho = (q ** 2).sum(1) + 1.
            press = self.k * (rho - self.rest - 1.)
            nrm = d / r[..., None]
            # pressure (with a near-pressure term so particles never overlap) + cohesion that pulls drops together
            f = ((press[:, None] + press[None, :]) * .5 * q + self.k * .5 * q ** 2 - self.coh * q * (1 - q) * 4)[..., None] * nrm
            acc = f.sum(1) * self.h
            # viscosity: neighbours share velocity
            dv = self.v[None, :, :] - self.v[:, None, :]
            acc += (self.visc * q[..., None] * dv).sum(1)
            self.v += (acc + self.g) * h
            self.x += self.v * h
            self._collide()

    def _collide(self):
        for c, R in self.spheres:
            d = self.x - c; n = np.linalg.norm(d, axis=1); pen = R + self.r * .5 - n
            m = pen > 0
            if m.any():
                nn = d[m] / n[m][:, None]; self.x[m] += nn * pen[m][:, None]
                vn = (self.v[m] * nn).sum(1); self.v[m] -= nn * np.minimum(vn, 0)[:, None] * 1.3
        if self.box is not None:
            lo, hi = self.box
            for a in range(3):
                under = self.x[:, a] < lo[a]; over = self.x[:, a] > hi[a]
                self.x[under, a] = lo[a]; self.v[under, a] = np.abs(self.v[under, a]) * .3
                self.x[over, a] = hi[a]; self.v[over, a] = -np.abs(self.v[over, a]) * .3
                if a == 1: self.v[under, 0] *= .97; self.v[under, 2] *= .97

    def blobs(self, stretch=True):
        """(N, 4): position + radius; fast particles stretch a little (reads as motion)."""
        sp = np.linalg.norm(self.v, axis=1)
        r = self.r * (1 + (np.clip(sp, 0, 6) * .03 if stretch else 0))
        return np.hstack([self.x, r[:, None]]).astype(np.float32)
