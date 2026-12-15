# Architecture

PlayPlay OS is not an operating system with a playout app on top. At its
centre is one video engine; the media player, switcher, upscaler, graphics,
encoders and scheduler are parts of it or controls for it.

## The frame graph

Every picture and every block of audio moves through one graph of nodes,
built and changed while it runs.

| Node type | Examples |
|---|---|
| Sources | File decoders (the media player), SDI, NDI, SRT and later ST 2110 inputs, cameras, HTML graphics, remote callers |
| Processors | Deinterlace, scale and AI upscale, colour and HDR conversion, frame-rate conversion, keyers, mixers, DVE, logos |
| Outputs | SDI and NDI out, ATSC and streaming encoders, recorders, multiviewer, confidence monitors |

The player, switcher and schedule never push pixels. They send commands to
the graph: "cue this clip", "take camera 2 at frame 108000", "start this
transition". A one-channel playout box and a ten-input live show are the same
engine with a different graph.

In phase 0, `core/` has the graph itself (`graph.hpp`): nodes are added and
connected, `build()` orders them and finds the air path, and `tick()` runs
each node once per output frame without allocating, locking or copying.

## Frames

- A frame belongs to a `FramePool` allocated and touched at start-up.
  Nodes hold it through `FrameRef`, a counted reference. Sharing a frame with
  five outputs costs five reference counts, not five copies.
- Every frame carries its description: size, pixel format, colour space
  (BT.601, 709, 2020), transfer (SDR, HLG, PQ), field order and rate.
  Interlaced material stays interlaced end to end.
- Ancillary data (timecode, CEA-708 captions, SCTE-104, AFD) rides on the
  frame in fixed-size fields, so no scale, switch or encode loses it.
- Phase 0 frames live in CPU memory. Phase 1 adds GPU frames shared as
  DMA-BUF handles: VA-API or NVDEC decode into GPU memory, Vulkan composites,
  VA-API or NVENC encodes, all from the same memory.

## Time

- Time on the air path is a frame count at an exact rate (`Rate{30000,1001}`).
  `frame_to_ns` and `ns_to_frame` convert exactly in both directions.
- Audio is locked to video by sample count: `samples_in_frame` gives the
  1601/1602 cadence at 29.97 and never drifts over a day.
- SMPTE drop-frame and non-drop timecode round-trip for every frame of a day.
- The output card's reference (or PTP later) will be the house clock. Each
  tick has a deadline; nodes off the air path that run late are skipped.

## Counters CI gates on

| Counter | Target on the air path |
|---|---|
| CPU frame copies | 0 |
| Heap allocations per tick | 0 |
| Program glitches (missing, repeated or skipped frames) | 0 |
| Tick time | within the tier's budget in `bench/budgets.json` |

## The operating system

| Layer | What runs there |
|---|---|
| Operator surfaces | Web console behind a login, local multiviewer, REST API |
| Broadcast services | The engine (one per channel), scheduler, graphics renderer, ingest, encoders |
| Platform services | Fleet agent, health and metrics, update agent, private-network management |
| Hardware | DeckLink, DekTec, NDI, AJA plugins; Intel, AMD and NVIDIA video; PipeWire audio |
| Base OS | Debian stable, PREEMPT_RT kernel, read-only system slots A and B, data partition |

Every layer gets a timing test: interrupt delay, frame delivery jitter, audio
drift and boot-to-picture time.
