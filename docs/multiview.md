# Multiviewer layouts

The Multiviewer window shows the standard view (preview, program and every
source) until you build layouts of your own. A layout is a grid of up to 8 by
8 cells with tiles on it. Each tile covers one or more cells, tiles may not
overlap, and every tile shows one source:

| Source        | What the tile shows                                              |
|---------------|------------------------------------------------------------------|
| `program`     | what is on air                                                   |
| `preview`     | what is up next                                                  |
| `input:N`     | switcher input N, counted from 1                                 |
| `link:<box>`  | a [linked box](links.md)'s program, as a still about once a second |
| `clock`       | the time of day                                                  |
| `empty`       | nothing                                                          |

Tiles carry a label bar (the source's own name unless you give one) and a
tally outline: red while the tile's source is on air, green while it is in
preview. Both can be turned off per layout.

## Building one

In the window, **New layout** adds the next ready-made layout: Quad, 3 by 3,
4 by 4, Program and 5, and Preview program and 8. **Layout** steps through
your layouts and the standard view. **Edit** puts a frame round each tile; a
click on a tile shows the next source in it. **Remove layout** removes the
one shown.

Layouts are kept in `multiviews.json` in the console's state folder, readable
only by its owner. Up to 16 can be saved.

## Sending one out

Each saved layout has a route, `multiview:1` to `multiview:16`, that an
output can carry like `program` or `preview` (see [inputs and outputs](io.md)).
The routed picture is the program's size. It is drawn every second frame, or
every third above 720p, so a 30 fps program gives a 15 or 10 picture a second
multiviewer, and held in between so the output never waits. A layout keeps
its route when it is changed; removing it leaves its output dark until it is
routed again.

## Linked boxes

A `link:<box>` tile asks that box for `console.still` about once a second
while a layout that uses it is shown or routed. The still is 256 by 144. A
box that doesn't answer is asked again after 5 seconds, and the tile shows
how old its last picture is.

## Actions

| Action          | Risk   | What it does                                                    |
|-----------------|--------|-----------------------------------------------------------------|
| `mv.list`       | Read   | layouts with their routes, the one shown, sources and presets   |
| `mv.save`       | Change | saves a layout, or one made from a preset with a new name       |
| `mv.tile`       | Change | changes one tile's source and label                             |
| `mv.show`       | Change | shows a layout (or Standard) in the window                      |
| `mv.remove`     | Remove | removes a layout                                                |
| `console.still` | Read   | a small still of program, preview or input:N, for linked boxes  |
