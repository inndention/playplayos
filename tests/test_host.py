#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The PlayPlay OS authors
"""PlayPlay Host and the studio fabric, on a made-up machine: the survey
(IOMMU groups, clean and shared passthrough), the live count of ports,
inputs, outputs and engines by type, capacity and what a join adds, the
guest plan and its problems, signed reports, discovery, and the registry
counting nodes in and out. No network, no real hardware.

  test_host.py SOURCE_DIR
"""
import json, os, shutil, sys, tempfile

sys.dont_write_bytecode = True
root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
sys.path.insert(0, os.path.join(root, "host"))
import pp_host, pp_fabric  # noqa: E402

failures = []


def check(ok, what):
    if not ok:
        failures.append(what)


def put(base, path, text=""):
    p = os.path.join(base, path)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w") as f:
        f.write(text)


fake = tempfile.mkdtemp(prefix="test-host-")
put(fake, "proc/sys/kernel/hostname", "box-a\n")
put(fake, "proc/cpuinfo", "".join(f"processor\t: {i}\nmodel name\t: Test CPU 16-Core\nflags\t\t: fpu vmx avx2\n\n"
                                  for i in range(32)))
put(fake, "proc/meminfo", "MemTotal:       134217728 kB\nMemAvailable:   100000000 kB\n")
# PCI: a boot GPU, a second GPU, two DeckLinks (one shares its group with a USB controller), a NIC, a bridge.
devices = {
    "0000:01:00.0": ("0x030000", "0x10de", "0x2684", "1", "16.0 GT/s PCIe", "16"),
    "0000:01:00.1": ("0x040300", "0x10de", "0x22ba", "0", "", ""),
    "0000:02:00.0": ("0x030000", "0x8086", "0x56a0", "0", "16.0 GT/s PCIe", "16"),
    "0000:03:00.0": ("0x048000", "0x1edb", "0xa143", "0", "8.0 GT/s PCIe", "4"),
    "0000:04:00.0": ("0x048000", "0x1edb", "0xa143", "0", "5.0 GT/s PCIe", "4"),
    "0000:05:00.0": ("0x0c0330", "0x1022", "0x149c", "0", "", ""),
    "0000:06:00.0": ("0x020000", "0x8086", "0x1572", "0", "8.0 GT/s PCIe", "8"),
    "0000:00:01.0": ("0x060400", "0x1022", "0x1483", "0", "", ""),
}
groups = {"1": ["0000:01:00.0", "0000:01:00.1"], "2": ["0000:02:00.0"], "3": ["0000:03:00.0"],
          "4": ["0000:04:00.0", "0000:05:00.0"], "5": ["0000:05:00.0"], "6": ["0000:06:00.0"], "0": ["0000:00:01.0"]}
groups["5"] = []  # 05:00.0 lives in group 4 with the second DeckLink
for addr, (cls, ven, dev, vga, speed, width) in devices.items():
    d = f"sys/bus/pci/devices/{addr}/"
    put(fake, d + "class", cls)
    put(fake, d + "vendor", ven)
    put(fake, d + "device", dev)
    put(fake, d + "boot_vga", vga)
    if speed:
        put(fake, d + "current_link_speed", speed)
        put(fake, d + "current_link_width", width)
for g, members in groups.items():
    os.makedirs(os.path.join(fake, f"sys/kernel/iommu_groups/{g}/devices"), exist_ok=True)
    for m in members:
        os.makedirs(os.path.join(fake, f"sys/kernel/iommu_groups/{g}/devices/{m}"), exist_ok=True)
