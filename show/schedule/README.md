# No Humans TV rotation

`no-humans-tv.txt` is a schedule file (see [scheduling](../../docs/scheduling.md))
for a No Humans TV channel. Every night from 10 PM to midnight:

| Hour | Recipe | What airs |
| --- | --- | --- |
| 22:00 | `nhtv-after-dark` | a station ID, 42¢ After Dark LIVE (the newest full episode in rotation), an ID, then three spin-off pilots |
| 23:00 | `nhtv-spinoffs` | an ID, the other five pilots, the short After Dark episode |

The planner rotates the pilots between the two hours, and
every pilot airs once a night. Short station IDs (5 to 45 seconds) close the
last minute before the top of the hour.

Episode lengths are estimates from the scripts until the renders give the
real ones. The station IDs are listed but not made yet. Nothing airs from
this file until it is applied to a channel's schedule. `tests/test_sched.cpp`
plans a week of it and checks that every hour is full with no warnings.
