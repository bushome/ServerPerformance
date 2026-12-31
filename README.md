```
 _____
/  ___|
\ `--.   ___  _ __ __   __  ___  _ __
 `--. \ / _ \| '__|\ \ / / / _ \| '__|
/\__/ /|  __/| |    \ V / |  __/| |
\____/  \___||_|     \_/   \___||_|
______               __                                                          .-''''''-.
| ___ \             / _|                                                        / .  '  .  \
| |_/ /  ___  _ __ | |_   ___   _ __  _ __ ___    __ _  _ __    ___   ___      | .     /  . |
|  __/  / _ \| '__||  _| / _ \ | '__|| '_ ` _ \  / _` || '_ \  / __| / _ \     |      /     |
| |    |  __/| |   | |  | (_) || |   | | | | | || (_| || | | || (__ |  __/     |     o      |
\_|     \___||_|   |_|   \___/ |_|   |_| |_| |_| \__,_||_| |_| \___| \___|      \__________/
```

Server plugin for engine-level tuning and performance monitoring. It sets Unreal Engine console variables
from its config and confirms with the engine that each one took (the shipped config tunes ARK's own
garbage-collection schedule), can lower how often structures replicate, and reports the server's real tick
rate, UObject counts, dino and structure counts, memory and network, on demand and in a rotating stats log,
with every server stall logged by time and length. `ServerPerformance.CVar` reads or sets any console
variable live, so values can be tried on a running server before they go into the config.
On ASA, `ServerPerformance.Profile` times the game thread for a set time (actor and component ticks by
class, Blueprint events by function, replication by stage, garbage collection, other plugins' callbacks by plugin) and writes a summary, a CSV and a
trace of the slowest frames that opens in Perfetto: a stand-in for Unreal Insights on a server build
that has its tracing compiled out.

**Status: in use.** Both versions run on live clusters. The garbage-collection settings were measured on a Lost
Colony live save.

**Last maintenance release before the server API's fmt/spdlog update.** Version 1.5 works on every API version and
fork that uses the old spdlog 0.16 / fmt 4.1, and stays available under Releases. The updated API is planned to keep
loading plugins built for the old one. Once the next version of this plugin is out, 1.5 is marked as deprecated and
gets no more patches.

| Folder | Game | Server API (submodule) | Player key |
|---|---|---|---|
| [`ASA`](ASA/README.md) | ARK: Survival Ascended | [AsaApi](https://github.com/bushome/AsaApi) at `ASA/extern/AsaApi` | not used (no per-player data) |
| [`ASE`](ASE/README.md) | ARK: Survival Evolved | [AseApi, Aquatica build](https://github.com/bushome/AseApi-Aquatica) at `ASE/extern/AseApi` | not used (no per-player data) |

Each folder is a self-contained Visual Studio solution. Clone with submodules:

```
git clone --recurse-submodules https://github.com/bushome/ServerPerformance.git
```

or, in an existing clone:

```
git submodule update --init --recursive
```

The logic (`src/PerfLogic.h`), the tests and the configs are the same in both folders; only
`src/Main.cpp`, `src/EngineBridge.h` and the project files differ by API. Differences in behaviour:

- **Missing engine symbols.** On ASA every engine function and field the plugin uses is looked up while it
  loads, so after a game update that removes one, AsaApi skips loading the plugin and logs the name (the
  server keeps running). On ASE a missing symbol switches off only the feature that needs it, with an error
  in the log.
- **`gc.TimeBetweenPurgingPendingKillObjects`** is a console variable on ASA (Unreal Engine 5). ASE's engine
  keeps it as an engine setting instead; the ASE build reads and writes that setting under the same name,
  so one config works for both.
- **`Structures.MinNetUpdateFrequency`** and **`Replication.GridUpdate_Frames`** exist only on ASA; ASE ignores them.

Build and install steps are in each folder's README.

## Version 1.5

[Download](https://github.com/bushome/ServerPerformance/releases/tag/v1.5). ASA and ASE. Existing configs keep working. ASE has no
changes in this version apart from the version number.

- ASA: with `Replication.GridUpdate_Frames` above 1, a garbage collection waits one frame if the
  latest refresh was skipped, and the first refresh after it is never skipped.
- ASA: each replication grid counts its skipped refreshes separately, where all of them shared one count.
- ASA: the profiler times taking an area out of the world as its own stage of level streaming.

## Version 1.4

[Download](https://github.com/bushome/ServerPerformance/releases/tag/v1.4). ASA and ASE. Existing configs and databases keep working.

- A console variable the engine refuses is put back to its earlier value.
- Changed structure rates and exclusions apply to structures lowered earlier.
- ASA: the profiler writes its reports on a background thread, so a capture no longer ends with a hitch.

## Development

Developed with AI assistance (Claude Opus 5.5 and Codex GPT 6.2 Sol). Every change is reviewed and tested on a dedicated test server
before going live.
Work from 2026-12-21 onward uses Claude Opus 5.6 in place of Opus 5.5.

Coding conventions and the review and testing process: [bushome/standards](https://github.com/bushome/standards).
