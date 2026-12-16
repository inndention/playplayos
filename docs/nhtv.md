# No Humans TV

No Humans TV is a deterministic, agent-run production for PlayPlay OS. Its
flagship is the live call-in show *42¢ After Dark LIVE*, and it has
spin-offs. All of it is built into the same C++ engine as the rest of
PlayPlay OS. It keeps the show's data contracts and tool names. It never
uses diffusion video: every picture comes from code (puppets, CG, shaders),
so the same inputs always give the same output.

Ground rules:

- **Two clocks.** LIVE runs on the wall clock. BATCH renders are
  frame-locked: the frame number and the frame rate set the time, audio is
  locked to 48 kHz samples (`frame * 48000 / fps`), and no render loop reads
  the wall clock.
- **Agents act only through the command layer** (the same `bus.*`,
  `playout.*` and other actions the operator, `pp` and the API use). The
  operator's override panel always wins.
- **No LLM agents until phases 1 to 4 pass their local, deterministic tests.**
- **The phone system is left alone.** The call-in bridge (phase 4) connects
  to it only when the station owner says so.

## Phase 1: audio buses and the ISO stem recorder (done)

Four stereo buses at 48 kHz (`show/include/playplay/show/buses.hpp`):

| Bus | What it carries |
| --- | --- |
| `BUS_TX_MAIN` | the program mix that goes out |
| `BUS_CALLER_MIXMINUS` | the program without the callers' own voices, sent back down the phone so callers don't hear themselves |
| `BUS_TALKBACK_IFB` | the closed crew intercom (Mara the EP, Jo in the field, Keith's rack mic); never in the program |
| `BUS_RADIO_DOWNTHEDIAL` | the internet radio show (Ray Rusk and Danny Fader), with a cross-bleed into `BUS_TX_MAIN` that can be faded |

Channels: `gary` and `vixen` (the hosts) and `caller` go to the program.
`caller` is left out of the mix-minus. `talkback` goes to the intercom and
`radio` goes to the radio bus. Faders and the bleed move in straight lines
over a set number of samples. Each value is worked out from the sample
count, so the same commands on the same input give the same output to the
bit. The mix-minus is the program without the callers, to the bit.

The recorder (`show_audio.hpp`) writes one 24-bit 48 kHz Broadcast WAV per
channel: `gary_iso.wav`, `vixen_iso.wav`, `caller_iso.wav`,
`talkback_iso.wav` and `radio_iso.wav`. It records each channel's own sound
before its fader. With `buses=true` it also writes one file per bus. Files
go in `/srv/nhtv/archive/YYYY-MM-DD/stems/`. All the stems of a take start
on the same sample and carry the same BWF time reference (samples since
midnight), so they line up in any editor. A later take the same day gets
`_take2`, `_take3` and so on, and nothing is written over. The header is
updated every 5 seconds, so a stem cut off by a crash still opens.

On the box, the console runs the engine live in 10 ms blocks and counts
xruns. While it runs, it sends each bus to a PipeWire null sink of the same
name. The sinks live in the show's own PipeWire
(`playplay-show-audio.service` and `playplay-show-links.service`, socket in
`/run/playplay-pw`). That PipeWire leaves the sound cards to the console
and is separate from the desktop's own PipeWire.

Commands (`pp bus ...`, the API, and later the agents):

```
pp bus status meters=true
pp bus play radio /srv/nhtv/assets/radio-bed.wav loop=true
pp bus gain caller db=-6 ramp_ms=200
pp bus bleed db=-12 ramp_ms=500      # radio into the program
pp bus record on=true buses=true     # starts the live clock too
pp bus record on=false
pp bus live on=false
```

`bus.status` is read-only. `bus.record` changes files only. `bus.play`,
`bus.stop`, `bus.gain`, `bus.bleed` and `bus.live` change what goes out, so
unattended runs refuse them.

**Acceptance test 1** (`tests/test_buses.cpp`) plays two test WAVs, one into
`BUS_TX_MAIN` and one into `BUS_RADIO_DOWNTHEDIAL`. It starts a take, fades
the cross-bleed up to -6 dB over 100 ms, and then checks:

- no radio reaches the program before the bleed
- the ramp is a straight line, sample by sample
- the mix-minus is the program without the caller
- the intercom stays out
- every stem is 96,000 samples, starts on the same sample and has the right time reference
- the ISO stem matches the source exactly
- a second run gives byte-identical files
- there are no xruns

The box's self-test runs it too, and checks that the four sinks are in the
show's PipeWire.

## Phase 2: compositor and render (done)

The picture is drawn by code from three things only: the scene, the voice
stems and the frame number. There is no wall clock, no unseeded randomness
and no generated imagery, so frame 900 is the same picture whether it is
drawn first, last or alone, on any box.

Layers, back to front (`show/src/scene.cpp`):

1. **Set:** a gradient back wall with light columns, the floor and its edge,
   drawn once and kept.
2. **Monitor:** colour bars, a 12-bar level meter of one stem (the radio by
   default) or a still picture.
3. **Rigs:** the puppets. Body, collar, neck, ears, head (round or square),
   hair, eyes that blink at times set by the rig's name and look toward the
   other host, brows that lift with the voice, and a mouth whose shape comes
   from the voice. Rigs lower in the frame stand in front.
4. **Desk:** in front of the rigs.
5. **Shader:** none, `crt` (scanlines and vignette), `vignette`, or `grain`
   (seeded by the frame).
6. **CG:** any PlayPlay CG graphic (`cg::preset` or a file), cued in and out
   by frame with its own in, hold and out animations.

Shapes are filled with 4 x 4 samples per pixel, worked out row by row from
the shape's edges, so only edge pixels cost anything; a 1080p frame takes
about 15 ms on one core.

**Lip sync** (`show/src/lipsync.cpp`): each frame reads exactly the samples
that play during it (`frame * 48000 * den / num` up to the next frame), the
same clock the recorder uses, so a mouth can't drift from its voice. The
frame's loudness sets how far the mouth opens (-50 dB shut, -12 dB wide; it
opens at once and closes over a few frames). How often the wave crosses zero
picks the shape: bright sounds (ee, s) go wide, dark ones (oo, oh) go round,
and the rest open.

