# Bringing the broadcast engine in

The Windows broadcast engine (the ATSC encoder that feeds the DekTec card)
comes into PlayPlay OS whole, rebuilt on Linux as video core nodes. Its own
design documents are the specification; nothing is copied that is a
password, a station detail or closed vendor code.

| Engine part | What it does | PlayPlay OS home | State |
|---|---|---|---|
| MPEG-2 encoder (x262, patched) | ATSC MPEG-2 video, statmux rate moves, captions and AFD as A/53 user data | `encode/` (`Mpeg2Encoder`, `Mpeg2EncodeNode`), `third_party/x262` | **Done** in phase 0. 1080i with captions and AFD decodes cleanly in ffmpeg; no allocations while running. |
| Media clock disciplined to the output buffer | The house clock is steered by a PI loop so the output card's buffer stays at its target fill | `core` clock, steered by the output node | Phase 1, with the output node |
| NDI capture | One framesync per sender, read once per tick, never blocking; NDI's SDK is loaded at run time | Source plugin over `plugin_abi` | Phase 1. NDI's SDK is closed; it is installed by the user and never shipped here. |
| File source | Decode thread ahead of air, frames mapped to the house clock by index | Media player | Phase 2 |
| Video processing | Deblock at source size, scale + convert once, interlace, optional VapourSynth cleanup, shared between channels with the same settings | GPU scale and convert nodes; VapourSynth as an optional plugin | Phase 1 (GPU path); VapourSynth later |
| Analyzer | Picture activity and scene cuts, feeding the statistical multiplexer | A small node after processing | Phase 2, with statmux |
| H.264 encoders | x264 and hardware encoders, with hot swap rules | `encode/`; hardware through VA-API | Phase 2 |
| Audio chain | Peak limiter, down-mix, AC-3 (also E-AC-3, MP2, AAC) in 1536-sample frames | Audio nodes; AC-3 in `atsc/` (`Ac3Encoder`, on libavcodec) | AC-3 **done** in phase 0 (stereo and 5.1, dialnorm set from loudness). Limiter and down-mix in phase 1. |
| Statistical multiplexer | Demand from bits x quantiser step and picture activity, water-fill, hysteresis, slew, break-before-make, squeeze on low mux slack | `atsc/statmux.hpp` (`Statmux`) | **Done**: water fill on bits x quantiser step with weights, floors, ceilings and fixed channels, scene-cut boost, hysteresis, slew, break-before-make and squeeze. Tested with three real x262 encoders into one mux. Picture activity from the analyser is still to add. |
| Transport stream mux | CBR mux at 19.39 Mb/s, one PES per audio frame, paced audio, deadline interleaver so one stalled program never holds up the others | `atsc/` (`AtscMux`); a graph node in phase 2 | **Done** in phase 0: exact-rate PCR, earliest-deadline interleaver, nothing late in tests. See [atsc.md](atsc.md). |
| PSIP / EPG | Tables built from the PLAY PLAY schedule database | `atsc/` (`make_mgt`, `make_tvct`, `make_stt`, `make_eit`), fed by the scheduler | Tables **done** in phase 0 (twelve hours of guide); the hourly grid and its guide entries are in `sched/` (see scheduling.md); the live feed into the encoder is next. |
| Output | DekTec ASI/RF, UDP, file; never hangs, keeps data across a reattach | Output plugins; DekTec through DekTec's own Linux SDK, installed by the user | Phase 2 (DekTec on the real-box run) |
| Overlays and their REST API | Graphics on each channel, driven over HTTP | Already covered by phase 0 graphics and browser inputs; the API comes with the control service | Phase 2 |
| Preview | Small pictures for the operator screens | Frame link (`link/`) | Phase 1 |
| Service, IPC, GUI | Engine service, control protocol, operator windows | Control service and operator UI | Phase 2-3 |

## Rules carried over

These come from the engine's measurements and stay true here.

- MPEG-2 for ATSC: legal sizes are 1920x1080, 1280x720, 704x480 and 640x480 (4:3 only). 640x360 is not legal MPEG-2.
- SD output signals SMPTE 170M colour; HD signals BT.709. Frames are never left untagged.
- Time base is 1/fps and pts is the frame index. MPEG-2 GOPs are closed, with a sequence header on every GOP.
- The VBV buffer is fixed when the encoder opens (MPEG-2 high level: 7,995,392 bits); the statistical multiplexer moves only the rate.
- The sequence header keeps signalling one rate for the whole sequence, even when the rate moves (x262 patch 0002).
- The engine measured x262 as below a tuned FFmpeg MPEG-2 encoder in quality on its older x262 build. PlayPlay OS uses current upstream x262; a quality comparison against FFmpeg's encoder belongs to the phase 2 statmux work.

## Open engineering points

- Debian's libx264 and x262 export the same function names. PlayPlay OS links x262 statically; if one process ever needs H.264 from libx264 too, x262's symbols must be renamed at build time first.
- DekTec's and NDI's SDKs are closed. PlayPlay OS loads them at run time from wherever the user installed them and never redistributes them.
