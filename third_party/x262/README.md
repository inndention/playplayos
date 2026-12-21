# x262: MPEG-2 video encoder

PlayPlay OS encodes MPEG-2 video (ATSC A/53 and other MPEG-2 transmission)
with x262, the MPEG-2 encoder built on the x264 code base.

- Upstream: https://github.com/kierank/x262, pinned in `upstream/` as a git
  submodule at commit `ab1a8896` ("MPEG-2: make ip/pb ratios operate on qscale
  and retune defaults").
- Licence: GPL-2.0-or-later, used here under GPL-3.0-or-later.
- Our changes live in `patches/` and are applied by `tools/build-x262.sh` to
  a copy of the source, so the submodule always matches upstream exactly.

## Patches

| Patch | What it does |
|---|---|
| 0001 | Guards the MPEG-2 parts of the public header with `X264_MPEG2`, so programs that include `x264.h` see them, and adds `i_mpeg2_peak_bitrate`. |
| 0002 | Keeps the rate in every sequence header fixed at the peak set when the encoder opens, even when a statistical multiplexer moves the rate with `x264_encoder_reconfig` (ISO/IEC 13818-2 requires the signalled rate to stay the same for the whole sequence). Adds `--mpeg2-peak-bitrate` to the command line. |
| 0003 | Writes picture user data (captions, AFD) after the picture coding extension, where A/53 Part 4 requires it, instead of before it. |
| 0004 | Exports each picture's effective quantiser step as `prop.f_mpeg2_qscale`, so a statistical multiplexer can measure picture complexity. |

An older fix for AVX2 builds is no longer needed: upstream already has it at
the pinned commit.

## Building

```
git submodule update --init third_party/x262/upstream
tools/build-x262.sh /opt/playplay-x262
cmake -S . -B build -DPLAYPLAY_X262_PREFIX=/opt/playplay-x262
```

The script builds a static, position-independent library and runs x262's
own assembly self-checks. Debian's `libx264` has the same library name, so
x262 is linked statically from its own prefix and never installed
system-wide. Building needs `nasm`.
