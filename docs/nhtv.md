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

## Phase 3: station ledger (done)

The station's ledger (`karend` in the spec) is part of the console. It keeps
two things under the show archive:

- `<archive>/<date>/events.jsonl`: one JSON line per event, written whole
  with one append, so other programs can add lines too. Each line starts with
  `frame_index`, then `utc`, `type`, `who` and `data`. The frame index counts
  60 fps frames from local midnight, the same clock as the ISO stems.
- `<archive>/karen_ledger.db` (SQLite): the spec's `incidents`, `ad_traffic`
  and `shift_ledger` tables. `ad_traffic` also keeps each slot's position,
  first frame, length and who booked it.

Event types are capital letters, digits and `_`. The ledger reads new lines
from the day's file each second (its own and anyone else's) and the
**incident tagger** turns them into incidents with a frame range:

| Tag | From | Frames |
| --- | --- | --- |
| `SLOT_COLLISION` | two ads in one break that overlap (or share a position when unscheduled) | the overlap |
| `CAM_3_ABANDONED` | `CAM_DROPOUT` of a camera named `CAM_3...` | to its `CAM_RESTORE`, or the show's end |
| `CALLER_HANGUP` | `CALLER_HANGUP` | 10 s before to 2 s after |
| `TALKBACK_DISTRESS` | `TALKBACK` with `distress` or at -3 dB or louder | 5 s each side; bursts within 10 s join |
| `SECOND_TAKE_REQUEST` | a second `TAKE` of one `line_id` | the first take to 5 s after the second |
| `BUDGET_OVERRUN` | `BUDGET_SPEND` passing the show's 42 cents | 5 s each side |

An incident starts as `PENDING`; its status (like `CLIPPED` or `AIRED`) and
spin-off survive a retag. Ads are booked with no lock on purpose (Artie,
Lena and Nia all write to the same breaks), and every overlap is logged as a
`SLOT_COLLISION` event. Clocking a worker in while they are already on shift
somewhere else logs `DUPLICATE_PRESENCE`.

**Telemetry:** every 5 s the ledger reads the CPU and GPU temperatures
(thermal zones, hwmon, `nvidia-smi` when it is there) and the load. Hot or
busy logs `HARDWARE_WARNING` (at most once a minute). A `THROW_TO_WEATHER`
event logs `WEATHER_TELEMETRY` and puts the temperatures and the forecast
(`MILD`, `WARM`, `HOT`, `THROTTLING`) on the weather CG card.

**Commands** (all through the command layer):

- `ledger.status`, `ledger.ads`, `ledger.shifts`, `ledger.incidents` read.
- `ledger.event` logs an event; `ledger.ad.book`, `ledger.shift.in`,
  `ledger.shift.out`, `ledger.incident.set` and `ledger.retag` change.
- While the operator override is on, `ledger.ad.*` is the operator's like
  `bus.*` and `show.*`; agents can still log events.
- `GET http://localhost:8080/incidents/today` (or `/incidents/2026-12-16`,
  with `?tag=CAM_3_ABANDONED`) returns the day's incidents with their frames
  and seconds. It answers only on the box itself; `POST /api/show` takes
  `ledger.*` too.

```sh
playplay-nhtv incidents /srv/nhtv/archive --tag SLOT_COLLISION
playplay-nhtv retag /srv/nhtv/archive --date 2026-12-16
playplay-nhtv telemetry
```

**Acceptance** (`test_console`): a double-booked break and a camera 3
dropout sent through `POST /api/show` come back from `GET /incidents/today`
as `SLOT_COLLISION` and `CAM_3_ABANDONED` with their frame ranges.
`test_ledger` checks the event file, the collisions, duplicate presence, every
tag's frames, the poller with made-up sensors, other programs' lines, a
reopened ledger and the midnight rollover.

## Phase 4: call-in bridge (done)

The bridge speaks **AudioSocket**, the small TCP framing that Asterisk's
`AudioSocket()` application and FreeSWITCH modules use: a type byte, a 16-bit
big-endian length, then the payload (`0x01` the call's 16-byte id, `0x10`
20 ms of 8 kHz 16-bit audio, `0x03` a keypad digit, `0x00` hang up). A SIP or
WebRTC gateway in front of it turns calls into AudioSocket lines.

**Off until a file turns it on.** The console opens the bridge only when
`<state_dir>/callin.conf` exists:

```ini
listen=127.0.0.1:9092     # 127.0.0.1 keeps it on the box itself
allow=192.0.2.10          # other addresses that may connect (comma list)
barge_in=on
hosts=gary,vixen          # the host channels a caller can cut off
```

Lines from anywhere but the box itself or the `allow` list are closed and
logged as `CALLER_REFUSED`. One caller is on air at a time; a second gets a
hang-up and `CALLER_BUSY`. Nothing here connects to a real phone system: that
is a separate step the station owner takes.

