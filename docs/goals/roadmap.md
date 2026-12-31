# XY Forever goals: roadmap

Part of [XY Forever goals](../GOALS.md).

The roadmap is the repository's GitHub issues, in milestones (`gh issue list`); current safety lessons are in
[SAFETY.md](../SAFETY.md).

## Biggest unknowns

- **Bluetooth application updates** remain deferred. Recovery from an interrupted write is unproven.
  The keyboard/backplane stays read-only.
- **Self-update** is safe against power loss, but it can't fall back from a new version that is valid but broken:
  slot 1 always wins.
- **A one-time storage scan:** the first mount after some changes can take a
  few seconds (4.6 s on a full scan). This needs a look for boot time.
