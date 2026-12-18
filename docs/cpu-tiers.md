# CPU plan and thread tiers

On a busy box, the frame clock must never wait for a file copy, a web page
or a log write. PlayPlay OS sets whole CPU cores aside for the air path at
boot and gives every thread one of four tiers.

## The plan

`playplay-tune plan` prints it as JSON. The rule:

| Physical cores | Set aside for air |
|---|---|
| 1–2 | none |
| 3 | 1 |
| 4–7 | 2 |
| 8 and up | a quarter, at most 8 |

Air cores are whole physical cores (both hyper-threads), taken from the end,
never the first core. The first core (and the second, on 12 cores or more)
keeps the housekeeping: interrupts, timers and the system's own services.

Pick the CPUs by hand in `/etc/playplay/cpus.conf`:

```
air = 6-7
```

A list that names CPUs the box doesn't have, or all of them, is ignored and
the plan says why.

## At boot

`playplay-tune.service` runs `playplay-tune apply` early in boot:

- writes `PLAYPLAY_AIR_CPUS` to `/run/playplay/cpus.env`, which the console
  reads at start;
- keeps `system.slice`, `user.slice`, `init.scope` and `playplay-bg.slice`
  on the shared CPUs (`systemctl set-property --runtime`, so a reboot starts
  clean);
- moves interrupts and the kernel's unbound work queues to the shared CPUs,
  where the kernel lets them move.

`playplay-tune apply --dry-run` shows what it would do. On a box with too
few cores it writes the reason to `cpus.env` and changes nothing else.

## Tiers

| Tier | Where | Scheduling | Used by |
|---|---|---|---|
| air | air CPUs | `SCHED_FIFO` priority 45 | frame clock, playout, CG player, encoders, capture, outputs |
| ui | shared CPUs | normal | console screen, control pages, casting, remote desktop, agent |
| work | shared CPUs | `SCHED_BATCH`, nice 10 | renders, Star Edit, Spot Lab |
| background | shared CPUs | `SCHED_IDLE`, nice 19 | mesh, file sync, copies, beacons |

Each thread sets its own tier when it starts (`set_thread_tier` in
`core/include/playplay/core/tiers.hpp`). Air threads use
`SCHED_RESET_ON_FORK`, so a thread they start doesn't inherit real-time
priority by accident.

When real-time scheduling isn't allowed (no `LimitRTPRIO`, a container), an
air thread falls back to nice −10 and the System health window says so. With
no CPUs set aside, every tier shares all CPUs and only the scheduling
differs.

The console runs in `playplay-air.slice` (CPU and IO weight 1000) with
`LimitRTPRIO=50`; the mesh peer runs in `playplay-bg.slice` (weight 20).

## Not done yet

- `isolcpus`/`nohz_full` on the kernel command line: the plan changes per
  box, so it waits for the installer to write the command line per machine.
- Memory locking and huge pages for the air path.
