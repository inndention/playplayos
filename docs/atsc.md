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
| Statistical multiplexer for several channels | | `statmux.hpp`: `Statmux` |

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

## Statistical multiplexing

With several channels in one 19.39 Mb/s stream, a fixed split wastes bits:
a still slate gets as much as a football game. `Statmux` moves the bits to
where the pictures need them, twice a second.

- **Demand.** Each encoder reports every coded picture (type, size, quantiser
  step; the patched x262 exports the step). Size x step is the picture's
  complexity, the bits it would need at a step of one. A running average per
  picture type, mixed in the proportion the encoder sends them, is the
  channel's demand.
- **Water fill.** The video pool (the mux rate less tables, audio and packet
  overhead; `statmux_pool_kbps`) is shared so that every channel gets the
  same level x its demand x its weight, held between the channel's floor and
  ceiling. Channels of equal weight come out at about the same quantiser,
  which is the same picture quality. A weight of 2 asks for twice the bits.
  A channel marked fixed keeps a constant rate outside the pool.
- **Never more than it can use.** Once a channel's pictures would come out
  at the finest useful step (2 by default), more bits only make padding. Its
  share stops there and the rest goes to the others, or stays as null
  packets when nobody needs it.
- **Scene cuts.** A picture far more complex than usual for its type (2.5
  times by default) is a scene cut: the channel's demand is boosted at once
  for the next two decisions instead of waiting for the average. A jump that
  only comes from the encoder lowering its step, or refining at its finest
  step, is not counted.
- **Hysteresis and slew.** Changes under 4 % of the current rate are left
  alone, and a rate rises at most 6 Mb/s per second.
- **Break before make.** A rate that falls frees its bandwidth only at the
  next decision, once the encoder has slowed. While rates change, old and new
  together never add up to more than the pool.
- **Squeeze.** The mux reports its packets each decision. When fewer than
  0.5 % are null packets, or one went out late, the pool shrinks by 5 % a
  step (to 85 % at most); with room again it grows back 1 % a step.

The encoders run in constant-rate mode (`vbv_maxrate` equal to the rate, set
`maxrate_headroom` to 1.0): x262 follows a new rate within a picture or two
that way, where its average-rate mode remembers the whole run and takes
seconds. `step()` returns true when a rate changed; then pass each channel's
`rates()` to its encoder's `set_rate()`.

Everything is a setting in `StatmuxConfig`; `Statmux::check()` explains what
is wrong with one that can't work (for example floors that add up to more
than the pool).

## Checks

- `test_atsc`: section CRCs and fields read back as a receiver would; ten
  seconds of mux output with exact rate, unbroken continuity counters, an
  exact PCR, table gaps inside the limits, nothing late, every picture and
  audio frame back intact.
- `test_atsc_encode`: real x262 MPEG-2 (480i 16:9) and real AC-3 through the
  mux. CI decodes the stream with ffmpeg (no errors allowed) and checks it
  with TSDuck.
- `test_statmux`: the allocator on made-up pictures. Shares follow complexity
  and weight, floors, ceilings and fixed rates hold, the pool is never
  overrun even mid-change, rises are slew limited, a 1 % wobble changes
  nothing, scene cuts are answered at once, a channel gets no more than it
  can use, and a full mux squeezes the pool and lets it grow back.
- `test_statmux_encode`: three SD channels through x262 into one mux, the
  statmux moving each encoder's rate. A still picture stays at its floor, a
  hard channel gets the most, and when a second channel cuts to hard
  pictures halfway the statmux sees the cut and shares the pool between the
  two. Nothing is sent late. CI decodes the stream and checks it with TSDuck.
- All of them run in the image's self-test. The image carries TSDuck too (built from
  source by the image workflow, since Debian has no package), so the
  self-test also checks the stream with `tsanalyze` on the box.

## Still to come

- Joining the statmux to the running air chain (one encoder node per
  channel, the statmux on a half-second timer) when the multichannel output
  is set up in the I/O page, and picture activity from the analyser as a
  second demand signal ahead of the encoder.
- The live guide fed from the PlayPlay schedule. The schedule already lists its guide entries (`sched::guide`, see [scheduling](scheduling.md)); joining it to the running encoder is next.
- Output to a DekTec card through DekTec's own Linux SDK, which the user
  installs; nothing of DekTec's is in this repository.
- RRT and content advisories, and E-AC-3, when a station needs them.
