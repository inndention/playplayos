<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# On Air

On Air is the channel itself: it plays the schedule, item after item, on
the console's PLAYOUT source, and keeps the as-run log. Put PLAYOUT on
program in the switcher and the channel is on air; the switcher, the
graphics and the CG channel work on top of it as usual.

## The window

- **On air now**: the tally (ON AIR, HELD or OFF), the title, where it
  came from (the schedule or added by hand), when it started, the time in
  and the time left, and a progress bar.
- **TAKE** ends the item on air and starts the next one now.
- **SKIP** drops the item on air (logged as skipped) and goes to the next.
- **DROP NEXT** takes the next item out without touching what is on air.
- **HOLD** freezes the picture on its last frame; the rundown waits.
  **RESUME** carries on from where it stopped.
- **STOP** stops the channel and stops following the schedule.
- **FOLLOW** turns following the schedule on or off (kept in the settings
  as `playout_follow`).
- **Rundown**: what comes next, with the time each item is due if nothing
  changes. Items added by hand have an orange edge; "no file" means the
  file isn't on this box yet. Pick a row to move it up or down, remove it
  or play it next.
- **Library**: search by title, filter by category, and put an item in
  the rundown with **Next** (after what is on air) or **Add** (at the end).
- **As-run**: the last lines of the log.

## Following the schedule

When FOLLOW is on, the rundown fills itself from the week grid: the
console plans the week the same way the hour log and the media cache do,
so On Air plays exactly what the hour log shows. It loads the hour on air
and the one after it, and tops up when less than ten minutes are left.
Items added by hand stay in front of the scheduled ones. An item whose
file isn't on the box still runs its length, on a dark plate, so the
channel keeps time.

The demo schedule never airs by itself: following needs a schedule file
(`--schedule PATH`).

## Files and sound

An item plays from the media cache first, then from its own file when
that is a path on this box. Items on another mesh node come once the media
cache has copied them.

Sound goes to the first sound card (`alsa:default`) when the box has one.
`PLAYPLAY_PLAYOUT_AUDIO` sets it: `alsa:DEVICE`, `pulse` or `off`. If the
sound device can't be opened, the item plays without sound and the status
line says why.

## The as-run log

One CSV file a day in `<state folder>/asrun/YYYY-MM-DD.csv` (the box's
local date of the start time):

    start_utc,seconds,id,title,category,ended,source

`ended` is `played`, `taken`, `skipped` or `stopped`; `source` is
`schedule` or `manual`. Nothing is written without a state folder.

## Actions

`playout.status` reads the channel. `playout.take`, `playout.skip`,
`playout.skip_next`, `playout.hold`, `playout.resume`, `playout.stop`,
`playout.follow` and `playout.add` change what is on air, so they count as
on-air actions: the assistant asks first unless Settings lets it act on
air, and unattended automations never run them.
