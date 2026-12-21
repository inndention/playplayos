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
| 12 | Graphics (keyers, mixer transitions, text, lower thirds, crawls) are video core nodes, built in phase 0 ahead of phase 1. Graphics are premultiplied BGRA; keying is done in BT.709 limited range straight onto the 4:2:2 picture. | 2026-12-15 |
| 13 | Any web page can be assigned to any input as a native browser source. Each page runs in its own browser host process, drawn offscreen with no display, so a crashed or hung page never stops the air path; it is restarted and the last good picture is held. | 2026-12-15 |
| 14 | The browser engine is WPE WebKit (Debian packages it), not Chromium Embedded Framework. Pictures cross a shared-memory frame link now; GPU (DMA-BUF) hand-off and per-page sound routing through PipeWire follow in phase 1. | 2026-12-15 |
| 15 | The realtime kernel boots with `efi=runtime`, so the boot loader can tell the system which root slot to use. Firmware runtime calls happen only at boot and in boot tools, never on the air path. | 2026-12-15 |
| 16 | All of broadcast_gui's technology comes into PlayPlay OS, in this public GPL repository, rebuilt as video core nodes. Passwords, station details and closed vendor code (DekTec's SDK, NDI's SDK) stay out; those SDKs are loaded from the system at run time. | 2026-12-15 |
| 17 | MPEG-2 video is encoded with x262 pinned upstream plus our four patches (fixed sequence-header rate for statistical multiplexing, A/53 user-data placement, exported quantiser step). x262 is linked statically from a private prefix because Debian's libx264 shares its library name. | 2026-12-15 |
| 18 | The system slots are read-only and fixed in size. A writable data partition is built into the image and mounted on `/var` by its label, so services can keep logs and state on the very first boot; it grows over the rest of the disk on first boot. | 2026-12-15 |
