# Automation and AI control

Everything the console's windows can do is also an **action**: a named
function with typed arguments, such as `switcher.take`, `graphics.crawl`,
`schedule.set_hour`, `edit.do`, `spot.run`, `files.ingest` or `files.send`.
One list of actions serves every way of driving the console:

- the **Assistant** window, where you ask a model in plain words and it runs
  actions for you,
- **Automations**, which run actions (or give the assistant a job) on a
  timer, at a time of day, or when something happens,
- the **HTTP API** and **MCP** endpoint, for scripts and outside agents,
- **`pp`**, the command line: chat with the assistant from a terminal, or run
  any action directly (see [pp](cli.md)); `playplayctl` is its plain
  JSON-in, JSON-out cousin for scripts.

Every call is checked against the action's arguments, runs on the console's
own thread, and goes into the activity log with who made it (`operator`,
`assistant`, `automation:NAME`, `api`, `mcp`, `cli`).

## Risk levels

Each action carries a risk level:

| Risk | Meaning | Examples |
| --- | --- | --- |
| `read` | only looks | `console.state`, `schedule.week`, `files.list` |
| `change` | changes the console but nothing on air | `switcher.preview`, `schedule.set_hour`, `edit.do` |
| `on-air` | changes what goes out | `switcher.take`, `graphics.lower_third`, `cast.start`, `automation.add` |
| `remove` | moves something to the trash | `files.trash`, `automation.remove` |

The assistant runs `read` and `change` actions straight away. An `on-air` or
`remove` action waits in the Assistant window for you to press **Allow** or
**Deny**, unless you turn that off in Settings. When nobody is there (an
automation's job for the assistant), those actions are refused instead.

Making, turning on or running an automation is itself `on-air`, so the
assistant can't use an automation to get round asking. No action reads or
changes a key, a token or a password, or the assistant's own permissions;
those change only in the Settings window. Nothing is ever deleted: trash
moves files to the trash folder.

## The API

The console's control server (`PLAYPLAY_LISTEN`, `127.0.0.1:8080` by
default, so only this box can reach it) answers these, each needing
`Authorization: Bearer <token>`:

| Method and path | What it does |
| --- | --- |
| `GET /api/v1/actions` | the actions, with a JSON Schema for each one's arguments |
| `POST /api/v1/call` | runs one: `{"action": "switcher.preview", "args": {"source": 2}}` |
| `GET /api/v1/events?after=N` | events after sequence number N (alerts, finished actions, ingests) |
| `GET /api/v1/log` | the last 200 calls and who made them |
| `POST /mcp` | Model Context Protocol (JSON-RPC 2.0): `initialize`, `tools/list`, `tools/call` |

The token is made the first time the console starts, as `api-token` in its
state folder (`/var/lib/playplay`), readable only by the console's user.
A call that fails answers `422` with `{"ok": false, "error": "..."}`.
An `X-PlayPlay-Who: NAME` header puts `api:NAME` in the log.

Run the console with `--no-api` to turn the API off.

### From a shell

```sh
sudo -u playplay playplayctl list
sudo -u playplay playplayctl call switcher.preview '{"source": 2}'
sudo -u playplay playplayctl call graphics.crawl '{"text": "School closings at 6", "show": true}'
sudo -u playplay playplayctl events 0
sudo -u playplay playplayctl log
```

### From an AI agent over MCP

Point an MCP client at `http://127.0.0.1:8080/mcp` with the bearer token.
Every action is a tool; on-air and remove tools carry `destructiveHint`.
Tools called this way run with the token's full authority, so give the token
only to agents you trust to run the console.

## Automations

An automation has a name, a trigger, and either a list of actions or a job for
the assistant:

```json
{
  "name": "Morning crawl",
  "when": "at 06:00",
  "calls": [
    {"action": "graphics.crawl", "args": {"text": "Good morning", "show": true}}
  ]
}
```

Triggers:

- `every 15m`, `every 2h`, `every 30s` (ten seconds at least),
- `at 06:00`, each day at that local time,
- `on EVENT`, when an event happens: `files.ingested`, `alert`,
  `action.done`, `automation.ran`, `render.done`, `render.failed`.

Make them in the Automations window, or with the `automation.add` action.
They are kept in `automations.json` in the state folder (mode 600). An `on`
automation runs at most once every two seconds and never starts itself.

## The assistant

The assistant talks to whichever model you set up for Star Edit (OpenRouter,
Anthropic, the Gemini command line, or a model on this box), with keys from
the key file in the state folder. It answers in a small JSON format: what to
say, which actions to call, and whether it is done. Results go back to it until
it says it is done, up to twelve turns per job. The current local time is in
its instructions, so "at six, put up the weather crawl" makes sense to it.

What it does shows up as cards in the chat: an hour of the schedule, the week,
the program or preview picture, a graphic it made, transfers and render jobs,
each with buttons (see [pp](cli.md#cards)). It can show one on purpose with the
`ui.show` action. The same conversation can be had from a terminal with `pp`.

## The Settings window

Open **Settings** from the launcher (SYSTEM). Only the operator at the console
changes what is here; none of it is an action, so the API, MCP, automations and
the assistant can neither read nor change it.

- **Model keys**: paste an OpenRouter, Anthropic or Gemini key and press Enter
  or **Save keys**. Keys go to `ai-keys` in the state folder (mode 600), which
  Star Edit, Spot Lab and the assistant share. The window shows only whether a
  key is set and its last four characters; a key set in the service's
  environment wins over the file. **Clear** takes a key out. **Model ladder**
  picks which route the assistant uses (`sonnet`, `haiku`, `plan`, or any
  `ROUTE_name=` line in the key file).
- **Assistant**: whether the assistant and assistant automations may put things
  on air, or remove things, without asking. Both start off.
- **Clock and alerts**: the tray clock's format, and the CPU and disk levels
  that raise an alert.
- **Mesh**: this box's name, the bridge and hub it checks in with, and the
  shared token, written to `mesh.conf` (mode 600). Empty boxes leave the saved
  value alone. The mesh service starts again with them by itself. **Join**
  takes a join code from a box already on the mesh and fills the bridge, hub
  and token at once; **Show join code** shows this box's code for 30 seconds.
  Nearby PlayPlay boxes are listed with an **Add** button each, and each sync
  rule's last pass is shown with **Sync now** (see [the mesh](mesh.md)).
- **Remote desktop**: turn the browser remote desktop on or off, set or
  clear its password, and pick how many pictures a second it sends (see
  [remote desktop](remote-desktop.md)).
- **Linked boxes**: turn box links on, show this box's pairing code, link to
  another box with its address and code, and set how much each linked box
  may do here (see [linked boxes](links.md)).
- **API**: **New token** makes a new API token at once; the old one stops
  working, and `playplayctl` picks up the new one from the same file.
