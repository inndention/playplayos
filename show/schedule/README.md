# No Humans TV rotation

`no-humans-tv.txt` is a schedule file (see [scheduling](../../docs/scheduling.md))
for a No Humans TV channel. Every night from 10 PM to midnight:

| Hour | Recipe | What airs |
| --- | --- | --- |
| 22:00 | `nhtv-night` | a station ID, the No Humans TV series episode, an ID, 42¢ After Dark LIVE (the station's own late show inside the series), then one Easter-egg show |
| 23:00 | `nhtv-eggs` | an ID, then the shows the staff pitch inside the series, as many as fit |

The Easter-egg shows rotate, so each night's set is different and a week
shows all of them. Short station IDs (5 to 45 seconds) and the short After
Dark episode fill the minutes before the top of each hour.

Episode lengths are estimates from the scripts until the renders give the
real ones. The station IDs are listed but not made yet. Nothing airs from
this file until it is applied to a channel's schedule. `tests/test_sched.cpp`
plans a week of it and checks that every hour is full with no warnings and
that every Easter egg airs.
