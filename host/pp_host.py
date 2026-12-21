#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""PlayPlay Host: what a machine can give the studio, and how to split it
between guests (channel VMs, the studio workstation, render and service
containers) with hardware passthrough.

It only reads and prints. It never binds a driver, starts a guest or
changes a setting: the plan it writes is for a person to read and apply.

  pp_host.py survey [--sys ROOT] [--json]        this machine: CPU, memory, GPUs, capture
                                                 cards, audio, network, storage, IOMMU groups
  pp_host.py inventory [--sys ROOT] [--json]     a real count of ports, inputs, outputs, and encoder and
                                                 decoder engines by type (NVIDIA, Intel, AMD, software,
                                                 professional cards), from what the drivers expose
  pp_host.py capacity SURVEY.json... [--json]    what one or more machines add up to: channels,
                                                 renders, streams, and the features they unlock
  pp_host.py plan SURVEY.json GUESTS.json        check a guest layout against the machine and
                                                 print the Proxmox (qm/pct) settings for it

--sys reads a copy of /sys and /proc from another root (tests use a fake one).
"""
import json, os, re, sys

# PCI vendors whose cards are video I/O (SDI/HDMI capture and playout, ASI).
CAPTURE_VENDORS = {"1edb": "Blackmagic Design", "1a0e": "DekTec", "f1d0": "AJA Video Systems"}
GPU_VENDORS = {"10de": "NVIDIA", "1002": "AMD", "8086": "Intel"}
# What each GPU vendor's hardware video engines are driven with.
GPU_ENCODERS = {"10de": ["nvenc", "nvdec"], "1002": ["vaapi", "amf"], "8086": ["qsv", "vaapi"]}
CLASSES = {"03": "gpu", "0403": "audio", "0401": "audio", "02": "network", "0c03": "usb", "0108": "nvme",
           "0106": "sata", "0104": "raid", "0604": "bridge", "0600": "host-bridge", "0601": "isa-bridge"}
GT_PER_LANE = {"2.5": 0.25, "5.0": 0.5, "8.0": 0.985, "16.0": 1.97, "32.0": 3.94, "64.0": 7.56}  # GB/s per lane


def read(root, *parts, default=""):
    try:
        with open(os.path.join(root, *parts)) as f:
            return f.read().strip()
    except OSError:
        return default


def pci_kind(cls, vendor):
    if vendor in CAPTURE_VENDORS:
        return "capture"
    return CLASSES.get(cls[:4]) or CLASSES.get(cls[:2]) or "other"


def link_gbps(speed, width):
    """PCIe link bandwidth in GB/s from 'current_link_speed' and 'current_link_width'."""
    m = re.match(r"([\d.]+)", speed or "")
    if not m or not width.isdigit():
        return None
    per = GT_PER_LANE.get(f"{float(m.group(1)):.1f}")
    return round(per * int(width), 2) if per else None


def survey(root="/"):
    sysd, procd = os.path.join(root, "sys"), os.path.join(root, "proc")
    out = {"host": read(procd, "sys", "kernel", "hostname") or read(root, "etc", "hostname") or "host"}
    # CPU
    cpu = read(procd, "cpuinfo")
    models = re.findall(r"^model name\s*:\s*(.+)$", cpu, re.M)
    flags = set((re.findall(r"^flags\s*:\s*(.+)$", cpu, re.M) or [""])[0].split())
    out["cpu"] = {"model": models[0] if models else "unknown", "threads": len(models) or os.cpu_count() or 1,
                  "virtualization": "vmx" in flags or "svm" in flags,
                  "avx2": "avx2" in flags, "avx512": any(f.startswith("avx512") for f in flags)}
    mem = read(procd, "meminfo")
    m = re.search(r"MemTotal:\s*(\d+) kB", mem)
    out["memory_gb"] = round(int(m.group(1)) / 1048576, 1) if m else 0
    # IOMMU: on when the kernel made groups.
    groups_dir = os.path.join(sysd, "kernel", "iommu_groups")
    groups = {}
    if os.path.isdir(groups_dir):
        for g in os.listdir(groups_dir):
            d = os.path.join(groups_dir, g, "devices")
            if os.path.isdir(d):
                groups[g] = sorted(os.listdir(d))
    out["iommu"] = bool(groups)
    # PCI devices
    devs = []
    pci = os.path.join(sysd, "bus", "pci", "devices")
    for addr in sorted(os.listdir(pci)) if os.path.isdir(pci) else []:
        cls = read(pci, addr, "class").replace("0x", "")
        vendor = read(pci, addr, "vendor").replace("0x", "")
        kind = pci_kind(cls, vendor)
        if kind in ("bridge", "host-bridge", "isa-bridge", "other"):
            continue
        group = next((g for g, members in groups.items() if addr in members), None)
        drv = os.path.realpath(os.path.join(pci, addr, "driver"))
        d = {"address": addr, "kind": kind, "vendor": vendor, "device": read(pci, addr, "device").replace("0x", ""),
             "vendor_name": CAPTURE_VENDORS.get(vendor) or GPU_VENDORS.get(vendor) or vendor,
             "driver": os.path.basename(drv) if os.path.exists(os.path.join(pci, addr, "driver")) else None,
             "iommu_group": group,
             "link_gbps": link_gbps(read(pci, addr, "current_link_speed"), read(pci, addr, "current_link_width")),
             "boot_display": read(pci, addr, "boot_vga") == "1",
             "sriov_vfs": int(read(pci, addr, "sriov_totalvfs", default="0") or 0)}
        if kind == "gpu":
            d["engines"] = GPU_ENCODERS.get(vendor, [])
        devs.append(d)
    # A device passes through cleanly when its IOMMU group holds only it and
    # its own functions (same slot), nothing else the host needs.
    for d in devs:
        g = groups.get(d["iommu_group"] or "", [])
        slot = d["address"].rsplit(".", 1)[0]
        others = [a for a in g if a.rsplit(".", 1)[0] != slot]
        d["passthrough"] = "clean" if g and not others else "shared-group" if g else "no-iommu"
        if others:
            d["group_shares_with"] = others
    out["pci"] = devs
    # Network ports
    nets = []
    netd = os.path.join(sysd, "class", "net")
    for n in sorted(os.listdir(netd)) if os.path.isdir(netd) else []:
        if n == "lo" or not os.path.exists(os.path.join(netd, n, "device")):
            continue
        speed = read(netd, n, "speed", default="-1")
        nets.append({"name": n, "mbps": int(speed) if speed.lstrip("-").isdigit() and int(speed) > 0 else None,
                     "pci": os.path.basename(os.path.realpath(os.path.join(netd, n, "device")))})
    out["network"] = nets
    # Disks
    disks = []
    blk = os.path.join(sysd, "block")
    for b in sorted(os.listdir(blk)) if os.path.isdir(blk) else []:
        if b.startswith(("loop", "ram", "zram", "dm-", "sr")):
            continue
        size = read(blk, b, "size", default="0")
        disks.append({"name": b, "gb": round(int(size or 0) * 512 / 1e9), "ssd": read(blk, b, "queue", "rotational") == "0"})
    out["storage"] = disks
    return out


# ---- inventory: a real count of ports, inputs, outputs and engines ----
#
# Each entry is one thing the studio can use: {"kind": port | input | output |
# encoder | decoder, "type": nvidia | intel | amd | software | professional |
# usb | network | audio, "device": what it is on, "detail": codecs, speed...}.
# Counts come from what the drivers expose (device nodes, ALSA, V4L2, VA-API,
# nvidia-smi, ffmpeg), never from a guess about the model.

def _run(cmd):
    """A read-only probe command's output, or "" when it isn't there."""
    import shutil, subprocess
    if not shutil.which(cmd[0]):
        return ""
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=10).stdout
    except (OSError, subprocess.SubprocessError):
        return ""


def default_probes(root="/"):
    """Run the read-only probes this machine has (empty when a tool is missing)."""
    out = {"ffmpeg_encoders": _run(["ffmpeg", "-hide_banner", "-encoders"]),
           "ffmpeg_decoders": _run(["ffmpeg", "-hide_banner", "-decoders"]),
           "nvidia_smi": _run(["nvidia-smi", "--query-gpu=index,name,pci.bus_id", "--format=csv,noheader"]),
           "vainfo": {}}
    dri = os.path.join(root, "dev", "dri")
    for n in sorted(os.listdir(dri)) if os.path.isdir(dri) else []:
        if n.startswith("renderD"):
            out["vainfo"][n] = _run(["vainfo", "--display", "drm", "--device", os.path.join(dri, n)])
    return out


VA_CODECS = {"H264": "h264", "HEVC": "hevc", "AV1": "av1", "VP9": "vp9", "JPEG": "jpeg", "MPEG2": "mpeg2", "VP8": "vp8"}
SOFT_ENCODERS = {"libx264": "h264", "libx265": "hevc", "libsvtav1": "av1", "libaom-av1": "av1", "librav1e": "av1",
                 "mpeg2video": "mpeg2", "prores_ks": "prores", "dnxhd": "dnxhd", "vc2": "vc2", "speedhq": "speedhq",
                 "libvpx-vp9": "vp9"}
SOFT_DECODERS = {"h264": "h264", "hevc": "hevc", "libdav1d": "av1", "av1": "av1", "mpeg2video": "mpeg2",
                 "prores": "prores", "vmix": "vmx", "speedhq": "speedhq", "vc2": "vc2", "dnxhd": "dnxhd", "vp9": "vp9"}
HW_ENCODERS = {"nvenc": "nvidia", "qsv": "intel", "amf": "amd"}


def _vainfo_codecs(text):
    enc, dec = set(), set()
    for prof, entry in re.findall(r"VAProfile(\w+)\s*:\s*VAEntrypoint(\w+)", text):
        codec = next((c for k, c in VA_CODECS.items() if prof.upper().startswith(k)), None)
        if not codec:
            continue
        (enc if entry.startswith("Enc") else dec if entry == "VLD" else set()).add(codec)
    vendor = "intel" if re.search(r"Intel|iHD|i965", text) else "amd" if re.search(r"AMD|Radeon|radeonsi", text) else None
    return vendor, sorted(enc), sorted(dec)


def inventory(root="/", probes=None, s=None):
    probes = probes if probes is not None else default_probes(root)
    s = s or survey(root)
    host = s["host"]
    items = []

    def add(kind, typ, device, **detail):
        items.append({"node": host, "kind": kind, "type": typ, "device": device, **detail})

    dev = os.path.join(root, "dev")
    # Professional video I/O: one entry per connector the driver exposes.
    bm = os.path.join(dev, "blackmagic")
    for n in sorted(os.listdir(bm)) if os.path.isdir(bm) else []:
        if n.startswith("io"):
            add("port", "professional", "Blackmagic DeckLink", connector=n, direction="in or out (set per port)")
    for n in sorted(os.listdir(dev)) if os.path.isdir(dev) else []:
        if re.match(r"ajantv2\d+$", n):
            add("port", "professional", "AJA", connector=n, direction="in or out (set per port)")
        elif re.match(r"Dta\d", n):
            add("port", "professional", "DekTec", connector=n, direction="in or out (set per port)")
    # Cards whose driver isn't loaded still count as cards, with no ports yet.
    for d in s["pci"]:
        if d["kind"] == "capture" and not d["driver"]:
            add("port", "professional", d["vendor_name"], connector=d["address"],
                direction="unknown: load the vendor driver to count its ports")
    # USB and other V4L2 capture (only the first node of each device).
    v4l = os.path.join(root, "sys", "class", "video4linux")
    for n in sorted(os.listdir(v4l)) if os.path.isdir(v4l) else []:
        if read(v4l, n, "index", default="0") == "0":
            add("input", "usb", read(v4l, n, "name") or n, connector=n)
    # Sound: each ALSA PCM is an input (c) or an output (p).
    asound = os.path.join(root, "proc", "asound")
    for card in sorted(os.listdir(asound)) if os.path.isdir(asound) else []:
        if not re.match(r"card\d+$", card):
            continue
        name = read(asound, card, "id") or card
        for pcm in sorted(os.listdir(os.path.join(asound, card))):
            m = re.match(r"pcm(\d+)([pc])$", pcm)
            if m:
                add("input" if m.group(2) == "c" else "output", "audio", name, connector=f"{card} pcm{m.group(1)}")
    for n in s["network"]:
        add("port", "network", n["name"], mbps=n["mbps"])
    # Hardware video engines.
    for line in probes.get("nvidia_smi", "").splitlines():
        parts = [p.strip() for p in line.split(",")]
        if len(parts) >= 2:
            enc = sorted({c for c in ("h264", "hevc", "av1")
                          if f"{c}_nvenc" in probes.get("ffmpeg_encoders", "")}) or ["h264", "hevc"]
            add("encoder", "nvidia", parts[1], engine="NVENC", codecs=enc, gpu=parts[0])
            add("decoder", "nvidia", parts[1], engine="NVDEC", codecs=["h264", "hevc", "av1", "vp9"], gpu=parts[0])
    for node, text in sorted(probes.get("vainfo", {}).items()):
        vendor, enc, dec = _vainfo_codecs(text)
        if vendor and enc:
            add("encoder", vendor, f"{vendor.upper() if vendor == 'amd' else 'Intel'} GPU ({node})",
                engine="VCN" if vendor == "amd" else "Quick Sync", codecs=enc)
        if vendor and dec:
            add("decoder", vendor, f"{vendor.upper() if vendor == 'amd' else 'Intel'} GPU ({node})",
                engine="VCN" if vendor == "amd" else "Quick Sync", codecs=dec)
    # Software engines: what ffmpeg can do on the CPU, with the cores to do it.
    soft = sorted({c for name, c in SOFT_ENCODERS.items()
                   if re.search(rf"^\s*V\S*\s+{re.escape(name)}\s", probes.get("ffmpeg_encoders", ""), re.M)})
    if soft:
        add("encoder", "software", f"CPU ({s['cpu']['threads']} threads)", engine="ffmpeg", codecs=soft)
    sdec = sorted({c for name, c in SOFT_DECODERS.items()
                   if re.search(rf"^\s*V\S*\s+{re.escape(name)}\s", probes.get("ffmpeg_decoders", ""), re.M)})
    if sdec:
        add("decoder", "software", f"CPU ({s['cpu']['threads']} threads)", engine="ffmpeg", codecs=sdec)
    return items


def count(items):
    """{kind: {type: n}} over an inventory (one machine or many)."""
    out = {}
    for i in items:
        k = out.setdefault(i["kind"], {})
        k[i["type"]] = k.get(i["type"], 0) + 1
    return out


# ---- capacity: what the studio can do with these machines ----

def capacity(surveys):
    """Add up machines (one survey each) into what the studio can run, and
    the features that become possible. Rough by design: it is for the UI to
    show what a new machine adds, not a promise."""
    t = {"machines": len(surveys), "threads": 0, "memory_gb": 0.0, "gpus": 0, "capture_cards": 0,
         "hw_encoders": 0, "fast_links": 0, "storage_tb": 0.0, "passthrough_ready": 0}
    per = []
    for s in surveys:
        gpus = [d for d in s["pci"] if d["kind"] == "gpu"]
        caps = [d for d in s["pci"] if d["kind"] == "capture"]
        fast = [n for n in s["network"] if (n["mbps"] or 0) >= 10000]
        t["threads"] += s["cpu"]["threads"]
        t["memory_gb"] += s["memory_gb"]
        t["gpus"] += len(gpus)
        t["capture_cards"] += len(caps)
        t["hw_encoders"] += sum(1 for g in gpus if g.get("engines"))
        t["fast_links"] += len(fast)
        t["storage_tb"] += sum(d["gb"] for d in s["storage"]) / 1000
        ready = s["iommu"] and s["cpu"]["virtualization"]
        t["passthrough_ready"] += 1 if ready else 0
        per.append({"host": s["host"], "threads": s["cpu"]["threads"], "memory_gb": s["memory_gb"], "gpus": len(gpus),
                    "capture_cards": len(caps), "passthrough": "ready" if ready else
                    "turn on VT-d/AMD-Vi and IOMMU" if s["cpu"]["virtualization"] else "no virtualization"})
    # Budgets: one HD channel VM ~ 4 threads and 8 GB with its own card; a
    # render worker ~ 4 threads, 8 GB (shares GPUs); a software VMX stream
    # ~ 1 thread each way; a hardware encoder ~ 8 low-latency HD streams.
    channels = min(t["capture_cards"], t["threads"] // 4, int(t["memory_gb"] // 8)) if t["capture_cards"] else 0
    spare_threads = max(t["threads"] - channels * 4 - 4, 0)       # 4 for the hosts themselves
    spare_mem = max(t["memory_gb"] - channels * 8 - 4 * len(surveys), 0)
    renders = int(min(spare_threads // 4, spare_mem // 8))
    streams = t["hw_encoders"] * 8 + spare_threads // 2
    t["memory_gb"] = round(t["memory_gb"], 1)
    t["storage_tb"] = round(t["storage_tb"], 2)
    features = []
    if t["capture_cards"]:
        features.append(f"{channels} SDI/ASI channel{'s' if channels != 1 else ''} with their own cards")
    if t["gpus"]:
        features.append("GPU rendering and realtime 3D for the animation engine")
    if t["hw_encoders"]:
        features.append("hardware HEVC/AV1 streams for remote and weak links")
    if t["fast_links"]:
        features.append("uncompressed ST 2110 between machines on 10 GbE or faster")
    if t["passthrough_ready"]:
        features.append("guests with passed-through cards (isolated channels)")
    if len(surveys) > 1:
        features.append("work moves between machines; a failed machine's guests restart on another")
    return {"total": t, "machines": per,
            "can_run": {"channels": channels, "render_workers": renders, "vmx_streams": streams},
            "features": features}


def diff_capacity(before, after):
    """What joining a machine added, as lines for the UI ("+2 render workers")."""
    lines = []
    for k, label in (("channels", "channel"), ("render_workers", "render worker"), ("vmx_streams", "stream")):
        d = after["can_run"][k] - before["can_run"][k]
        if d:
            lines.append(f"{'+' if d > 0 else ''}{d} {label}{'s' if abs(d) != 1 else ''}")
    lines += [f"new: {f}" for f in after["features"] if not any(f.split()[1:] == g.split()[1:] for g in before["features"])]
    return lines


# ---- plan: guests against the machine ----

def plan(s, guests):
    """Check a guest layout and write the Proxmox settings for it.
    Returns (lines, problems)."""
    by_addr = {d["address"]: d for d in s["pci"]}
    lines, problems, taken = [], [], {}
    threads, used_threads, used_mem = s["cpu"]["threads"], 0, 0
    if not s["iommu"]:
        problems.append("IOMMU is off: turn on VT-d (Intel) or AMD-Vi in the firmware and add "
                        "intel_iommu=on or amd_iommu=on iommu=pt to the kernel command line")
    next_cpu = 2                       # leave the first two threads to the host
    for g in guests["guests"]:
        name, kind = g["name"], g.get("type", "vm")
        cores, mem = int(g.get("cores", 2)), int(g.get("memory_gb", 4))
        used_threads += cores
        used_mem += mem
        vmid = g.get("id")
        tool = "qm" if kind == "vm" else "pct"
        lines.append(f"# {name} ({kind}{', ' + g['role'] if g.get('role') else ''})")
        if kind == "vm":
            lines.append(f"qm create {vmid} --name {name} --machine q35 --bios ovmf --cores {cores} "
                         f"--memory {mem * 1024} --cpu host --numa 1 --balloon 0")
            if g.get("pin"):
                lines.append(f"qm set {vmid} --affinity {next_cpu}-{next_cpu + cores - 1}")
                next_cpu += cores
            if g.get("hugepages"):
                lines.append(f"qm set {vmid} --hugepages 1024")
            for i, addr in enumerate(g.get("passthrough", [])):
                d = by_addr.get(addr) or by_addr.get(addr + ".0")
                if not d:
                    problems.append(f"{name}: no PCI device {addr} on {s['host']}")
                    continue
                if d["address"] in taken:
                    problems.append(f"{name}: {addr} is already given to {taken[d['address']]}")
                    continue
                if d["boot_display"]:
                    problems.append(f"{name}: {addr} drives the host's own screen; pass through a second GPU, "
                                    "or run this machine headless")
                if d["passthrough"] == "shared-group":
                    problems.append(f"{name}: {addr} shares an IOMMU group with {', '.join(d['group_shares_with'])}; "
                                    "move the card to another slot, or those devices go with it")
                taken[d["address"]] = name
                slot = d["address"].rsplit(".", 1)[0]
                lines.append(f"qm set {vmid} --hostpci{i} {slot},pcie=1" + (",x-vga=1" if d["kind"] == "gpu" else ""))
        else:
            lines.append(f"pct create {vmid} {g.get('template', 'local:vztmpl/debian-13-standard.tar.zst')} "
                         f"--hostname {name} --cores {cores} --memory {mem * 1024} --unprivileged 1 --features nesting=1")
            if g.get("gpu_share"):
                # Containers share the host's GPUs through their device nodes (many at once, unlike a VM).
                lines.append(f"pct set {vmid} --dev0 /dev/dri/renderD128,gid=104")
        for k, v in (g.get("extra") or {}).items():
            lines.append(f"{tool} set {vmid} --{k} {v}")
        lines.append("")
    if used_threads > threads:
        problems.append(f"guests ask for {used_threads} cores and {s['host']} has {threads} threads; "
                        "channel VMs should never share cores, so give the others fewer")
    if used_mem > s["memory_gb"] - 4:
        problems.append(f"guests ask for {used_mem} GB and {s['host']} has {s['memory_gb']} GB (4 kept for the host)")
    return lines, problems


def main(argv):
    if not argv:
        sys.exit(__doc__)
    cmd, args = argv[0], list(argv[1:])
    as_json = "--json" in args
    args = [a for a in args if a != "--json"]
    if cmd == "survey":
        root = args[args.index("--sys") + 1] if "--sys" in args else "/"
        s = survey(root)
        if as_json:
            print(json.dumps(s, indent=1))
            return
        c = s["cpu"]
        print(f"{s['host']}: {c['model']}, {c['threads']} threads, {s['memory_gb']} GB, "
              f"virtualization {'on' if c['virtualization'] else 'off'}, IOMMU {'on' if s['iommu'] else 'off'}")
        for d in s["pci"]:
            extra = f"  {d['link_gbps']} GB/s" if d["link_gbps"] else ""
            print(f"  {d['address']}  {d['kind']:8s} {d['vendor_name']:18s} group {d['iommu_group'] or '-':4s} "
                  f"{d['passthrough']}{extra}{'  (host screen)' if d['boot_display'] else ''}")
        for n in s["network"]:
            print(f"  net {n['name']}: {n['mbps'] or '?'} Mb/s")
        return
    if cmd == "inventory":
        root = args[args.index("--sys") + 1] if "--sys" in args else "/"
        items = inventory(root)
        if as_json:
            print(json.dumps(items, indent=1))
            return
        for kind, types in sorted(count(items).items()):
            print(f"{kind + 's':9s} " + ", ".join(f"{n} {t}" for t, n in sorted(types.items())))
        for i in items:
            extra = ", ".join(i.get("codecs", [])) or i.get("connector") or ""
            print(f"  {i['kind']:8s} {i['type']:12s} {i['device']}  {extra}")
        return
    if cmd == "capacity":
        surveys = [json.load(open(p)) for p in args]
        c = capacity(surveys)
        if as_json:
            print(json.dumps(c, indent=1))
            return
        t, r = c["total"], c["can_run"]
        print(f"{t['machines']} machine(s): {t['threads']} threads, {t['memory_gb']} GB, {t['gpus']} GPUs, "
              f"{t['capture_cards']} capture cards, {t['storage_tb']} TB")
        print(f"can run: {r['channels']} channels, {r['render_workers']} render workers, {r['vmx_streams']} streams")
        for f in c["features"]:
            print(f"  + {f}")
        if len(surveys) > 1:
            for line in diff_capacity(capacity(surveys[:-1]), c):
                print(f"  {surveys[-1]['host']} adds: {line}")
        return
    if cmd == "plan":
        s, guests = json.load(open(args[0])), json.load(open(args[1]))
        lines, problems = plan(s, guests)
        print("\n".join(lines))
        for p in problems:
            print(f"problem: {p}", file=sys.stderr)
        sys.exit(1 if problems else 0)
    sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
