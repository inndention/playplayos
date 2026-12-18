# The spot generator

The spot generator makes a short ad, promo, public service announcement or
announcement from a brief of a few lines: a script, a voice, a music bed,
scene pictures and a Star Edit project with a mixed soundtrack. An operator
looks it over, approves it, and adds it to the schedule's library, where hour
recipes pick it up like any other spot. It is a clean rebuild of the idea
behind the Windows Spot Lab, written from scratch with its own values.

It is in three parts:

- `spot/`: the library. The brief, the two script writers, the speech
  rewriter, the music composer, the voice engines, the mixer, the scene
  pictures and the job with its stages.
- The **Spot Lab** window on the operator desktop (in the launcher under MAKE).
- The `playplay-spot` command, for the shell and scripts.

## The brief

| Field | What it is |
| --- | --- |
| kind | ad, promo, psa or announcement |
| name | the business, show or cause; also the spot's folder and schedule id |
| headline | the one line that sums it up |
| points | what to say, up to 10 |
| action | the call to action; empty picks one that suits the kind |
| contact | a phone number, web address or place, shown and spoken |
| seconds | 6, 15, 30 or 60 from the buttons; 5 to 120 from the command line |
| aspect | 16:9, 9:16, 1:1 or 4:5 |
| mood | calm, warm, bright, news, urgent, sports, upbeat, solemn, cinematic, steady, quirky or night |
| writer | rules, or model (through the Star Edit model harness) |
| voice | auto, kokoro, piper, espeak or none, with a speed (Kokoro takes a speaker number) |
| music | composed, a WAV file, or none; its level and how far it dips under the voice |
| look | layout (standard, center, lower), two background colours and an accent, an optional photo, dip or cut |

## The stages

Each stage remembers what its inputs looked like when it last ran. Change the
brief and only the stages that depend on what changed go stale: a new mood
re-composes the music and puts the spot back together, but keeps the voice.

| Stage | Makes | Needs |
| --- | --- | --- |
| Brief | a brief with no problems | |
| Script and scenes | the scenes: headline, small text, narration | Brief |
| Voice | one WAV per scene | Script |
| Music | the bed, as long as the spot | Script |
| Look | one PNG per scene | Script |
| Put together | `spot.starproj` and `mix.wav` | Voice, Music, Look |
| Review | an operator's approval | Put together |
| Airing | the spot in the schedule's library | Review |

**Script.** The rules writer opens with the name and headline, gives each
point a scene while the word budget lasts (about 2.5 words a second, less a
second for breath), and closes with the call to action and contact. Points it
had no room for are listed as notes. A spot under 10 seconds is one scene.
The model writer asks the harness for the same shape as JSON and is told
never to invent facts; if no model answers it falls back to the rules.

**Speech.** Before the voice reads it, narration is rewritten the way a
person would say it: money, clock times, phone numbers digit by digit, years,
percents, ordinals, web addresses, and common street, day, month and state
abbreviations.

**Voice.** A piper voice when one is set up, then a Kokoro voice when its
files are in `/var/lib/playplay/models/kokoro` (the speech engine is in the
image, the voice files come from Settings), otherwise espeak-ng (in the
image). With `auto` and no engine at all, the spot is made without narration
and says so. A named engine that is missing is an error.

**Music.** The composer writes a bed for the mood: a pad, bass, an arpeggio,
a lead and drums, with a held final chord and fades. "New tune" changes the
variation. The mixer dips it under the voice with a short look-ahead so it
never swallows the first word.

**Look.** Each scene is drawn at the spot's size with its headline and small
text, shrunk to fit, over the gradient or the photo, with a progress bar.

**Put together.** The project has the scenes on V1 (dipping when the look
asks for it), a marker per scene, the narration on the Voice track and the
music on the Music track with volume keys that follow the voice. Open it in
Star Edit to change anything by hand.

**Review and Airing.** Changing anything after approval voids it. Adding to
the schedule needs an approval for the current version.

## Spot Lab

The left half is the brief: five text boxes (Tab moves down them, Enter
saves) and a row of buttons for each choice. Make it runs every stage that
isn't done. The right half shows each stage's state and what it said, a Run
button for the ones that can be run alone, and the scene pictures with their
lengths. Spots are kept one folder each under `~/PlayPlay/Spots`
(`--spots DIR` changes it); the window opens on the newest one, and Next
saved steps through the rest. Add to schedule puts the approved spot in the
open schedule's library; save the schedule from the week grid to keep it.

## The command

```
playplay-spot new DIR --name "Example Bakery" --headline "Fresh bread every morning" \
    --point "Open at 6 AM" --point "Cakes to order" --contact 555-0142 --seconds 15
playplay-spot run DIR all
playplay-spot status DIR
playplay-spot approve DIR
playplay-spot air DIR schedule.txt
playplay-spot say "Open at 6 AM on Main St."   # what the voice will read
```

`run --keys PATH` uses a model keys file for the model writer. No test ever
calls a paid model.