**Audio.** The caller's 8 kHz voice is brought up to 48 kHz (windowed-sinc,
whole-number ratios only) and fed to the `caller` channel, so it lands on the
buses and the ISO stems like any voice. The caller hears
`BUS_CALLER_MIXMINUS` (everything but themself), brought down to 8 kHz.

**Barge-in.** Each 20 ms chunk goes through a voice detector (an energy
detector with a noise floor that follows the line; Silero can replace it
behind the same `Vad` interface). On the second voiced chunk, with barge-in
on, the bridge:

1. fades out every host clip that is playing over 5 ms and stops it,
2. freezes that host's mouth at rest,
3. puts the host's rig in `listening_surprised` when the caller is at -12 dB
   or louder, otherwise `listening_annoyed`,
4. logs `BARGE_IN` with the line, the host, the state and the delay.

What the caller says, from when they start talking to when they stop, is
saved as a 16 kHz WAV under `<archive>/<date>/callers/` and transcribed with
Whisper through FFmpeg; the text is logged as `CALLER_UTTERANCE` for the
director. Other events are `CALLER_CONNECTED`, `CALLER_DTMF`, `CALLER_HANGUP`
(the caller hung up, which the ledger tags as an incident) and `CALL_ENDED`
(the operator or the bridge ended the call, which it doesn't).

**Rig states** are part of scenes too: a rig takes
`"states":[{"frame":120,"state":"listening_annoyed"}]` with `talking`,
`listening`, `listening_annoyed` or `listening_surprised`. A rig that isn't
talking keeps its mouth at rest even when its stem has sound.

**Commands:** `caller.status` and `caller.said` read; `caller.hangup` (on air),
`caller.bargein` and `show.rig` change. While the operator override is on,
`caller.*` belongs to the operator like `bus.*` and `show.*`. `POST /api/show`
takes `caller.*` too.

A stand-in phone line for trying it without a phone system:

```sh
playplay-nhtv phone 127.0.0.1:9092 --wav caller.wav --out heard.wav
```

**Acceptance** (`test_callin`): a test line connects over a real socket and
talks over a host who is mid-line. The host's audio is cut and the rig is in
`listening_annoyed` within 200 ms (about 25 ms measured on the build box);
the caller hears the host before and silence after. The test also checks the
resampler, the framing, the voice detector, the fades, the mix-minus, the
transcript and both kinds of hang-up.

## Episodes: a script to a finished show (done)

An episode is a JSON script (`show/pack/after-dark/ep01.json` is the first)
that `playplay-nhtv produce` turns into a show: every line voiced, laid out on
a frame-locked timeline, the hosts' mouths and moods cued, camera shots cut,
graphics placed, the ISO stems and the program mix written, and, with
`--render`, the MP4.

    playplay-nhtv produce EPISODE.json --out DIR [--engine auto|kokoro|espeak]
                          [--kokoro DIR] [--render] [--frames N]

The top level holds `episode_id`, `title`, `base_scene` (the set, rigs and
look; relative to the script), `monitor_stem`, `head`, `tail` and `gap` (in
seconds), `auto_cut`, `cameras` (shots by name: `x`, `y`, `zoom`) and `cast`.
A cast member has `name`, `rig` (the scene's rig they drive; none = heard, not
seen), `camera`, `kokoro` (the speaker number), `espeak` (the fallback voice),
`speed`, `pan`, `gain_db`, `phone` (sounds like an 8 kHz line) and `bus`
(`program`, or `talkback`, which stays off the program mix). A
`monitor_stem` that isn't a cast member carries every phone voice, so the
set's monitor shows the callers.

The beats run in order:

| Beat | Does |
| --- | --- |
| `{"say": id, "text": ...}` | A line, after the gap (`after` sets another). `cam` picks its shot; `mood` (with `mood_level`, 0 to 1.5) sets the speaker's emotion for the line and 1.5 s after; `gesture` cues the speaker's hands; `react` gives other rigs a listening state, an emotion, or `{"state", "mood", "level", "gesture"}` for about 3 s; `cut_in` starts it that many seconds into the line before and cuts that line off, with a BARGE_IN event and the host's `annoys` state (listening_annoyed by default) |
| `{"pause": s}` | Silence |
| `{"cam": NAME, "ease": s}` | A shot (eased over `ease` seconds); stops automatic cuts until `{"cam": "auto"}` |
| `{"cg": preset, "fields": {...}, "seconds": s}` | A graphic at the next line's start (`now` puts it up at once; `seconds` 0 keeps it to the end) |
| `{"event": TYPE, "who": ..., "data": {...}}` | An event in events.jsonl, for the ledger and the agents |

The output directory gets `stems/<id>_iso.wav` (24-bit 48 kHz mono, as long
as the show), `bus_tx_main.wav`, `scene.json` (renders again with
`playplay-nhtv render`), `lines.json` and `events.jsonl` (LINE, CAMERA_CUT,
CG, BARGE_IN and the script's own). Nothing there is overwritten.

The voices come from Kokoro through sherpa-onnx when its files are in
`--kokoro` (Settings downloads them to /var/lib/playplay/models/kokoro on a
box), else espeak-ng. The `episode` workflow in .github does the lot in the
cloud: it builds the speech engine, fetches the Kokoro release against a
pinned hash, produces the episode and keeps the files as an artifact. It runs
by hand or when an episode script changes, and nothing it makes is aired or
published.

## Deep puppets: expression and motion (done)

The goal was 10 to 100 times more animation and emotion. The rigs went
from about 14 flat shapes and 4 states to a layered face and body driven by
a performance engine, still drawn in code with no diffusion, still
frame-locked: the same frame is the same picture in any order.

| | Before | Now |
| --- | --- | --- |
| Face controls | open mouth, blink, look | 46 blend controls: inner and outer brows each side, upper and lower lids, eye wide, pupil size, cheek raise, nose wrinkle, smile and frown each side, jaw, mouth width, pucker, press, shift, upper and lower lip, teeth, blush, sweat, tears, anger vein, sparkle, shock lines, shake, tremble, lean, shrug, head tilt, turn and nod, gaze, energy, blink and breath rates |
| Emotions | 4 rig states | 27: neutral, happy, joy, laughing, sad, crying, angry, furious, annoyed, surprised, shocked, afraid, panicked, disgusted, smug, confused, skeptical, bored, tired, flirty, embarrassed, proud, worried, deadpan, excited, thinking, sarcastic |
| Hands | none | two arms with elbows (two-bone reach), five fingers each, 15 gestures: rest, open palms, point, shrug, fist, chest, chin, wave, facepalm, both up, finger up, arms crossed, thumbs up, cover mouth, stop hand |
| Motion | a sine bob | about 75 damped springs: head turn, tilt and nod, lean, sway, shoulders, hair follow-through, both hands, ten finger curls and every face control, so moves overshoot and settle |
| Drawing | circles and rectangles | any shape with smooth edges (non-zero winding, 4x4 coverage): almond eyelids with iris, pupil and catch lights; tapered brows; an open mouth with teeth, tongue and lips; five hair styles; lashes; lipstick; collars and lapels; breathing torso |

The engine reads the voice as well as the script. Phrases and syllable
onsets in each stem give nods, brow lifts and beat gestures on the stresses;
whoever is talking gets eye contact with the camera or the co-host, a
listener watches the speaker and sometimes nods along, and the monitor draws
eyes when a caller is on it. Blinks, saccades, fidgets and breathing come
from a seeded hash, so they never repeat a pattern and never change between
renders.

A rig in scene.json takes `hair_style` (cap, swoop, bob, spiky or bald),
`lashes`, `lips`, `mood` and `mood_level` (its resting feeling), `energy`
(how big it moves), `"emotions": [{"frame", "emotion", "intensity", "ease"}]`
and `"gestures": [{"frame", "gesture", "frames"}]`. The emotion `mood` in a
cue means back to the rig's own mood. Random access stays cheap: the springs
are saved every 32 frames, so any frame is at most 31 steps of simulation
away. On a 4-core box 1080p60 renders at 36.7 fps (the old rigs did 40.6).

## Robots: the station's look (done)

The cast are robots with old CRT monitors for heads, to match the station's
own art. A rig with `"head": "screen"` draws a dented grey metal case with a
vent, ear cans with knobs and an antenna whose red light blinks, over a
rusty neck, a tweed suit, a white shirt and a tie, with jointed metal hands.

The face is pixels on a dark screen, driven by the same 46 face controls as
the human puppets:

| Face control | On the screen |
|---|---|
| lids, squint, blink, cheek raise | the eye's lit cells, cut by a lid line; at rest the lids sit half shut |
| brow in, out and down | a bar of pixels over each eye that slants (hidden on a calm face) |
| gaze, pupil size | the eyes slide on the grid; a hotter core where they look |
| voice, jaw, smile, frown, pucker | the mouth's cells light like a level meter as the voice comes |
| tears, sweat, blush | pixels: falling blue drops, a pink patch |
| anger mark | the screen tints red and a mark pulses in the corner |
| sparkle, shock lines | twinkling plus signs; static across the screen |

`skin` is the case's metal, `eyes` the glow, `shirt` the suit, `accent` the
tie and `lips` (if set) the mouth. The set takes `curtain` (a folded red
stage curtain with a valance) and `phone` with `phone_x` (a rotary phone on
the desk). `show/pack/after-dark/bible.md` holds the crew, their wants,
flaws and running bits, the recurring sketch, and the episode and spin-off
ideas the writers' agents draw from.

## Then: the agents

Agents come only after phases 1 to 4 pass. They are sandboxed and use the
command layer alone, and the override panel always wins.