**Scenes** are JSON (`show/pack/after-dark/scene.json` is the show pack's):
`width`, `height`, `fps` (60 or a pair like `[30000, 1001]`), `frames`, and
`set`, `monitor`, `rigs`, `shader` and `cg` as above. Colours are `#rrggbb`
or `#rrggbbaa`. A rig names its `stem`: `gary` reads `gary_iso.wav` (or
`gary.wav`) from the stems folder.

**Batch render** with `playplay-nhtv`:

```sh
playplay-nhtv demo-stems /tmp/stems                 # made-up voices to try it with
playplay-nhtv render /usr/share/playplay/nhtv/after-dark/scene.json \
    --stems /tmp/stems --audio /tmp/stems/bus_tx_main.wav --out after-dark.mp4
playplay-nhtv render sample --stems /tmp/stems --hash  # no file, just the frames' hash
playplay-nhtv frame sample --stems /tmp/stems --frame 900 --out f900.png
```

Video goes to FFmpeg (H.264, with the WAV as AAC under it); a folder ending
in `/` gets numbered PNGs instead. Nothing is ever written over. Every render
prints a hash of all its frames, so two renders can be checked for a match.
On the console the same render runs in the background as `show.render`
(into `<archive>/renders/`), followed by `show.status` and stopped by
`show.render.stop`.

**Operator override:** `http://localhost:8080/control` has the override
button, the live clock and recorder, every channel's fader, the radio's
bleed, the four bus meters and the render. With the override on, every
`bus.*` and `show.*` change from an agent, an automation, a linked box or MCP
is refused until the operator hands the show back; the operator and the `pp`
command line still work, and reading still works for everyone.
`show.override` itself is only for people. The page answers only on the box
itself, whatever address the console listens on.

**Acceptance** (`ctest -R nhtv_render_30s`): the show pack's scene renders
30 s at 1080p60 (1800 frames) from the stems twice with the same hash, and,
with FFmpeg, makes the video with sound and every frame. `test_show_render`
checks the drawing, lip sync to the frame, the same frame in any order,
mouths open in the picture when their voice speaks, the shaders and CG cues.

## Phase 3: station ledger

- `karend` events in `events.jsonl`, keyed by `frame_index`
- ad traffic with `SLOT_COLLISION` checks
- a shift ledger with `DUPLICATE_PRESENCE` checks
- a telemetry poller
- an incidents table, served at `GET /incidents/today`

## Phase 4: call-in bridge

Callers in and out through the show's buses (callers hear
`BUS_CALLER_MIXMINUS`). It connects to the phone system only when the
station owner says so.

## Then: the agents

Agents come only after phases 1 to 4 pass. They are sandboxed and use the
command layer alone, and the override panel always wins.
