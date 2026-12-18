# Files

The Files window is the console's file manager. It shows files on this box
and on every node of the file mesh (see [the mesh service](mesh.md)), and it
moves files into the places the rest of PlayPlay OS uses: the media folder,
the schedule's library and Star Edit.

## The window

- **Places** on the left: Media (the media folder, `~/Media` unless
  `--media` says otherwise), Spots, Star Edit, Home, each share from the mesh
  config, then the mesh's nodes. **Find nodes** asks the bridge which nodes
  are online; nodes named by `node = NAME:URL` lines in the mesh config are
  always listed. A node that the bridge reaches only through a relay is
  marked "bridge only" and can't be opened from here.
- **Back**, **Up**, **Refresh** and the path box (type a folder, press
  Enter). On a node, the top level is its disks or shares.
- **Filter by name** narrows the list as you type.
- The list sorts by **Name**, **Size** or **Modified**; click the header
  again to reverse it. Folders always come first.
- Click a row to pick it; click a picked folder to open it. The box at the
  left of each row adds it to or takes it out of the picked files, so many
  files can be picked at once. **Pick all** and **Clear picks** do what they
  say.

## What it does with the picked files

| Button | What happens |
| --- | --- |
| Ingest as program / promo / ad / psa / music / id | Picks the library category |
| Ingest | Copies the files into the media folder (pulling them from the node when they are on another node), reads their length, and adds them to the schedule's library in that category |
| Add to schedule | Adds files on this box to the library where they are, without copying |
| Open in Star Edit | Puts the files in Star Edit's media list and brings Star Edit up |
| Watch for new files | Watches the mesh drop box (or `Media/Incoming`) and ingests each new video or sound file once it has stopped growing |
| Copy here | Copies files from the node being looked at into the media folder |
| Keep in sync here | Keeps the folder being looked at on another node (or the picked folder) copied into `media/NODE/FOLDER`; the mesh service checks it every 5 minutes, copies new files in and never removes anything (see [the mesh](mesh.md#keeping-media-in-step)) |
| Send to / Send | Picks a node, then sends the files into its drop box |
| New folder / Rename | Use the name box; Enter there renames the one picked item, or makes a folder when nothing is picked |
| To trash | Moves items into a `.trash` folder (beside the media folder, or in home); nothing is ever deleted |

The library learns a file's length from its headers: MP4 and MOV (the movie
header), WAV (byte rate and data size) and MPEG transport streams (the first
and last clock reference). A file whose length can't be read is still copied,
but stays out of the library, and the transfer says so.

Copies run one at a time on their own thread and show under the buttons with
a progress bar. A copy goes to a hidden `.part` file first and is renamed when
it is complete, so a half copy never looks finished; a name that is already
taken gets a number added. Pulls from other nodes pick up where an earlier
try stopped.

## Limits

- Files on other nodes are never renamed, moved or removed from here.
- PlayPlay OS never asks another node to run a command.
- The mesh token comes only from the mesh config, which must be readable by
  its owner alone.
