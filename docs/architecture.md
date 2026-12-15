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

## Graphics

Graphics live in `gfx/` and are ordinary frame graph nodes. A graphic is drawn
into a premultiplied BGRA8 frame with an *active* rectangle, so keying only
touches the pixels that carry the graphic.

- `DownstreamKeyer` keys a graphic over the programme. When it is off it
  passes the programme frame through untouched, with no copy.
- `Mixer` takes two sources. A cut swaps a pointer; a dissolve or wipe writes
  one pooled frame per tick.
- `GraphicLayer` hands finished graphics from a control thread to the air
  path through a lock-free queue. `Template` redraws only when a field
  changes (the lower third is one), and `Ticker` renders its strip once and
  moves it by the tick number, so a crawl costs one key pass per frame.
- Text uses FreeType; pictures are PNG.

Keying works directly on UYVY 4:2:2 in BT.709 limited range: each pixel
pair's chroma is blended with the average of the pair's two alphas.

## Browser inputs

Any web page can be an input. `BrowserInput` starts `playplay-browser-host`
as a separate process and talks to it over two channels:

- **The frame link** (`link/`): a sealed memfd holding a header, a ring of
  picture slots and a float audio ring. Slots move Free → Writing → Ready →
  Reading → Free with atomic compare-and-swap. The receiving side maps the
  slots straight into a `FramePool`, so a page's picture reaches the graph
  with zero copies, and every index read from shared memory is range-checked
  because the browser side is untrusted.
- **A control socket** for "load this address" and "reload".

`LinkSource` is the graph node. It takes the newest picture each tick
(repeating the last one if none arrived) and pulls exactly one frame of
sound. If the host dies or stops sending its heartbeat for 10 seconds,
the input restarts it with growing back-off (1 to 30 s) while the last good
picture stays on air.

Backends: `test` (moving picture and a 1 kHz tone, used by CI) and `wpe`
(WPE WebKit with the headless fdo backend, built when its packages are
present). Next: DMA-BUF hand-off to the GPU and a PipeWire sink per page so
page audio joins the house mix.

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