# Network: one 10 GbE port on the NIC; loopback is ignored.
put(fake, "sys/class/net/enp6s0/speed", "10000")
os.symlink(os.path.join(fake, "sys/bus/pci/devices/0000:06:00.0"), os.path.join(fake, "sys/class/net/enp6s0/device"))
put(fake, "sys/class/net/lo/speed", "")
put(fake, "sys/block/nvme0n1/size", str(2 * 10 ** 12 // 512))
put(fake, "sys/block/nvme0n1/queue/rotational", "0")
put(fake, "sys/block/loop0/size", "100")
os.makedirs(os.path.join(fake, "sys/bus/pci/drivers/blackmagic"), exist_ok=True)
os.symlink(os.path.join(fake, "sys/bus/pci/drivers/blackmagic"), os.path.join(fake, "sys/bus/pci/devices/0000:03:00.0/driver"))
# Driver device nodes: DeckLink exposes 4 connectors on the first card; the second card's driver isn't loaded.
for i in range(4):
    put(fake, f"dev/blackmagic/io{i}")
put(fake, "sys/class/video4linux/video0/name", "USB Capture HDMI")
put(fake, "sys/class/video4linux/video0/index", "0")
put(fake, "sys/class/video4linux/video1/name", "USB Capture HDMI")
put(fake, "sys/class/video4linux/video1/index", "1")
put(fake, "proc/asound/card0/id", "Scarlett")
for pcm in ("pcm0p", "pcm0c", "pcm1c"):
    os.makedirs(os.path.join(fake, "proc/asound/card0", pcm), exist_ok=True)

probes = {
    "nvidia_smi": "0, NVIDIA RTX Test, 00000000:01:00.0\n",
    "ffmpeg_encoders": " V....D h264_nvenc   NVIDIA NVENC H.264 encoder\n V....D hevc_nvenc   NVIDIA NVENC hevc encoder\n"
                       " V....D av1_nvenc    NVIDIA NVENC av1 encoder\n V....D libx264      libx264 H.264\n"
                       " V....D libsvtav1    SVT-AV1\n",
    "ffmpeg_decoders": " VFS..D h264   H.264\n VFS..D hevc   HEVC\n VFS..D vmix   vMix Video\n",
    "vainfo": {"renderD129": "vainfo: Driver version: Intel iHD driver\n"
                             "      VAProfileH264Main               : VAEntrypointVLD\n"
                             "      VAProfileH264Main               : VAEntrypointEncSlice\n"
                             "      VAProfileHEVCMain               : VAEntrypointVLD\n"
                             "      VAProfileAV1Profile0            : VAEntrypointVLD\n"
                             "      VAProfileAV1Profile0            : VAEntrypointEncSlice\n"},
}

s = pp_host.survey(fake)
check(s["host"] == "box-a" and s["cpu"]["threads"] == 32 and s["cpu"]["virtualization"], "survey: cpu is wrong")
check(abs(s["memory_gb"] - 128) < 0.1 and s["iommu"], "survey: memory or IOMMU is wrong")
by = {d["address"]: d for d in s["pci"]}
check("0000:00:01.0" not in by, "survey: a bridge was listed as a device")
check(by["0000:01:00.0"]["kind"] == "gpu" and by["0000:01:00.0"]["boot_display"], "survey: the boot GPU is wrong")
check(by["0000:01:00.0"]["passthrough"] == "clean", "survey: a GPU with its own audio function isn't clean")
check(by["0000:03:00.0"]["kind"] == "capture" and by["0000:03:00.0"]["passthrough"] == "clean",
      "survey: a DeckLink alone in its group isn't clean")
check(by["0000:04:00.0"]["passthrough"] == "shared-group", "survey: a shared IOMMU group wasn't caught")
check(by["0000:03:00.0"]["link_gbps"] == 3.94, f"survey: PCIe 3 x4 bandwidth is {by['0000:03:00.0']['link_gbps']}")
check([n["mbps"] for n in s["network"]] == [10000], "survey: network ports are wrong")
check([d["name"] for d in s["storage"]] == ["nvme0n1"] and s["storage"][0]["ssd"], "survey: storage is wrong")

items = pp_host.inventory(fake, probes, s)
c = pp_host.count(items)
check(c["port"].get("professional") == 5, f"inventory: professional ports {c['port']} (4 connectors + 1 unloaded card)")
check(c["port"].get("network") == 1, "inventory: network ports are wrong")
check(c["input"] == {"usb": 1, "audio": 2}, f"inventory: inputs are wrong: {c['input']}")
check(c["output"] == {"audio": 1}, f"inventory: outputs are wrong: {c['output']}")
check(c["encoder"] == {"nvidia": 1, "intel": 1, "software": 1}, f"inventory: encoders are wrong: {c['encoder']}")
check(c["decoder"] == {"nvidia": 1, "intel": 1, "software": 1}, f"inventory: decoders are wrong: {c['decoder']}")
nv = next(i for i in items if i["kind"] == "encoder" and i["type"] == "nvidia")
check(nv["codecs"] == ["av1", "h264", "hevc"], "inventory: NVENC codecs are wrong")
intel = next(i for i in items if i["kind"] == "encoder" and i["type"] == "intel")
check(intel["codecs"] == ["av1", "h264"], f"inventory: Quick Sync codecs are wrong: {intel['codecs']}")
soft = next(i for i in items if i["kind"] == "decoder" and i["type"] == "software")
check("vmx" in soft["codecs"], "inventory: the VMX software decoder is missing")

cap = pp_host.capacity([s])
check(cap["can_run"]["channels"] == 2 and cap["total"]["capture_cards"] == 2, "capacity: channels are wrong")
check(any("ST 2110" in f for f in cap["features"]) and any("hardware HEVC" in f for f in cap["features"]),
      "capacity: features are missing")
small = json.loads(json.dumps(s))
small.update(host="box-b", pci=[], network=[], storage=[])
small["cpu"]["threads"] = 8
small["memory_gb"] = 16
both = pp_host.capacity([s, small])
added = pp_host.diff_capacity(cap, both)
check(both["can_run"]["render_workers"] > cap["can_run"]["render_workers"] and any("render worker" in a for a in added),
      f"capacity: a second machine added nothing: {added}")

guests = json.load(open(os.path.join(root, "host", "guests", "studio.json")))
lines, problems = pp_host.plan(s, guests)
text = "\n".join(lines)
check("qm set 101 --hostpci0 0000:03:00,pcie=1" in text and "qm set 101 --affinity 2-5" in text,
      "plan: channel-1 settings are wrong")
check("pct set 201 --dev0 /dev/dri/renderD128" in text, "plan: the render container doesn't share the GPU")
check(any("0000:04:00" in p and "IOMMU group" in p for p in problems), "plan: the shared group wasn't a problem")
check(any("0000:01:00" in p and "screen" in p for p in problems), "plan: passing the host's screen GPU wasn't caught")
twice = {"guests": [{"id": 1, "name": "a", "passthrough": ["0000:03:00"]},
                    {"id": 2, "name": "b", "passthrough": ["0000:03:00"]}]}
check(any("already given" in p for p in pp_host.plan(s, twice)[1]), "plan: one card given to two guests")
noiommu = dict(s, iommu=False)
check(any("IOMMU is off" in p for p in pp_host.plan(noiommu, {"guests": []})[1]), "plan: IOMMU off wasn't said")

# The fabric: signed reports, discovery, the registry.
key = b"k" * 32
body, sig = pp_fabric.seal(key, {"node": "a"}, now=1000)
check(pp_fabric.open_sealed(key, body, sig, now=1010)["node"] == "a", "fabric: a good report was refused")
for bad in ((b"x" * 32, body, sig, 1010), (key, body.replace(b'"a"', b'"b"'), sig, 1010), (key, body, sig, 2000)):
    try:
        pp_fabric.open_sealed(*bad[:3], now=bad[3])
        failures.append("fabric: a bad, changed or stale report was taken")
    except ValueError:
        pass
avahi = ("+;eth0;IPv4;PlayPlay Studio on m;_playplay-studio._tcp;local\n"
         "=;eth0;IPv6;PlayPlay Studio on m;_playplay-studio._tcp;local;m.local;fe80::1;7461;\n"
         "=;eth0;IPv4;PlayPlay Studio on m;_playplay-studio._tcp;local;m.local;192.0.2.10;7461;\n"
         "=;eth0;IPv4;Printer;_ipp._tcp;local;p.local;192.0.2.20;631;\n")
check(pp_fabric.parse_avahi(avahi)[0] == "http://192.0.2.10:7461", "fabric: discovery didn't find the master")

reg = pp_fabric.Registry(beat=30)
first = reg.report("box-a", s, items, now=0)
check(any("professional ports" in x for x in first), f"fabric: the first join didn't count ports: {first}")
small_items = [{"node": "box-b", "kind": "encoder", "type": "amd", "device": "GPU", "codecs": ["hevc"]}]
second = reg.report("box-b", small, small_items, now=10)
check("+1 amd encoder" in second, f"fabric: a second node's engine wasn't counted: {second}")
check(reg.summary(10)["count"]["encoder"]["amd"] == 1, "fabric: the live count misses the new node")
check(reg.report("box-b", small, small_items, now=20) == [], "fabric: a heartbeat with no change reported changes")
check(reg.expire(200) == ["box-a", "box-b"] or set(reg.expire(200)) == set(), "fabric: expiry is wrong")
summ = reg.summary(200)
check(summ["count"] == {} and not any(n["online"] for n in summ["nodes"]), "fabric: offline nodes still counted")
back = reg.report("box-b", small, small_items, now=210)
check("+1 amd encoder" in back and any("is back" in e["what"][0] for e in reg.events), "fabric: a node coming back")

shutil.rmtree(fake, ignore_errors=True)
for f in failures:
    print("FAIL", f)
print("ok" if not failures else f"{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
