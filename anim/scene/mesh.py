# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""Triangle meshes for the tessellated mesh pass: generators, an OBJ loader and matrix helpers.

Meshes are drawn after the raymarched scene into the same colour/G-buffer/depth targets, so they sit
inside SDF worlds with correct occlusion, depth of field and outlines. Use them for models too detailed to
write as distance functions (scanned props, sculpted heads, CAD parts): load an OBJ, give it a diffuse map,
a height map for tessellated displacement and bump, and a detail texture for close-ups.
"""
import math
import numpy as np


class Mesh:
    def __init__(self, pos, nrm, uv, idx):
        self.pos = np.asarray(pos, np.float32); self.nrm = np.asarray(nrm, np.float32)
        self.uv = np.asarray(uv, np.float32); self.idx = np.asarray(idx, np.int32).reshape(-1, 3)

    def interleaved(self):
        return np.hstack([self.pos, self.nrm, self.uv]).astype(np.float32)

    def recompute_normals(self):
        n = np.zeros_like(self.pos)
        a, b, c = (self.pos[self.idx[:, i]] for i in range(3))
        fn = np.cross(b - a, c - a)
        for i in range(3):
            np.add.at(n, self.idx[:, i], fn)
        self.nrm = (n / (np.linalg.norm(n, axis=1, keepdims=True) + 1e-9)).astype(np.float32)
        return self


def icosphere(subdiv=1, radius=1.):
    t = (1 + 5 ** .5) / 2
    v = [(-1, t, 0), (1, t, 0), (-1, -t, 0), (1, -t, 0), (0, -1, t), (0, 1, t), (0, -1, -t), (0, 1, -t),
         (t, 0, -1), (t, 0, 1), (-t, 0, -1), (-t, 0, 1)]
    f = [(0, 11, 5), (0, 5, 1), (0, 1, 7), (0, 7, 10), (0, 10, 11), (1, 5, 9), (5, 11, 4), (11, 10, 2), (10, 7, 6), (7, 1, 8),
         (3, 9, 4), (3, 4, 2), (3, 2, 6), (3, 6, 8), (3, 8, 9), (4, 9, 5), (2, 4, 11), (6, 2, 10), (8, 6, 7), (9, 8, 1)]
    v = [np.array(p, float) / np.linalg.norm(p) for p in v]
    for _ in range(subdiv):
        cache = {}; nf = []
        def mid(a, b):
            k = (min(a, b), max(a, b))
            if k not in cache:
                m = v[a] + v[b]; v.append(m / np.linalg.norm(m)); cache[k] = len(v) - 1
            return cache[k]
        for a, b, c in f:
            ab, bc, ca = mid(a, b), mid(b, c), mid(c, a)
            nf += [(a, ab, ca), (b, bc, ab), (c, ca, bc), (ab, bc, ca)]
        f = nf
    P = np.array(v) * radius
    N = P / radius
    # triplanar-friendly spherical UVs (seam is hidden by tiling textures)
    U = np.stack([np.arctan2(N[:, 0], N[:, 2]) / (2 * math.pi) + .5, np.arccos(np.clip(N[:, 1], -1, 1)) / math.pi], 1)
    return Mesh(P, N, U, f)


def rock(subdiv=1, radius=1., seed=3, lumpy=.25):
    """A coarse, lumpy rock: few triangles on purpose, so the GPU tessellator does the detail."""
    m = icosphere(subdiv, radius)
    rng = np.random.default_rng(seed)
    dirs = rng.normal(size=(6, 3)); dirs /= np.linalg.norm(dirs, axis=1, keepdims=True)
    k = 1 + lumpy * np.tanh((m.nrm @ dirs.T) * 2).sum(1) / 3
    m.pos = (m.pos * k[:, None] * np.array([1.2, .8, 1.])).astype(np.float32)
    return m.recompute_normals()


def grid(nx=8, nz=8, size=(10, 10)):
    xs = np.linspace(-size[0] / 2, size[0] / 2, nx + 1); zs = np.linspace(-size[1] / 2, size[1] / 2, nz + 1)
    X, Z = np.meshgrid(xs, zs)
    P = np.stack([X.ravel(), np.zeros(X.size), Z.ravel()], 1)
    N = np.tile([0, 1, 0], (len(P), 1))
    U = np.stack([(X.ravel() - xs[0]) / size[0], (Z.ravel() - zs[0]) / size[1]], 1)
    f = []
    for j in range(nz):
        for i in range(nx):
            a = j * (nx + 1) + i; b = a + 1; c = a + nx + 1; d = c + 1
            f += [(a, c, b), (b, c, d)]
    return Mesh(P, N, U, f)


def load_obj(path):
    """Minimal OBJ reader: v / vt / vn / f (polygons fan-triangulated). Missing normals are computed."""
    V, VT, VN, out_p, out_n, out_t, idx, cache = [], [], [], [], [], [], [], {}
    has_n = False
    for line in open(path, errors='replace'):
        s = line.split()
        if not s: continue
        if s[0] == 'v': V.append([float(x) for x in s[1:4]])
        elif s[0] == 'vt': VT.append([float(x) for x in s[1:3]])
        elif s[0] == 'vn': VN.append([float(x) for x in s[1:4]])
        elif s[0] == 'f':
            corners = []
            for c in s[1:]:
                if c not in cache:
                    parts = (c.split('/') + ['', ''])[:3]
                    vi = int(parts[0]); vi = vi - 1 if vi > 0 else len(V) + vi
                    out_p.append(V[vi])
                    out_t.append(VT[int(parts[1]) - 1] if parts[1] else [0, 0])
                    if parts[2]: out_n.append(VN[int(parts[2]) - 1]); has_n = True
                    else: out_n.append([0, 1, 0])
                    cache[c] = len(out_p) - 1
                corners.append(cache[c])
            for k in range(1, len(corners) - 1):
                idx.append((corners[0], corners[k], corners[k + 1]))
    m = Mesh(out_p, out_n, out_t, idx)
    return m if has_n else m.recompute_normals()


# ---------- matrices (column-major for GL: pass M.T.tobytes()) ----------
def translate(x, y, z):
    m = np.eye(4, dtype=np.float32); m[:3, 3] = (x, y, z); return m


def scale(s):
    m = np.eye(4, dtype=np.float32); m[0, 0] = m[1, 1] = m[2, 2] = s; return m


def rot_y(a):
    c, s = math.cos(a), math.sin(a)
    return np.array([[c, 0, s, 0], [0, 1, 0, 0], [-s, 0, c, 0], [0, 0, 0, 1]], np.float32)


def rot_x(a):
    c, s = math.cos(a), math.sin(a)
    return np.array([[1, 0, 0, 0], [0, c, -s, 0], [0, s, c, 0], [0, 0, 0, 1]], np.float32)


def look_at(eye, target, up):
    eye, target, up = (np.asarray(x, np.float64) for x in (eye, target, up))
    f = target - eye; f /= np.linalg.norm(f)
    s = np.cross(f, up); s /= np.linalg.norm(s)
    u = np.cross(s, f)
    m = np.eye(4)
    m[0, :3], m[1, :3], m[2, :3] = s, u, -f
    m[:3, 3] = -m[:3, :3] @ eye
    return m.astype(np.float32)


def perspective(fovy_deg, aspect, near, far):
    f = 1 / math.tan(math.radians(fovy_deg) / 2)
    m = np.zeros((4, 4), np.float32)
    m[0, 0] = f / aspect; m[1, 1] = f; m[2, 2] = (far + near) / (near - far); m[2, 3] = 2 * far * near / (near - far); m[3, 2] = -1
    return m
