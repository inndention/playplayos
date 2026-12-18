# pp, the PlayPlay command line

`pp` is the station from a terminal. Its first job is the assistant: ask in
plain words and it runs the console's actions for you, showing what it did as
cards (an hour of the schedule, the week grid, what is on air, a graphic, the
transfers, render jobs). Every action the console has can also be run
directly, with no model involved.

```
pp                                  chat with the assistant
pp ai "fill Friday night with the movie recipe and show me the week"
pp switcher preview 2               any action: GROUP VERB, then its values
pp schedule hour friday 18
pp cg take_out
pp do graphics.crawl text="School closings at 6" show=true
pp actions [GROUP]                  what there is to run, with each one's risk
pp help schedule hour               what an action needs
pp state | pp log | pp sessions     what is on air, the last calls, the conversations
pp events -f                        follow what happens
```

Values after an action fill its required arguments in order, then the rest.
`name=value` sets one by name, and a single JSON object sets them all. Numbers,
yes/no and lists (`1,2,3`) are turned into what the action expects. `--json`
prints JSON instead of text.

## Talking to the assistant

`pp` with nothing after it opens a chat. Each terminal gets a conversation of
its own (`--session NAME` picks or shares one; `desk` is the Assistant window's
own), and the console keeps up to eight for half an hour after they go quiet.

| In the chat | Does |
| --- | --- |
| any words | a job for the assistant |
| `/allow`, `/deny` | answer a step that is waiting |
| `/stop` | stop the job |
| `/clear` | forget this conversation |
| `/quit` (or Ctrl-D) | leave; the conversation stays for a while |

The assistant has the same limits here as in the Assistant window. Steps that
put something on air or move things to the trash wait for a yes unless the
Settings window allows them: `pp` asks `[y/N]` in the terminal. `pp ai` in a
script, with no terminal, refuses such a step and exits with status 3, so a
cron job can never put something on air by accident.

Ctrl-C during a job stops the job.

## Cards

When the assistant shows something (the `ui.show` action) or does something
that has a picture (a schedule hour, the week, a take, a new graphic, a send or
a sync), the conversation gets a card. In the Assistant window a card is drawn
with what it is about and buttons:

| Card | Shows | Buttons |
| --- | --- | --- |
| Schedule | one hour: each item's start, length and title, gaps and warnings | Open hour log |
| Week | the 24 hours of each day, coloured by recipe | Open week grid |
| Preview / Program | the picture, live, and what else is up | Cut to air, Dissolve / Open multiviewer |
| Graphic | the graphic, drawn and animated, and whether it is on air | Edit, Take in, Take out |
| Transfers | the last copies and sends with progress bars | Open Files |
| Render | render jobs with progress (see [rendering](render.md)) | Open Star Edit, Stop render |

Cards are live: progress bars move and the on-air line changes while you
watch. The buttons are made by the console, never by the model, and pressing
one is the operator's own action. In `pp` the same cards print as text.

## Who can drive a conversation

The conversation controls (`agent.ask`, `agent.poll`, `agent.allow`,
`agent.deny`, `agent.stop`, `agent.clear`, `agent.sessions`) are only for the
operator and the command line on this box (`api` callers with the token). They
are left out of the action list the assistant and MCP see, and the assistant,
automations, MCP and control-surface bindings can't call them, so a model can't
say yes to its own steps.

## Shell completion

```
pp completion bash | sudo tee /etc/bash_completion.d/pp
```
