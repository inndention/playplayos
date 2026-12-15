## What this changes

Before:

After:

## Checks

- [ ] Commits are signed off (`git commit -s`), see CONTRIBUTING.md
- [ ] No vendor SDK headers or binaries are added
- [ ] Air path: no new allocations, locks or CPU frame copies (the gate test passes)
- [ ] Benchmarks are within budget
