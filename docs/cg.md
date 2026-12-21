# CG editor

The **CG editor** window (launcher group AIR, letter T) makes animated
graphics and puts them on air. A graphic is a set of boxes, text, pictures
and clocks, each with its own **in** animation, **out** animation and an
optional **loop** while it is on screen.

## The CG channel

The switcher has a CG keyer above the lower third and crawl. One graphic is
on it at a time.

- **Send to CG** loads the graphic in the editor onto the channel without
  showing it.
- **Take in** loads it if it isn't already there, then plays its in
  animations. **Take out** plays its out animations.
- While a graphic is on air, **Set** on a field changes that field on air at
  once (a new name, a new score).
- The status line at the top shows what is on the channel and whether it is
  coming in, on, or going out.

## Making a graphic

- **Kind** and **New** start from one of ten ready-made kinds:
  `lower_third`, `lower_third_simple`, `bug`, `slate`, `breaking`, `ots`,
  `score`, `clock`, `headline` and `locator`.
- **Generate** makes one from a brief: the kind, a title and a second line,
  the pace (snappy, smooth or calm) and an accent colour. It fills the first
  two fields with the title and second line and recolours the accent.
- The preview plays the graphic in, holds it, and plays it out again, over a
  checker so you can see what is see-through. **Hold on** stops on the on
  state while you edit.
- Pick an element under the preview to edit it on the right: text (with
  `{field}` for a field), position and size, fill and text colour, text size
  and alignment, and its layer order.

## Animations

Each element has:

- **In** and **Out**: a move (`cut`, `fade`, `slide_left`, `slide_right`,
  `slide_up`, `slide_down`, `wipe_left`, `wipe_right`, `wipe_up`,
  `wipe_down`, `scale`, `type`), an ease (`linear`, `ease_in`, `ease_out`,
  `ease_in_out`, `back`), a length and a delay. Delays stagger elements, so a
  bar can wipe on before its name types in.
- **Loop**: `pulse`, `blink`, `bob`, `scroll` (for a ticker inside its box)
  or `shine` (a band of light across it), with a period and an amount.

The whole graphic has:

- **Hold**: take it out by itself after this long, or keep it up until it is
  taken out.
- **Repeat**: once, 1, 2, 3 or 5 more times, or forever, with a wait between
  runs. A bug that comes up every five minutes is a repeat with a long wait.

## Files

Graphics are JSON files (`playplay_cg: 1`) in the graphics folder, by default
`graphics` under the console's state folder. **Save** writes the file in one
step, **Duplicate** makes a copy with a new name, and **To trash** moves it to
`.trash` in the same folder; nothing is deleted. Graphic files are read with
limits (64 elements, sizes and times clamped) so a bad file can't stall the
console.

## Actions

The same things are actions in the command layer (see
[automation.md](automation.md)):

| Action | Risk | What it does |
| --- | --- | --- |
| `cg.presets` | read | The ready-made kinds, moves, eases and loops |
| `cg.list` | read | The library, what is being edited, what is on the channel |
| `cg.get` | read | A graphic as JSON |
| `cg.generate` | change | Make a graphic from a brief and open it in the editor |
| `cg.save` | change | Save the edited graphic, or a whole graphic given as JSON |
| `cg.take_in` | on air | Put a graphic on the CG channel and take it in |
| `cg.take_out` | on air | Take the CG channel's graphic out |
| `cg.set_field` | on air | Change a field of the graphic on air |

Because the last three are on-air actions, an unattended assistant run can't
use them, and an attended one asks first, as for any other on-air action.
