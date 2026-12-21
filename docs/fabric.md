# The studio fabric: many machines, one studio

Every studio part runs isolated in its own guest (see [host](host.md)), and
yet the studio should feel like one composed system: one desktop, one
routing grid, one set of devices, one asset library. The fabric is what
joins them. Adding a machine or a guest should feel like the studio growing,
not like another socket bolted on.

## What the fabric shares

Each node (the host, every VM and container, every other machine) runs a
small fabric agent that joins one studio and shares three things, and only
these, so the parts stay sealed from each other:

1. **Surfaces**: what an app shows, for the desktop on the screen node to
   composite.
2. **Media**: video and audio sources and receivers, in one routing graph
   across all the nodes.
3. **State**: projects, the asset library, the routing and the live count of
   hardware.

A guest that crashes shows "reconnecting" in place and picks up where it left
off; nothing else notices.

## A GUI that always feels local

- **Same host** (guests and containers on one machine): frames pass through
  shared GPU memory (dma-buf, PipeWire; ivshmem or virtio-gpu for VMs) with no
  copy and no network. It's a local window because it is one. The frame link
  (`link/`, a sealed memfd ring the engine already uses for the browser and
  capture agents) is the first piece of this.
- **Another machine, interface**: send the scene, not pixels. The console's
  UI is a retained scene, so the screen node draws it itself at full frame
  rate and only changes cross the network; text stays sharp and buttons
  answer at once.
- **Another machine, video and 3D views**: low-latency streams on the
  transport ladder below, with input sent back. Scrubbing, dragging and the
  cursor are drawn on the screen node first, so the round trip never shows.
- **Placement**: each piece of work runs near its data or near the screen,
  whichever feels faster, and can move between nodes without the window
  changing.

## Transport (all open source)

| Where | What | Why |
| --- | --- | --- |
| Same host | PipeWire with dma-buf, uncompressed | No copy, no network |
| Studio LAN | Open Media Transport (OMT, MIT), VMX codec | NDI-style: DNS-SD discovery, 4:2:2 with alpha, about 200 Mb/s at 1080p60 on one CPU core, 32 channels of float audio; FFmpeg and GStreamer support it |
| 10/25 GbE | SMPTE ST 2110, uncompressed, through Intel's Media Transport Library (BSD) | The heaviest program paths |
| Wi-Fi, remote sites | SRT with low-latency hardware HEVC or AV1 (VAAPI, NVENC, QSV) | Resends lost packets, encrypted |
| Registration and routing | NMOS IS-04 and IS-05 (nmos-cpp, Apache) | Every node's sources and receivers register the same way |

Real NDI stays as an optional bridge for gear that only speaks NDI.

### Dynamic quality

`link/include/playplay/link/quality.hpp` picks each stream's rung on each
link from three things: how dense the picture is (motion and detail, from the
encoder's stats), how much room the buses have (PCIe, memory and the encoder
at both ends), and the network (bitrate free, round trip, loss). The ladder,
best first: uncompressed, VMX high, VMX standard, VMX low, hardware HEVC,
hardware AV1.

- Program and air feeds are given room first; previews and multiviewer
  tiles step down first.
- It steps down at once when a rung stops fitting, and up only when the
  better rung fits with room to spare, so it never flaps. The sender
  switches on a frame boundary.
- A path that loses packets or has a long round trip gets a resilient rung
  (SRT with long-GOP hardware) when there's a hardware encoder.

`tests/test_quality.cpp` checks each case.

## Joining the studio

```sh
playplay-studio fabric master                 # on the services guest: announces _playplay-studio._tcp
playplay-studio fabric join --key FILE        # on every node: finds the master, reports, keeps reporting
playplay-studio fabric status --key FILE      # nodes, the live count, what the studio can run
```

1. The master announces itself on the LAN with DNS-SD
   (`_playplay-studio._tcp`), and makes a pairing key the first time (kept
   readable only by its owner). Each node gets a copy of the key once.
2. A node finds the master by itself, runs the survey and the inventory
   ([host](host.md)), and sends them, signed with the key (HMAC over the body
   with a time stamp, so a copied report can't be replayed; the key never
   crosses the network). It sends them again every 30 seconds, so the count
   stays real: a card pulled, a GPU added.
3. The master keeps the live count: device ports, hardware inputs and
   outputs, and encoder and decoder engines, each by type (NVIDIA, Intel,
   AMD, software, professional cards), across every node that is online. A
   node that misses three reports goes offline and its hardware leaves the
   count until it's back.
4. Every join, change and loss is an event saying what it added or took
   away ("+1 nvidia encoder", "+2 render workers", "new: uncompressed ST 2110
   between machines").
5. The console reads the master's registry: System health shows the count
   and what the studio can run, each event puts a note in the tray, and
   `studio.status` gives the whole picture to the assistant, `pp` and the API.

## Built, and next

Built: the survey, the live inventory, capacity and what a join adds, the
guest plan, discovery, signed reports, the master's registry, the console's
count and notes, and the quality controller.

Next, in order:

1. Same-host surfaces: guests' windows composited by the screen node over
   shared memory.
2. Scene sync: the console's UI drawn on a remote screen node from its scene.
3. Streamed views on the transport ladder (OMT, ST 2110, SRT), with local
   input prediction.
4. NMOS registration so the routing grid sees every node's sources.
