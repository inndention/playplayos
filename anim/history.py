# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""A state undo engine: every change kept, nothing ever lost.

The state is a JSON document. Each change is a node in a tree holding the
patch that made it and the patch that undoes it, so:
- undo walks back to the parent, redo forward to the newest child;
- a change made after an undo starts a new branch, and the old branch stays
  (a linear, progressive history that never throws work away);
- checkout jumps to any node, walking back to the common ancestor and
  forward again;
- every node records a hash of the state it leads to, so a corrupted
  history is caught instead of silently replayed.

Patches are lists of {"op": "set" | "del", "path": [...], "value": ...}.
"""
import copy, hashlib, json, time


def state_hash(state):
    return hashlib.sha256(json.dumps(state, sort_keys=True, separators=(",", ":")).encode()).hexdigest()[:16]


def _get(doc, path):
    for k in path:
        doc = doc[k]
    return doc


def apply(doc, patch):
    """Apply a patch to doc in place."""
    for op in patch:
        path = op["path"]
        parent = _get(doc, path[:-1])
        key = path[-1]
        if op["op"] == "set":
            if isinstance(parent, list) and key == len(parent):
                parent.append(copy.deepcopy(op["value"]))
            else:
                parent[key] = copy.deepcopy(op["value"])
        elif op["op"] == "del":
            del parent[key]
        else:
            raise ValueError(f"unknown op {op['op']!r}")
    return doc


def diff(a, b, path=()):
    """Forward and inverse patches that turn a into b (and back).
    Dicts are compared key by key; lists of the same length item by item;
    anything else is replaced whole."""
    fwd, inv = [], []
    if isinstance(a, dict) and isinstance(b, dict):
        for k in a:
            if k not in b:
                fwd.append({"op": "del", "path": list(path) + [k]})
                inv.append({"op": "set", "path": list(path) + [k], "value": a[k]})
        for k in b:
            if k not in a:
                fwd.append({"op": "set", "path": list(path) + [k], "value": b[k]})
                inv.append({"op": "del", "path": list(path) + [k]})
            elif a[k] != b[k]:
                f, i = diff(a[k], b[k], tuple(path) + (k,))
                fwd += f
                inv = i + inv
        return fwd, inv
    if isinstance(a, list) and isinstance(b, list) and len(a) == len(b):
        for i, (x, y) in enumerate(zip(a, b)):
            if x != y:
                f, iv = diff(x, y, tuple(path) + (i,))
                fwd += f
                inv = iv + inv
        return fwd, inv
    if a != b:
        return [{"op": "set", "path": list(path), "value": b}], [{"op": "set", "path": list(path), "value": a}]
    return [], []


class History:
    """The tree of changes over one state, with a head (the current version)."""

    def __init__(self, state, data=None):
        self.state = copy.deepcopy(state)
        if data:
            self.nodes, self.head, self.next = data["nodes"], data["head"], data["next"]
            if state_hash(self.state) != self.nodes[self.head]["hash"]:
                raise ValueError("the saved state doesn't match its history")
        else:
            self.nodes = {"0": {"parent": None, "label": "Created", "time": time.time(), "fwd": [], "inv": [],
                                "children": [], "hash": state_hash(self.state), "tags": []}}
            self.head, self.next = "0", 1

    def to_json(self):
        return {"nodes": self.nodes, "head": self.head, "next": self.next}

    def change(self, label, fn):
        """Run fn on a copy of the state (it changes the copy in place; what
        it returns is ignored); record what it changed as a new version after
        the head. Returns the new node id (or None if nothing changed)."""
        new = copy.deepcopy(self.state)
        fn(new)
        fwd, inv = diff(self.state, new)
        if not fwd:
            return None
        nid = str(self.next)
        self.next += 1
        self.nodes[nid] = {"parent": self.head, "label": label, "time": time.time(), "fwd": fwd, "inv": inv,
                           "children": [], "hash": state_hash(new), "tags": []}
        self.nodes[self.head]["children"].append(nid)
        self.state, self.head = new, nid
        return nid

    def tag(self, text):
        """Mark the current version (for example "saved before render")."""
        self.nodes[self.head]["tags"].append(text)

    def can_undo(self):
        return self.nodes[self.head]["parent"] is not None

    def undo(self):
        n = self.nodes[self.head]
        if n["parent"] is None:
            return False
        apply(self.state, n["inv"])
        self.head = n["parent"]
        self._check()
        return True

    def redo(self):
        kids = self.nodes[self.head]["children"]
        if not kids:
            return False
        nid = kids[-1]                      # the newest branch
        apply(self.state, self.nodes[nid]["fwd"])
        self.head = nid
        self._check()
        return True

    def path_to_root(self, nid):
        out = []
        while nid is not None:
            out.append(nid)
            nid = self.nodes[nid]["parent"]
        return out

    def checkout(self, target):
        """Jump to any version: back to the common ancestor, then forward."""
        target = str(target)
        if target not in self.nodes:
            raise KeyError(f"no version {target}")
        up = self.path_to_root(self.head)
        down = self.path_to_root(target)
        common = next(n for n in up if n in set(down))
        while self.head != common:
            self.undo()
        for nid in reversed(down[:down.index(common)]):
            apply(self.state, self.nodes[nid]["fwd"])
            self.head = nid
            # The branch we came down becomes the newest, so redo follows it.
            kids = self.nodes[self.nodes[nid]["parent"]]["children"]
            kids.remove(nid)
            kids.append(nid)
        self._check()

    def _check(self):
        if state_hash(self.state) != self.nodes[self.head]["hash"]:
            raise RuntimeError(f"history replay went wrong at version {self.head}")

    def log(self):
        """The tree as lines of text, oldest first; * marks the current version."""
        lines = []

        def walk(nid, depth, fork=False):
            # Older branches step right ("+-" where they split off); the newest
            # branch of each fork carries on in the same column.
            n = self.nodes[nid]
            mark = "*" if nid == self.head else " "
            tags = f"  [{', '.join(n['tags'])}]" if n["tags"] else ""
            lead = "| " * (depth - 1) + ("+-" if fork else "| ") if depth else ""
            lines.append(f"{mark} {lead}{nid}: {n['label']}{tags}")
            kids = n["children"]
            for i, k in enumerate(kids):
                side = i < len(kids) - 1
                walk(k, depth + 1 if side else depth, side)
        walk("0", 0)
        return lines
