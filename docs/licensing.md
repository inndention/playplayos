# Licensing

Not legal advice. A lawyer should check this before the first public release.

## The project's own code

Everything in this repository is GPL-3.0-or-later. Every source file says so
in an SPDX line, and CI checks it. There is no paid or closed edition, so
contributors sign off under the Developer Certificate of Origin instead of
signing a licence agreement.

## Third-party code

| Component | Licence | Notes |
|---|---|---|
| FFmpeg | LGPL or GPL, by build options | Use one documented build. Some encoders make the build GPL, which is compatible. |
| Qt (if used for the console) | LGPL-3.0 when linked dynamically | Compatible. |
| CasparCG | GPL-3.0-or-later | Compatible if code is borrowed. |
| libobs | GPL-2.0-or-later | Not used (decision 9). |
| Mesa, PipeWire, Vulkan loader | MIT-style or LGPL | Compatible. |
| AI upscaling models | Varies; some forbid commercial use | Check each model before it ships in an image. |

## Proprietary hardware SDKs: open question

DeckLink, NDI, DekTec and AJA SDKs are proprietary. They are never committed
here, and the user installs each vendor's runtime and accepts its terms.

Not settled: whether a plugin that uses one of these SDKs may be loaded into
the GPL-3 engine's own process and still be distributed. Two common ways to
handle it, to decide before phase 2:

1. **Out of process.** Each vendor plugin runs as its own program and
   exchanges frames with the engine over a local socket, passing GPU frames
   as DMA-BUF handles. This fits the zero-copy design and keeps a crashing
   driver away from the engine. It costs one hop per frame at the edge.
2. **A GPL section 7 additional permission** that lets the engine load
   plugins linked to named proprietary hardware SDKs. Only the copyright
   holders can grant it, so it is easiest to add before outside
   contributions arrive.

The NVIDIA driver and other GPU drivers are system components and are not
part of this question.

Where NDI stands now: the console loads an NDI runtime that the user
installed, with `dlopen`, into its own process. No NDI SDK file is copied or
shipped; the few call shapes it uses are written out from NDI's public
documentation in `console/src/ndi_abi.hpp`. The question above still needs
an answer before phase 2, and choosing option 1 would move NDI out of
process too.
