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
class, Blueprint events by function, replication, garbage collection) and writes a summary, a CSV and a
trace of the slowest frames that opens in Perfetto: a stand-in for Unreal Insights on a server build
that has its tracing compiled out.

**Status: in testing.** The ASA version runs on the test server (garbage-collection settings measured on a
Lost Colony live save); the ASE version has not run on a server yet.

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
- **`Structures.MinNetUpdateFrequency`** exists only on ASA; ASE ignores it.

Build and install steps are in each folder's README.

## ASA 1.3 release

[Download ASA v1.3](https://github.com/bushome/ServerPerformance/releases/tag/v1.3) — rebuilt against [AsaApi 3.0](https://github.com/bushome/AsaApi/releases/tag/v3.0). The published ASA ZIP matches the local package by SHA-256; its DLL reports file version `1.3.0.0`, product version `1.3`, and the bundled `PluginInfo.json` reports `1.3`.

- Coordinated ASA build/version update; no new plugin gameplay features are introduced by the version bump. Existing configs and databases should be retained.
- AsaApi's fork release is 3.0, but the plugin-facing API compatibility value remains 2.11. The plugin's existing minimum API requirement has not been raised by this version bump.
- The ASE version and its release cycle are separate from this ASA rebuild.
- Package integrity/version validation is not a substitute for individual live-server regression testing of the rebuilt plugin.

## Development

Developed with AI assistance (Claude Opus 5.5 and Codex GPT 6.2 Sol). Every change is reviewed and tested on a dedicated test server
before going live.
Work from 2026-12-21 onward uses Claude Opus 5.6 in place of Opus 5.5.

Coding conventions and the review and testing process: [bushome/standards](https://github.com/bushome/standards).
