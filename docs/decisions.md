# Decisions

Decisions that shape the whole project, in the order they were made.

| # | Decision | Date |
|---|---|---|
| 1 | Linux is the base. Existing Windows systems keep running until the Linux pilot passes. | 2026-12-14 |
| 2 | Debian stable (13, trixie) with Debian's own PREEMPT_RT kernel, as an image-based appliance. | 2026-12-15 |
| 3 | Minimum hardware is an old 64-bit PC. One engine scales down to SD on the CPU; no separate 32-bit build. | 2026-12-14 |
| 4 | The core is built around video and audio: one frame graph, one clock, highly optimized. | 2026-12-14 |
| 5 | Zero-copy, hardware-accelerated video pipes are built first, ahead of scheduling, switching and upscaling. | 2026-12-14 |
| 6 | The pilot runs in a virtual machine (VirtualBox) with fixed CPU and memory limits, then a short bare-metal SDI run before any station moves. | 2026-12-15 |
| 7 | GPL version 3 or later for everything. No paid edition. | 2026-12-14 |
| 8 | Publish after the phase 0 cleanup, on the founder's go-ahead. | 2026-12-14 |
| 9 | libobs is not used. Scenes, sources and transitions are rebuilt as video core nodes. | 2026-12-14 |
| 10 | A clean rebuild in a new repository. The previous Windows engine and its parity matrix are the specification; no code is ported. | 2026-12-14 |
| 11 | Every layer of the OS, from kernel to screen, is chosen and tuned for video handling. | 2026-12-14 |
