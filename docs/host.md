# PlayPlay Host: a hypervisor for a media studio

PlayPlay OS is taking the shape of a hypervisor host, in the way Proxmox VE
is: one host kernel on the machine, and every studio part in its own guest,
with the cards it needs passed straight through to it. A crash in the edit
suite can't touch air, a render can't starve a channel, and adding a machine
adds to the same studio instead of bolting on another box.

This page is the plan and the first tools. The studio fabric that makes all
the guests and machines feel like one desktop is in [fabric](fabric.md).

## The shape

**The host.** Debian with Proxmox VE (KVM virtual machines, LXC containers,
ZFS storage, clustering, backups and a web console) and the PlayPlay add-on
on top: these host tools, passthrough profiles, guest templates and the
fabric master. The host itself runs nothing on air.

**The guests.**

| Guest | Kind | Gets | Runs |
| --- | --- | --- | --- |
| Channel (one per channel) | VM | Its own DeckLink, DekTec or AJA card by passthrough, pinned cores, huge pages | The playout engine, CG, ATSC/ASI out |
| Studio workstation | VM | A passed-through GPU, USB controllers (control surfaces, keyboards), the audio interface | Plasma, Star Edit, PlayPlay Studio, GIMP, VLC |
| Render and AI | Container | Shares the GPUs through their device nodes (many containers at once) | The animation engine, Whisper, Kokoro, ffmpeg workers |
| Services | Container | Network, storage | The fabric master, the asset library, media server and WebRTC, Samba, the mesh |

Containers share one GPU between them; a VM owns the GPU it's given. So the
work that needs a whole card (a channel's SDI card, the workstation's
screen) goes in VMs, and the work that wants a slice of a GPU goes in
containers.

**Passthrough.** The firmware's VT-d (Intel) or AMD-Vi must be on, and the
kernel booted with `intel_iommu=on` or `amd_iommu=on`, and `iommu=pt`. The
kernel then puts devices in IOMMU groups; a card passes through cleanly when
its group holds only it (and its own functions, like a GPU's sound). Network
cards that support SR-IOV can be split into virtual functions, one per guest,
for the NDI, OMT and ST 2110 networks.

**Storage.** One ZFS pool on the host, with a dataset for media and one for
the asset library, mounted into every guest that needs them, so every guest
sees the same files and the same characters.

## The tools

`host/pp_host.py` (also `playplay-studio host`) only reads and prints. It
never binds a driver, starts a guest or changes a setting.

```sh
playplay-studio host survey               # CPU, memory, GPUs, capture cards, network, storage, IOMMU groups
playplay-studio host inventory            # the real count: ports, inputs, outputs, encoder and decoder engines
playplay-studio host survey --json > a.json
playplay-studio host capacity a.json b.json   # what the machines add up to, and what b adds
playplay-studio host plan a.json host/guests/studio.json   # check a guest layout, print the qm/pct settings
```

**survey** reads `/proc` and `/sys`: every PCI device that matters, its IOMMU
group and whether it passes through cleanly (`clean`, `shared-group` with
what it shares with, or `no-iommu`), its PCIe link bandwidth, whether it
drives the host's own screen, and SR-IOV functions.

**inventory** counts what the drivers expose, never a guess from the model:

- professional video ports: one per connector the DeckLink (`/dev/blackmagic/io*`),
  AJA (`/dev/ajantv2*`) or DekTec (`/dev/Dta*`) driver makes; a card whose
  driver isn't loaded counts once, marked so;
- USB and other V4L2 capture inputs, ALSA inputs and outputs, network ports;
- encoder and decoder engines by type: NVIDIA (NVENC/NVDEC, from
  `nvidia-smi`), Intel (Quick Sync) and AMD (VCN), from `vainfo`, with the
  codecs each can do; and the software codecs ffmpeg has on the CPU.

**capacity** turns surveys into what the studio can run (channels, render
workers, streams) and the features they unlock (SDI channels, GPU rendering,
hardware HEVC/AV1 streams, uncompressed ST 2110, isolated channel guests,
moving work between machines), and says what the last machine added.

**plan** checks a guest layout against the machine and prints the Proxmox
settings for it (`qm create`, `--hostpci`, `--affinity`, huge pages, `pct`
with a shared render node). It stops on: IOMMU off, a card that shares its
group, a GPU that drives the host's screen, a card given to two guests, and
more cores or memory than the machine has. A person reads it and applies it.

`host/guests/studio.json` is a starting layout: two channel VMs, the studio
workstation, a render container and a services container.

## What this means for the pilot

The pilot VM on server2026 runs inside Windows (VirtualBox, with Hyper-V on),
so it can test the software but can't pass a real card through. The first
passthrough test needs a bare-metal PC with VT-d or AMD-Vi: install the host
there, run `survey`, put a DeckLink in its own group, and give it to a
channel VM.

## Next

1. The host installer image (Debian + Proxmox VE + the add-on) and guest
   templates from the image builder.
2. Passthrough profiles per card type (DeckLink, DekTec, AJA, GPUs) that the
   plan writes from.
3. The fabric's same-host windows and media over shared memory (see
   [fabric](fabric.md)).
