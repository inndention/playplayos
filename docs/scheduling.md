# Scheduling: the hourly grid and recipes

The `sched/` library plans what airs. It knows nothing about video: it turns
a library of assets, a set of hour recipes and a week grid into a list of
items for each hour. The console's schedule windows edit it, and the same
plan feeds the program guide.

## The model

- **Asset**: one playable file with an id, a title, a category (for example
  `music`, `program`, `psa`, `id`), a folder and a length.
- **Recipe**: the pattern for one hour. It is a list of parts, each one of:
  - a **category**: pick from every asset in that category;
  - a **folder**: pick from one folder (for example `music/gospel`);
  - an **asset**: always this one file.

  Each part has a count (how many to play) and an optional target length.
  The parts repeat as turns until the hour is full (`cycles` = 0) or for a
  set number of turns. Whatever is left before the top of the hour is
  filled from the recipe's fill category, longest fitting item first.
- **Week grid**: a recipe name for each hour of each weekday (Monday to
  Sunday, 00 to 23). A **dated** day replaces the week grid for that date,
  for holidays and specials.

## How an hour is planned

1. Turns run through the recipe's parts in order.
2. Within a part, the asset that aired least recently comes first
   (rotation), and nothing repeats inside the separation window (two hours
   by default).
3. Lengths follow a ladder when a part has a target: an item on the mark
   (within 15% or 20 s, whichever is larger), then two items that add up to
   the mark, then the closest item within the band, then the closest item
   overall.
4. An hour never runs past the top of the hour. A turn that can't place its
   whole pattern is the last turn; the fill takes the rest.
5. Only short items (under 60 s, such as IDs and PSAs) may repeat within an
   hour.

Each planned hour carries warnings, shown in red on the grid: "nothing
scheduled", "no recipe called X", "only N of M turns fit", and "M:SS left
before the top of the hour" when the gap is larger than 30 s.

## The schedule file

The console keeps the schedule in `$STATE_DIRECTORY/schedule.txt`
(`--schedule PATH` picks another file, `--schedule off` uses the built-in
demo and saves nothing). It is plain text, one record per line, fields
separated by tabs:

```
asset   <id> <ms> <category> <folder> <title>
file    <id> <where its master file is: a path, or mesh://NODE/path>
recipe  <name> <cycles> <fill> <RRGGBB> <title>
part    <recipe> <category|folder|asset> <value> <count> <target ms>
week    <0-6> <24 recipe names, "-" for none>
dated   <YYYY-MM-DD> <24 recipe names>
```

Blank lines and lines starting with `#` are ignored. A bad line stops the
load and names the line; the console then starts on the demo and says so.
Saving writes a new file and renames it over the old one, so a power cut
never leaves half a schedule.

## The windows

| Window | What it does |
| --- | --- |
| Week grid | Seven days by 24 hours. Pick a recipe from the palette and click hours to paint it; the pick moves down an hour each time. `<`, This week and `>` move between weeks. Copy and paste a day, fill every empty hour of the week with the picked recipe, clear the picked hour, open the hour log, save. |
| Hour log | The planned items of the picked hour: start, length, title and category, with time filled and left and any warnings. |
| Recipes | The recipe list. For the picked recipe: turns per hour, each part with more, less and remove, and buttons to add a part for each category. |

Changes plan again at once, so the grid and the hour log always show what
would air.

## The guide

`sched::guide` lists what airs as entries (start, length, title), joining
hours of the same recipe into one entry. The ATSC EIT can be fed from it;
see [atsc.md](atsc.md).

The media cache (`media-cache.md`) uses the `file` lines to have every file
that airs in the next 24 hours on the box's own disk ahead of time.

## Not yet

- Feeding the live EIT from the guide in the running encoder.
- The spot generator.
- As-run logs and the link to the playout engine.
