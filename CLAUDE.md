# Claude Code instructions

> **TL;DR**
>
> |                |                                                                                                                           |
> | -------------- | ------------------------------------------------------------------------------------------------------------------------- |
> | Local tests    | `./bin/run-tests.sh` (exit 0 GREEN · 1 RED · 2 AMBER · 3 FILTERED · 4 BUSY · 5 ABORTED · 6 UNSUPPORTED); `--status` first |
> | Hardware tests | [meshtastic/meshtastic-mcp](https://github.com/meshtastic/meshtastic-mcp) (`MESHTASTIC_FIRMWARE_ROOT` → this checkout)    |
> | Format         | `trunk fmt`                                                                                                               |
> | Mirror docs    | `.github/copilot-instructions.md` (canonical) · `AGENTS.md`                                                               |
>
> **Need this? It's here.**
>
> |                                                           |                                                            |
> | --------------------------------------------------------- | ---------------------------------------------------------- |
> | General helpers (clamp, UTF-8, string fmt…)               | `src/meshUtils.h`                                          |
> | Logging macros (LOG_DEBUG / INFO / WARN…)                 | `src/DebugConfiguration.h`                                 |
> | Elapsed time / deadlines (never bare `millis()` compares) | `src/mesh/Throttle.h`                                      |
> | New module skeleton                                       | inherit `ProtobufModule<T>` in `src/mesh/ProtobufModule.h` |
> | Observer / event wiring                                   | `src/Observer.h`                                           |

**Read `.github/copilot-instructions.md` first.** That file is the canonical agent-facing document for this repo. It covers project layout, coding conventions, the build system, CI/CD, the native C++ test suite, and the MCP Server & Hardware Test Harness. Read it top-to-bottom before starting any non-trivial change.

This file (`CLAUDE.md`) is a short pointer for Claude Code sessions. Slash commands live in `.claude/commands/`.

## Authorship and attribution

Use the user's configured Git identity for commits you create on their behalf. Never name Claude, Codex, Copilot, or any other AI agent as an author or co-author. Factual disclosure of AI assistance is fine. Omit agent bylines and promotional credits, including branded footers and badges, from commit messages, pull requests, and other content you write on the user's behalf. Omit all Git commit trailers, including `Co-authored-by` and `Signed-off-by`, even if a tool adds them by default.

## House rule: documentation does not live in this repo


## House rule: a person's comment gets a person's reply

Before replying to a comment on an issue or PR, judge whether a person wrote it. Reply to bots and to comments that read as generated. For a comment a person wrote, don't post a reply: give your user what the answer needs and suggest they write it by hand. If they ask you to post it anyway, do. Details: [**Replying on GitHub** in `.github/copilot-instructions.md`](.github/copilot-instructions.md#replying-on-github).
