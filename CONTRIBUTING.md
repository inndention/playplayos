# Contributing to PlayPlay OS

Thank you for helping. PlayPlay OS is GPL-3.0-or-later and has no paid or
closed edition, so there is no contributor licence agreement. Instead every
commit carries a sign-off under the Developer Certificate of Origin
(https://developercertificate.org/):

```sh
git commit -s -m "core: what this change does"
```

The sign-off says you wrote the change, or have the right to submit it, under
the project's licence.

## Before you open a pull request

- Build with `-DPLAYPLAY_WERROR=ON` and run `ctest`. The `gate` tests must pass:
  no new heap allocations and no new CPU frame copies on the air path.
- Run the benchmark and `tools/check_bench.py`. If you make the air path
  slower, say why in the pull request.
- Every new source file starts with
  `SPDX-License-Identifier: GPL-3.0-or-later`; `tools/check_spdx.py` checks.
- Run `tools/scrub_scan.py`. Never commit keys, passwords, IP addresses, host
  names or anything else from a real station.
- Never add vendor SDK headers, libraries or drivers. Hardware support goes in
  a plugin that finds the vendor's runtime on the installed system.

## Style

C++20, `clang-format` with the repository's `.clang-format`. Code on the air
path is `noexcept`, does not allocate, lock or touch the disk, and says so in
its comment.
