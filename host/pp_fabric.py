#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""The studio fabric's join: machines and guests find the master node by
themselves, report what they have, and the studio's live count of ports,
inputs, outputs and engines (and what it can run) updates as they come and go.

  pp_fabric.py master [--port 7461] [--state DIR]
      Runs the master: announces itself on the LAN (DNS-SD,
      _playplay-studio._tcp), keeps the registry, and prints a pairing key
      the first time (kept in STATE/key, readable only by its owner).
  pp_fabric.py join --key FILE [--master http://HOST:PORT] [--every 30]
      Runs on each node (a machine, a VM, a container): finds the master
      (DNS-SD, unless --master is given), sends its survey and inventory
      (pp_host.py), and sends them again every --every seconds, so the count
      stays real: a card pulled, a GPU added, a node gone.
  pp_fabric.py status [--master URL] --key FILE
      The studio as the master sees it: nodes, the live count, what it can
      run, and what each join added.

Requests are signed with the pairing key (HMAC-SHA256 over the body, with a
time stamp, so a copied request can't be replayed); the key itself never
crosses the network. A node that misses three reports is shown offline and
its hardware leaves the count until it is back.
"""
import hashlib, hmac, json, os, re, secrets, shutil, socket, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import pp_host  # noqa: E402

SERVICE = "_playplay-studio._tcp"
PORT = 7461
MAX_SKEW = 120  # seconds a signed request stays good


# ---- signing ----

def sign(key, body):
    return hmac.new(key, body, hashlib.sha256).hexdigest()


def seal(key, obj, now=None):
    obj = dict(obj, sent=now if now is not None else time.time())
    body = json.dumps(obj, sort_keys=True).encode()
    return body, sign(key, body)


def open_sealed(key, body, signature, now=None):
    """The request, or ValueError when it isn't signed with our key or is stale."""
    if not hmac.compare_digest(sign(key, body), signature or ""):
        raise ValueError("not signed with this studio's key")
    obj = json.loads(body)
    now = now if now is not None else time.time()
    if abs(now - float(obj.get("sent", 0))) > MAX_SKEW:
        raise ValueError("too old (or the clocks disagree by more than two minutes)")
    return obj


# ---- the registry: pure, so it is easy to test ----

class Registry:
    def __init__(self, beat=30):
        self.beat = beat
        self.nodes = {}     # name -> {"survey", "inventory", "seen", "joined"}
        self.events = []    # [{"at", "node", "what": [lines]}]

    def online(self, now):
        return {n: v for n, v in self.nodes.items() if now - v["seen"] <= 3 * self.beat}

    def summary(self, now):
        live = self.online(now)
        items = [i for v in live.values() for i in v["inventory"]]
        cap = pp_host.capacity([v["survey"] for v in live.values()]) if live else None
        return {"nodes": [{"name": n, "online": n in live, "seen": round(now - v["seen"]),
                           "counts": pp_host.count(v["inventory"])} for n, v in sorted(self.nodes.items())],
                "count": pp_host.count(items), "capacity": cap, "events": self.events[-50:]}

    def report(self, name, survey, inventory, now):
        """A node's report (first join or a heartbeat). Returns what changed, as lines."""
        before_items = [i for v in self.online(now).values() for i in v["inventory"]]
        before_cap = pp_host.capacity([v["survey"] for v in self.online(now).values()]) if self.online(now) else None
        was = self.nodes.get(name)
        back = was is not None and name not in self.online(now)
        self.nodes[name] = {"survey": survey, "inventory": inventory, "seen": now,
                            "joined": was["joined"] if was else now}
        after_items = [i for v in self.online(now).values() for i in v["inventory"]]
        lines = count_diff(pp_host.count(before_items), pp_host.count(after_items))
        cap = pp_host.capacity([v["survey"] for v in self.online(now).values()])
        if before_cap:
            lines += pp_host.diff_capacity(before_cap, cap)
        else:
            lines += [f"can run {cap['can_run']['channels']} channels, {cap['can_run']['render_workers']} "
                      f"render workers, {cap['can_run']['vmx_streams']} streams"]
        if lines or not was or back:
            head = "joined" if not was else "is back" if back else "changed"
            self.events.append({"at": now, "node": name, "what": [f"{name} {head}"] + lines})
        return lines

    def expire(self, now):
        """Note nodes that went quiet; their hardware leaves the live count."""
        gone = []
        for n, v in self.nodes.items():
            quiet = now - v["seen"] > 3 * self.beat
            if quiet and not v.get("gone"):
                v["gone"] = True
                lost = count_diff(pp_host.count(v["inventory"]), {})
                self.events.append({"at": now, "node": n, "what": [f"{n} went offline"] + lost})
                gone.append(n)
            elif not quiet:
                v.pop("gone", None)
        return gone


def count_diff(before, after):
    lines = []
    for kind in sorted(set(before) | set(after)):
        for typ in sorted(set(before.get(kind, {})) | set(after.get(kind, {}))):
            d = after.get(kind, {}).get(typ, 0) - before.get(kind, {}).get(typ, 0)
            if d:
                lines.append(f"{'+' if d > 0 else ''}{d} {typ} {kind}{'s' if abs(d) != 1 else ''}")
    return lines


# ---- discovery ----

def parse_avahi(text):
    """Masters from `avahi-browse -rpt` output: resolved lines start with '='."""
    out = []
    for line in text.splitlines():
        f = line.split(";")
        if len(f) >= 9 and f[0] == "=" and f[4] == SERVICE and f[2] in ("IPv4", "IPv6"):
            host = f[7] if f[2] == "IPv4" else f"[{f[7]}]"
            out.append(f"http://{host}:{f[8]}")
    return sorted(set(out), key=lambda u: "[" in u)  # IPv4 first


def find_master():
    if shutil.which("avahi-browse"):
        txt = subprocess.run(["avahi-browse", "-rpt", SERVICE], capture_output=True, text=True, timeout=15).stdout
        found = parse_avahi(txt)
        if found:
            return found[0]
    return None


# ---- the network side ----

def load_key(path, create=False):
    if create and not os.path.exists(path):
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, "w") as f:
            f.write(secrets.token_hex(32))
        print(f"new pairing key in {path}: copy it to each node's key file (owner-only) to let it join")
    return open(path).read().strip().encode()


def serve(port, key, state):
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    reg = Registry()
    regfile = os.path.join(state, "registry.json")

    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def reply(self, code, obj):
            body = json.dumps(obj).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            n = int(self.headers.get("Content-Length", "0"))
            if n > 4 << 20:
                return self.reply(413, {"error": "too big"})
            body = self.rfile.read(n)
            try:
                req = open_sealed(key, body, self.headers.get("X-Studio-Sig"))
            except (ValueError, json.JSONDecodeError) as e:
                return self.reply(403, {"error": str(e)})
            now = time.time()
            reg.expire(now)
            if self.path == "/report":
                lines = reg.report(str(req["node"])[:64], req["survey"], req["inventory"], now)
                for line in lines:
                    print(f"{req['node']}: {line}")
                with open(regfile + ".new", "w") as f:
                    json.dump(reg.summary(now), f)
                os.replace(regfile + ".new", regfile)
                return self.reply(200, {"ok": True, "changed": lines})
            if self.path == "/status":
                return self.reply(200, reg.summary(now))
            return self.reply(404, {"error": "no such call"})

    pub = None
    if shutil.which("avahi-publish"):
        pub = subprocess.Popen(["avahi-publish", "-s", f"PlayPlay Studio on {socket.gethostname()}", SERVICE, str(port)],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    else:
        print("avahi-publish isn't installed: nodes need --master to find this one")
    print(f"studio master listening on port {port}")
    try:
        ThreadingHTTPServer(("", port), H).serve_forever()
    finally:
        if pub:
            pub.terminate()


def post(url, key, path, obj):
    import urllib.request
    body, sig = seal(key, obj)
    req = urllib.request.Request(url.rstrip("/") + path, data=body, method="POST",
                                 headers={"Content-Type": "application/json", "X-Studio-Sig": sig})
    with urllib.request.urlopen(req, timeout=15) as r:
        return json.loads(r.read())


def pop(args, flag, default=None):
    if flag in args:
        i = args.index(flag)
        v = args[i + 1]
        del args[i:i + 2]
        return v
    return default


def main(argv):
    if not argv:
        sys.exit(__doc__)
    cmd, args = argv[0], list(argv[1:])
    state = pop(args, "--state", os.path.join(os.path.expanduser("~"), ".local", "state", "playplay-studio"))
    if cmd == "master":
        serve(int(pop(args, "--port", str(PORT))), load_key(os.path.join(state, "key"), create=True), state)
        return
    key = load_key(pop(args, "--key", os.path.join(state, "key")))
    master = pop(args, "--master") or find_master()
    if not master:
        sys.exit("no studio master found on this network (is it running, and is avahi on both?); "
                 "give --master http://HOST:7461")
    if cmd == "join":
        every = float(pop(args, "--every", "30"))
        name = pop(args, "--name", socket.gethostname())
        while True:
            s = pp_host.survey()
            s["host"] = name
            items = pp_host.inventory(s=s)
            for i in items:
                i["node"] = name
            try:
                got = post(master, key, "/report", {"node": name, "survey": s, "inventory": items})
                for line in got.get("changed", []):
                    print(line)
            except OSError as e:
                print(f"can't reach the master at {master}: {e}", file=sys.stderr)
            if every <= 0:
                return
            time.sleep(every)
    if cmd == "status":
        st = post(master, key, "/status", {})
        for n in st["nodes"]:
            c = ", ".join(f"{sum(t.values())} {k}s" for k, t in sorted(n["counts"].items()))
            print(f"{n['name']:20s} {'online' if n['online'] else 'offline':8s} {c}")
        for kind, types in sorted(st["count"].items()):
            print(f"{kind + 's':9s} " + ", ".join(f"{v} {t}" for t, v in sorted(types.items())))
        if st["capacity"]:
            r = st["capacity"]["can_run"]
            print(f"can run: {r['channels']} channels, {r['render_workers']} render workers, {r['vmx_streams']} streams")
        for e in st["events"][-10:]:
            print("  " + "; ".join(e["what"]))
        return
    sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
