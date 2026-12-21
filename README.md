# PlayPlay OS

PlayPlay OS is a broadcast operating system: a locked-down Debian appliance
that boots straight into a video engine built for playout, scheduling,
switching, graphics and encoding. Every layer, from the kernel to the screen,
is chosen and tuned for one job: frames arrive, get processed and leave on
time, every time.

It is free software under the GNU General Public License, version 3 or later.

> Status: **phase 0**. This repository holds the foundations: the frame graph
> core, the plugin interface, the CI gates and the Debian image scaffold. It
> does not play video yet. Do not put it on air.

## What is here

| Path | What it holds |
|---|---|
| `core/` | The video core: exact frame time, audio cadence, frames and frame pools, the lock-free queue and the frame graph |
| `plugins/` | The C plugin interface for hardware with proprietary SDKs, and a null output plugin as a template |
| `tests/` | Unit tests and the air-path gate (zero heap allocations and zero CPU frame copies per tick) |
| `bench/` | The frame graph benchmark and per-tier budgets |
| `tools/` | Licence-header check, benchmark budget check, secrets and station-data scan, on-box self-test |
| `image/` | The Debian (trixie) disk image, built with mkosi: real-time kernel, A/B system slots, data partition |
| `anim/` | The animation engine (shader libraries, film pass, parallax, motion comics) and PlayPlay Studio: studio projects, the undo tree, the master asset library |
| `host/` | The hypervisor host tools (survey, live hardware count, capacity, guest passthrough plan) and the studio fabric's join |
| `docs/` | Architecture, decisions, licensing notes, phases and the VM pilot; [host](docs/host.md) and [fabric](docs/fabric.md) for the hypervisor shape |

## Build and test

Debian 13 (trixie) or newer, or any Linux with GCC 13+ or Clang 17+ and CMake 3.25+:

```sh
sudo apt install build-essential cmake ninja-build python3
cmake --preset release
cmake --build --preset release
ctest --preset release
./build/release/bench/bench_graph | tee bench.json
python3 tools/check_bench.py bench/budgets.json bench.json ci
```

Presets: `debug`, `release` and `sanitize` (address and undefined-behaviour
sanitizers). Keep build directories off network or FUSE mounts that drop the
executable bit.

## Rules for the core

These hold from the first line and CI enforces the ones it can measure:

1. **Never copy what can be passed.** Frames move through the graph by
   reference. Any CPU copy of a whole frame goes through `copy_frame_pixels`,
   which counts it. The air path's target is zero.
2. **No waiting and no allocating on the air path.** Buffers come from pools
   filled at start-up; queues are lock-free.
3. **Exact time.** Time is a frame count at an exact rational rate such as
   30000/1001, never rounded seconds. Audio is locked to it by sample count.
4. **Air comes first.** A late branch that is not on air drops its own frames;
   the program output never waits for it.
5. **Measured every build.** Benchmarks have budgets per hardware tier and a
   change that breaks one fails CI.

## Licence

GPL-3.0-or-later. See `LICENSE` and `docs/licensing.md`. Vendor SDKs
(Blackmagic DeckLink, NDI, DekTec, AJA, NVIDIA) are never committed here.
