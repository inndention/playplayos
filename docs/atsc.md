# ATSC transport

`atsc/` makes the stream that goes to the transmitter: MPEG-2 video and AC-3
audio for one or more virtual channels, with the tables a receiver needs, in
one constant-rate transport stream at 19.392658 Mb/s (A/53). It is plain C++
on the air path; TSDuck is the outside checker, not a dependency.

## What is in it

| Part | Standard | Code |
|---|---|---|
| PAT, PMT (MPEG-2 video `0x02`, AC-3 `0x81` with its descriptor and language) | A/53 Part 3, ISO 13818-1 | `psip.hpp`: `make_pat`, `make_pmt` |
| MGT, TVCT (channel number, short name, service location) | A/65 | `make_mgt`, `make_tvct` |
| STT (GPS time, leap seconds) | A/65 | `make_stt` |
| EIT-0 to EIT-3 (twelve hours of guide, captions announced) | A/65 | `make_eit`, `AtscMux::set_events` |
| Constant-rate multiplexer | A/53 | `mux.hpp`: `AtscMux` |
| AC-3 audio, stereo or 5.1, dialnorm from loudness | A/52, A/85 | `ac3.hpp`: `Ac3Encoder` (libavcodec) |

Video comes from the patched x262 in `encode/` (captions and AFD already in
the pictures).

## How the mux sends

Every packet has a fixed slot, so the clock (PCR) is exact: packet *n* is at
*n* x 1504 bits / 19.392658 Mb/s. Each slot goes, in this order, to:

1. A table that is due. PAT every 90 ms, PMT 300 ms, MGT 140 ms, TVCT 350 ms,
   STT 950 ms, EIT-0 450 ms, EIT-1 to 3 every 2 s. All sit inside the A/53 and
   A/65 limits (100, 400, 150, 400, 1000 and 500 ms).
2. The clock, every 30 ms (A/53 allows 100 ms).
3. The waiting video or audio packet with the earliest decode time, if it is
   no more than 0.7 s ahead (so the decoder buffer cannot overfill).
4. A null packet.

A stream that stops never holds the others up, and nothing waits on a lock.
Input timestamps only need to be steady; the mux puts them on its own clock
when the first one arrives. Audio goes in as each picture comes out of the
video encoder, so the encoder's delay is matched.

## Checks

- `test_atsc`: section CRCs and fields read back as a receiver would; ten
  seconds of mux output with exact rate, unbroken continuity counters, an
  exact PCR, table gaps inside the limits, nothing late, every picture and
  audio frame back intact.
- `test_atsc_encode`: real x262 MPEG-2 (480i 16:9) and real AC-3 through the
  mux. CI decodes the stream with ffmpeg (no errors allowed) and checks it
  with TSDuck.
- Both run in the image's self-test. The image carries TSDuck too (built from
  source by the image workflow, since Debian has no package), so the
  self-test also checks the stream with `tsanalyze` on the box.

## Still to come

- Statistical multiplexing between channels (phase 2; the encoder side is
  ready).
- The live guide fed from the PlayPlay schedule. The schedule already lists its guide entries (`sched::guide`, see [scheduling](scheduling.md)); joining it to the running encoder is next.
- Output to a DekTec card through DekTec's own Linux SDK, which the user
  installs; nothing of DekTec's is in this repository.
- RRT and content advisories, and E-AC-3, when a station needs them.
