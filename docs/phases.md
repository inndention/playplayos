# Build phases

Each phase ends with a gate that must pass before the next one starts.
Nothing in phases 0 to 3 touches an on-air machine.

| Phase | What gets built | Gate |
|---|---|---|
| 0. Foundations (this) | New repo, GPL-3 files, frame graph core, plugin interface, CI with tests, air-path gate, benchmark budgets, licence and secrets scans, Debian image scaffold | Clean CI on every commit; secrets scan with no findings; image boots in the VM and passes its self-test |
| 1. Video core | GPU frames (DMA-BUF, VA-API, NVDEC, Vulkan), house clock and deadline scheduler, file player, audio graph, previous features rebuilt as nodes | A file schedule plays to NDI and to a file for 24 hours with no dropped frames; zero CPU copies on the GPU path; a 24-hour schedule ends on the exact frame |
| 2. Hardware | DeckLink, DekTec, NDI, V4L2 and PipeWire plugins; GPU deinterlace, scaling and format conversion | Parity matrix on Linux matches the previous engine on the same box |
| 3. Image 0.1 | Read-only image with A/B updates, first-boot setup, services, private-network management, console login | Installs from USB and survives a pulled power cord mid-update |
| 4. Off-air pilot (MVP) | One real channel in a VM beside its Windows twin, same schedule | Two weeks with no dropped frames and no manual restarts; as-run log matches |
| 5. Fleet and production | Fleet management, over-the-air updates, failover pairs, BXF traffic, switcher mode, offline AI upscaling | First station moves, with its old box kept warm for a month |
| 6. Broadcast extras | ATSC encoder service, captions and EAS, loudness, real-time AI upscaling, panels, ISO record, ST 2110 and PTP | Each feature passes its own soak test before air |
| 7. Public release | Docs, installer image, community support | The founder decides it's ready |

## Phase 0 checklist

- [x] GPL-3 licence file and SPDX header on every source file
- [x] Repository layout, README, contributing (DCO), code of conduct, security
- [x] Frame graph core: exact time, audio cadence, timecode, frames, pools, lock-free queue, graph
- [x] Plugin C interface and a null output plugin
- [x] Tests, including the air-path gate (zero allocations, zero CPU copies)
- [x] Benchmark with per-tier budgets and a budget check
- [x] CI: GCC and Clang on Debian trixie, sanitizers, gate and benchmark, licence and secrets scans
- [x] Debian image scaffold (mkosi): RT kernel, A/B slots, data partition, self-test on boot
- [x] Graphics nodes: bars, downstream keyer, mixer (cut, dissolve, wipe), text, pictures, lower-third template, crawl, with their own air-path gate
- [x] Browser inputs: frame link (shared memory, zero copy, sound), browser host process with restart, test page backend
- [ ] WPE WebKit backend compiled and run on Debian (written; first compile is the browser-wpe CI job)
- [ ] First CI run on GitHub (needs the repository)
- [ ] First image build and boot in the pilot VM
- [ ] Parity matrix imported from the previous engine, scrubbed of station details
- [ ] Hardware budgets measured on the station and old-64-bit tiers
