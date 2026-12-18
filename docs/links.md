# Linked boxes

PlayPlay boxes on the same network can be linked, so that one box can use
another box's actions: read its playlist and status, cue a clip, change a
setting, or (when allowed) change what it puts on air. A link is the base
for shared multiviewers, cloned playlists and running one box's channel from
another.

## Linking two boxes

Say a box called **Studio B** should be able to use **Studio A**.

1. On Studio A, open **Settings** (SYSTEM) and find **LINKED BOXES**. Turn
   **Box links** on. The line under it says the box is listening on port
   8092.
2. On Studio A, press **Show pairing code**. A code such as
   `K7QF-2MXA-PD9R-4WHN` shows for two minutes.
3. On Studio B, in the same section, type Studio A's address in
   **Other box's address** (for example `192.0.2.10`; `:8092` is added when no
   port is given) and the code in **Its pairing code**, then press **Link**
   or Enter.
4. Studio B says when the link is made. Studio A now lists "Studio B uses
   this box", and Studio B lists "This box uses Studio A".

A code works once and for two minutes. Three wrong tries use it up, and
Studio A raises an alert. To link the other way round as well, do the same
steps with the boxes swapped.

## What a linked box may do

Each box that uses this one has a level, set with its button in
**LINKED BOXES** on the box being used. A new link starts at **watch**.

| Button reads | Level | The linked box may |
| --- | --- | --- |
| Can: watch | `watch` | run actions that only read (status, playlists, lists) |
| Can: change off air | `run` | also run actions that change things but not what airs |
| Can: change what airs | `air` | also run actions that change what is on air |

Whatever the level, a linked box may never run actions that remove things,
actions that only the operator may run, or the `links.*` actions. **Forget**
ends a link at once on that side.

Pairing, levels and forgetting live only in the Settings window. None of them
is an action, so the API, `pp`, MCP, automations and the assistant can
neither read nor change them.

## Using a linked box

These actions work through the API, `pp`, MCP, automations and the assistant
like any other (see [automation](automation.md)).

| Action | Risk | What it does |
| --- | --- | --- |
| `links.list` | read | this box's name, whether box links are on, which boxes use this one (with their level) and which boxes this one uses |
| `links.read` | read | runs a read-only action on a linked box; gives back a job number |
| `links.call` | on air | runs any action on a linked box, within the level that box gave this one; gives back a job number |
| `links.result` | read | the state of a job: `waiting`, `running`, `done` (with the reply or the error) or `unknown` |

When a job ends, the event `links.reply` carries its job number, the box,
the action and the result. Calls run on their own worker, so a slow or
missing box never holds up the frame clock or what is on air.

`links.call` is an on-air action on this box because the other box may let
it change what airs there. An unattended automation that uses it needs the
same on-air allowance as any other on-air action.

## How it is kept safe

- **This network only.** Requests from outside the private ranges (10/8,
  172.16/12, 192.168/16, 169.254/16 and the box itself) are turned away.
- **The code never travels.** Pairing proves that both sides know the code
  without sending it, and the two boxes agree a new secret for the link.
- **Every call is signed** with that secret, and carries the time and a
  number used once. A call more than 60 seconds off this box's clock, a
  repeated call, or one with a changed body is refused. Replies are signed
  too, and the calling box refuses an unsigned or wrongly signed reply.
- The secrets live in `links.secret` in the state folder (mode 600). A
  file that other users can read is refused.

Keep the clocks of linked boxes in step (the image uses network time), since
calls more than a minute off are refused.

A linked box's program can also be a tile on a [multiviewer layout](multiview.md).

A channel can also mirror a linked box's channel, or copy its list to come: see [On Air](onair.md#sharing-a-channel-with-a-linked-box).
