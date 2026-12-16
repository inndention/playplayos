<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# The mesh

A PlayPlay OS box joins a station group's file mesh as one more peer, and
checks in with the group's fleet hub. The service is `playplay-meshd`
(the `playplay-mesh serve` command), and it speaks the file mesh's existing
wire format, so Windows peers and the mesh's bridge see the box like any
other node.

## What it does

- **Serves its shares.** Other nodes can list folders (`/api/browse`,
  `/api/browse-pick`), read files whole or by byte range (`/api/download`,
  `/api/preview-media`), read text (`/api/preview-text`), walk a folder
  (`/api/walk`), and see disk space (`/api/drives`).
- **Takes files into writable shares.** Chunked uploads that can be picked up
  again after a break (`/api/upload/init`, `/chunk`, `/complete`), transfers
  from another peer (`/api/transfer-receive`, plain or chunked bodies, with
  `rename`, `overwrite` or `skip` for a name that is taken), and new folders
  (`/api/create-folder`). A file only appears under its real name once it
  has arrived whole.
- **Announces itself to the bridge** every few seconds
  (`/api/agent/register`), and sends the index of its shares
  (`/api/watchdog/report`) only when something in them changed, at most
  every `index_s` seconds. A full report that changes nothing is what wears
  a bridge down, so the box never sends one.
- **Checks in with the fleet hub** (`/register`, standard 1) every hour, with
  its role (`playplay-os`), version, free space and shares. It never takes
  updates from the hub: the OS updates as a whole image.
- **Copies straight between peers.** `playplay-mesh pull` and `push` go peer
  to peer instead of through the bridge, and a pull that broke off picks up
  where it stopped.

## What it refuses

- **Remote commands.** `/api/exec` always answers 403. A broadcast box takes
  files, not shells.
- **Paths outside the shares.** Every path is resolved, links included, and
  must land inside a share; `..`, drive letters and links that lead out are
  refused. Uploads go only into shares marked `rw`.
- **Calls without the mesh token** (`x-agent-auth`, or `auth=` in the query).
  The token is compared in constant time and never logged, shown or written
  to the state file.
- **Changing shares or settings over the network.** They are set in the
  config file on the box.

## The config

The system slots are read-only, so the config lives on the data partition at
`/var/lib/playplay/mesh.conf`. It holds the mesh token, so it must belong to
`playplay` and be mode 600; the service refuses a token file that others can
read. Until the file exists the service doesn't start and nothing is sent.

```
# The node's name on the mesh (default: the host name)
name = studio-a
# The file mesh's bridge and the fleet hub (leave out to stay off either)
bridge = http://192.0.2.10:8080
hub = http://192.0.2.20:8790
# The mesh's shared token, from whoever runs the bridge
token = REPLACE-WITH-THE-MESH-TOKEN
# NAME:PATH, add :rw to take files in
share = media:/var/lib/playplay/media:rw
share = spots:/var/lib/playplay/Spots
# Where uploads with no folder go (default: the first rw share)
dropbox = /var/lib/playplay/media
port = 8899
# Nodes the Files window should list even without the bridge
node = Studio B:http://192.0.2.31:8899
```

Other keys: `listen` (default `0.0.0.0`), `node_id`, `announce_s` (5),
`index_s` (300), `checkin_s` (3600), `index_cap` (50000), `spool` (unfinished
uploads), `state` (`/run/playplay-mesh/state.json`), `role`.

`playplay-mesh check` says whether the config is good enough to start, and
`playplay-mesh status` shows whether the bridge and the hub were reached,
how many files are indexed, and how much went in and out.

## Commands

```
playplay-mesh nodes                                  # the mesh's nodes, from the bridge
playplay-mesh browse http://192.0.2.31:8899 media    # a folder on another node
playplay-mesh pull http://192.0.2.31:8899 'D:\Clips\open.mp4' /var/lib/playplay/media/open.mp4
playplay-mesh push http://192.0.2.31:8899 /var/lib/playplay/Spots/bakery.mp4 'D:\Dropbox' --conflict skip
```

The console's Files window uses the same config for the token, the bridge
and the `node` lines; see [Files](files.md).
