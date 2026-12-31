# ServerPerformance (ASA)

An [AsaApi](https://github.com/bushome/AsaApi) plugin for ARK: Survival Ascended servers. It sets engine
**console variables** from its config and confirms with the engine that each one took, requests **garbage
collections** on a schedule, can lower how often **structures replicate**, and reports the server's real
**tick rate**, UObject counts, dino and structure counts and memory, on demand and in a rotating stats log.

## How it works

Nearly everything runs from AsaApi's one-second timer and the commands, on the game thread. There are two
exceptions that hook engine functions: `Replication.GridUpdate_Frames`, only while it is above 1 (see
[Replication](#replication)), and the profiler, only while a capture runs (see [Profiler](#profiler)).

- **Console variables.** Once the server has a world loaded, each entry under `ConsoleVariables` is set
  through the engine's own console-command handling. The plugin then reads the variable back and logs one
  of: `name = value (was old)`, `name = value (already set)`, or `name = value not applied: ...` with the
  reason (the name doesn't exist in this game build, or the engine refused or kept another value). Every
  `ConsoleVariables_Reapply_Seconds` the plugin reads them again and sets back any that something else has
  changed. The value each variable had before the plugin first changed it is remembered: removing it from
  the config and reloading, or unloading the plugin, puts that value back.
- **Memory reports.** Every requested collection is followed by a before/after memory report, and
  `ServerPerformance.TrimMemory` tests the allocator trim. Optional collections after boot or over a
  memory limit are off by default (see [Memory after a boot](#memory-after-a-boot)).
- **Garbage collection.** The shipped config tunes the engine's own collection schedule through
  `ConsoleVariables` (see [Garbage collection on ARK](#garbage-collection-on-ark)). The plugin can also
  request collections itself every `AutoGC_Interval_Minutes` (`UEngine::ForceGarbageCollection`; off by default),
  which the engine runs at its next safe point in the frame. Nothing is collected from inside the
  plugin's timer.
- **Hitch log.** Every second in which the server runs fewer than `HitchThreshold_TicksPerSecond` frames
  is written to the stats log the moment it ends, e.g. `Hitch: 16 frames in 7.3 s (2.2 per second)`. A
  freeze shows as one line with its length, so it can be matched against the server log.
- **Structures** (off by default). Every `CheckInterval_Seconds`, structures whose replication frequency
  is above `NetUpdateFrequency` are lowered to it (and `MinNetUpdateFrequency` likewise). Frequencies are
  never raised, and classes matching `ExcludeClassesContaining` are left alone. Turning it off and
  reloading, or unloading the plugin, sets every structure back to its class default. Each pass logs how
  many it checked and lowered and how long it took.
- **Stats.** The server's tick rate is measured once a second from the engine's frame counter, so it is
  what the server really ran at, not a configured limit. `ServerPerformance.Stats` and the stats log also
  show live UObjects against the UObject array's size, dinos, structures, the process's working set and
  private memory, and the machine's free memory.
- **Network stats.** Every player connection is sampled once a second: total upload and download
  (average and peak), ping (average and worst), packet loss each way, and the share of time connections
  were bandwidth-limited (they had more to send than their rate allowed). That share is what tells you
  whether a struggling server is short of CPU or of per-client bandwidth. If it's high, the per-client
  limits (`MaxClientRate` / `MaxInternetClientRate` in `Engine.ini`) are the knob, not the engine
  variables.

Routine messages (each collection request, structure passes, stats lines) go to
`ServerPerformance_stats.log` in the plugin folder, which rotates by size. Console-variable results,
config problems and errors go to the API log.

**Why only console variables, not any console command:** the plugin sends text to the engine's command
processor, so names and values are restricted to what a console variable looks like (letters, digits,
`.` and `_` in names, with at least one `.`; single-word values). Neither config.json nor
`ServerPerformance.CVar` can be used to run other commands.

## Build

**Shared API checkout (optional):** the project builds against `extern\AsaApi` by default. To build several plugins against one shared AsaApi checkout instead, set the MSBuild property `AsaApiDir` to that folder, for example in a `Directory.Build.props` placed above the repo; the submodule then doesn't need to be checked out.

Requirements: Visual Studio 2026 with the "Desktop development with C++" workload (v145 toolset), and Git.

AsaApi is a git submodule at `extern\AsaApi`. After cloning the repository:

```
git submodule update --init --recursive
```

1. Build `extern\AsaApi\AsaApi.sln` (**Release / x64**) so `AsaApi.lib` lands in `extern\AsaApi\out_lib\`,
   or copy `AsaApi.lib` there from the [AsaApi release](https://github.com/bushome/AsaApi/releases).
2. Open `ServerPerformance.sln`, select **Release / x64**, build.

`fmt` comes from vcpkg through the manifest in `vcpkg.json` (Visual Studio's bundled vcpkg; triplet
`x64-windows-static-md`). AsaApi's `UnrealString.h` includes `fmt/format.h`, so it has to be on the include
path. No other libraries are linked; process memory is read with `K32GetProcessMemoryInfo` from kernel32.

The result is `out\ServerPerformance\`, containing `ServerPerformance.dll`, its `.pdb`, `PluginInfo.json`,
`config.json`, `config.commented.json` and `THIRD-PARTY-NOTICES.md`. Keep the notices file with the DLL
when redistributing the plugin.

Build against the AsaApi version your servers run. To move to a different AsaApi release, check out that
tag in the submodule and commit the new submodule pointer:

```
cd extern\AsaApi
git fetch --tags
git checkout <tag>
cd ..\..
git add extern\AsaApi
```

## Install

**VC++ runtime:** built with the v145 toolset (Visual Studio 2026) and `_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR`, the same as AsaApi, so it also runs on servers with an older Visual C++ runtime. If the server crashes inside `std::mutex` or reports a missing `msvcp140.dll` entry point after installing, update the VC++ runtime DLLs in `ShooterGame\Binaries\Win64` (the latest files are in [ASABinaries](https://github.com/bushome/ASABinaries)) or install the current Visual C++ Redistributable (x64).

1. Remove any other plugin that sets the same engine variables, forces garbage collection or changes
   structure replication. Two plugins setting the same variable would keep setting it back and forth (this
   plugin logs each time it has to put one back).
2. Copy the `out\ServerPerformance` folder to `ShooterGame\Binaries\Win64\ArkApi\Plugins\` on each
   server. The folder and the DLL must keep the same name.
3. Start the server. The API log shows `Config loaded: ...` when the plugin loads, then one line per
   console variable once the world is up. Check those lines: a variable that is `not applied` is doing
   nothing.

To update a running server, drop the new build in as `ServerPerformance.dll.arkapi` (the build produces
that copy too). If automatic plugin reloading is enabled in AsaApi's own `config.json`, AsaApi swaps it
in: the old version puts the original values back as it unloads and the new one applies the config again.

## config.json

Comments (`//` and `/* */`) are allowed in this file.

`configs\config.commented.json` holds the same settings and values as `config.json`, with an explanation
on every setting. It is a reference copy: the plugin only reads `config.json`.

### GarbageCollection

| Setting | Default | Meaning |
|---|---|---|
| `AutoGC_Enabled` | `false` | Request a collection every `AutoGC_Interval_Minutes`. Off because tuning the engine's own schedule works better (see below). `ServerPerformance.ForceGC` works either way. |
| `AutoGC_Interval_Minutes` | `15` | 1 to 1440, counted from when the world loaded (and from each reload). |
| `FullPurge` | `false` | `true`: ask for everything unreachable to be destroyed in one frame. `false`: ask for it to be spread over the next frames. On ASA ARK's server does a full purge on every collection anyway, so this only matters with `SpreadDestroy_Ms` on. |
| `SpreadDestroy_Ms` | `0` | Above 0: after a collection has found the unused objects, destroy them over the following frames, up to this many milliseconds in each, instead of all at once. `5` is a good start. `0` = off, 0 to 50. See [Spreading a collection](#spreading-a-collection). |
| `PostBootRelease_Minutes` | `0` | One requested collection this many minutes after the map loads. `0` = off. See [Memory after a boot](#memory-after-a-boot). |
| `ReleaseAbovePrivate_MB` | `0` | Also release whenever the server's private memory is over this many MB (checked every 10 s). `0` = off. |
| `ReleaseCooldown_Minutes` | `60` | At least this long between memory-limit releases. 1 to 1440. |
| `ReleaseTrimMemory` | `false` | 10 s after each release, also have the memory allocator hand its free memory back to Windows. Measured to free almost nothing on ASA. |

### ConsoleVariables

| Setting | Default | Meaning |
|---|---|---|
| `ConsoleVariables` | see below | `"name": value` pairs, applied in name order. Values: numbers, `true`/`false` (sent as `1`/`0`) or one word. |
| `ConsoleVariables_Reapply_Seconds` | `300` | How often the variables are read back and anything changed by something else is set again. `0` = only on load and reload. |

Shipped values:

| Variable | Value | Engine default | Effect |
|---|---|---|---|
| `gc.PrimalDedicatedServerOnlyTimeBetweenPurgingPendingKillObjects` | `300` | `720` (ARK) | Seconds between collections on ARK's dedicated server. ASA only. |
| `gc.TimeBetweenPurgingPendingKillObjectsOnIdleServerMultiplier` | `1` | `10` | Multiplier on that interval while no players are on. At 10 an empty map collects every 2 hours. |
| `gc.NumRetriesBeforeForcingGC` | `5` | `10` | Collections the engine may skip (object tables locked) before it forces one. |
| `gc.ActorClusteringEnabled` | `1` | `1` | GC clusters per actor. Only affects objects created after it is set. |
| `t.MaxFPS` | `30` | none | Server frame-rate cap. `0` = no cap. |

**Optional variables, shipped switched off.** `config.commented.json` has these as commented-out lines
ready to try (remove the `//`, copy into `config.json`, reload):

| Variable | Suggested | What it does |
|---|---|---|
| `net.UseAdaptiveNetUpdateFrequency` | leave alone | Does nothing on ARK: the server replicates through a replication graph, which doesn't read it. |
| `gc.LowMemory.MemoryThresholdMB` | `16384` | Below this much free memory, the engine collects at the low-memory interval instead. As far as can be told from engine source this is the machine's free memory (shared by all servers on the box), the "machine ... free" figure in Stats. |
| `gc.LowMemory.TimeBetweenPurgingPendingKillObjects` | `10` | Seconds between collections while in low-memory mode (engine default 30). |
| `gc.AllowIncrementalReachability`, `gc.AllowIncrementalGather`, `gc.IncrementalReachabilityTimeLimit` | `1`, `1`, `0.002` | **Experimental in the engine.** Spreads each collection's marking over several frames to remove GC stutter. Epic warns that game code holding object references the old way can have objects collected while still in use; ARK and every mod would have to comply. Test server only, with the full mod list, watching for crashes, vanishing items or dinos, or tames turning wild. |

Physics substepping is not on this list: in ASA it is a project setting compiled into the game, not a
console variable (`p.Chaos.MaxSubSteps` does not exist), so a server can't change it.

Any other console variable can be added. Some can only be set from an ini before the engine starts (the
engine reports them as read-only, and the plugin logs `not applied`); those belong in `Engine.ini`
instead. The plugin's log line tells you which case you're in, so it is safe to try.

### Garbage collection on ARK

Measured on a Lost Colony live save on the test server (about 1.9 million objects, 17,000 structures):

- **ARK's dedicated server uses its own interval,** `gc.PrimalDedicatedServerOnlyTimeBetweenPurgingPendingKillObjects`
  (default 720 s). Unreal's `gc.TimeBetweenPurgingPendingKillObjects` is accepted but ignored there.
- **While nobody is on, that interval is multiplied by 10,** so an empty map collects only every 2 hours
  and its memory climbs. The shipped multiplier of 1 keeps empty maps collecting; a hitch on an empty
  server bothers nobody.
- **Every collection is a full purge in one frame,** even when the engine is asked for an incremental one,
  and also whenever more than `gc.UnreachableObjectsFullPurgeThreshold` (25,000) objects are waiting.
- **Each collection costs about 0.2 s however little garbage there is** (the engine scans every live
  object), plus a little per object destroyed: about 0.25 s at 10,000 objects, 0.6 s at 160,000. So
  fewer collections beat smaller ones: at 120 s players get a 0.2 s hitch every 2 minutes. 300 s keeps
  memory flat with one small hitch every 5 minutes.
- `gc.AllowParallelGC`, `gc.CreateGCClusters` and `gc.UseDisregardForGCOnDedicatedServers` are all on
  already. The only engine option that shortens the per-collection cost itself is the experimental
  incremental reachability mode in `config.commented.json`, with the risks described there.

These settings exist only on ASA; on ASE the log shows them as `not found`.

#### Spreading a collection

A collection first finds the unused objects, which needs the game to stand still, and then destroys them.
Unreal can spread the second part over later frames, but ARK's server always asks for all of it at once.
`GarbageCollection.SpreadDestroy_Ms` changes that request, and sets `gc.IncrementalGCTimePerFrame` (ARK's
own value is 0.05, 50 ms a frame) unless `ConsoleVariables` already has it.

- Only the destroying part gets shorter. How much that is depends on how much there is to destroy.
- Finding the unused objects still freezes the server once per collection.
- `ServerPerformance.ForceGC full` and the memory releases still do everything at once.
- The engine shrinks its object lookup tables only after a full purge, so with this on they keep their
  largest size. The space is reused.
- Leave `gc.AllowIncrementalReachability` at 0. ARK's full purges keep that experimental mode from doing
  anything; with this setting on, turning it on would really spread the finding part, with the risks
  described above.
- ARK never runs this way itself, so test it with your full mod list before using it on a live server.

`ServerPerformance.Stats` shows how many collections there were and how long the last and longest froze
the server.

#### Memory after a boot

ARK servers load most of what they need at startup and keep it resident; the engine's routine
collections destroy objects but don't make the process smaller. Measured on the live ASA cluster:

- A requested collection (`ServerPerformance.ForceGC`) did not lower private memory (17.8 GB before
  and after).
- `ServerPerformance.TrimMemory` (the engine allocator handing back its free memory) freed 18 MB.
- An earlier drop on every server at once (Astraeos 22 to 10 GB, Center 13.9 to 5.3 GB and so on,
  except the one server that hadn't restarted) was most likely Windows trimming the processes'
  working sets, not anything inside the servers.

So `PostBootRelease_Minutes`, `ReleaseAbovePrivate_MB` and `ReleaseTrimMemory` are off by default.
To keep resident memory down on a full box, trim working sets from outside the server (for example a
Process Lasso watchdog rule on a memory threshold). Trimmed pages that the server touches again are
read back in, so watch the hitch log after turning that on; garbage collection visits every live
object each time it runs. The stats log records private memory and working set side by side, which
tells the two kinds of drop apart.

### Engine variables reference

Every engine variable this project has looked at. **ARK value** is what the ASA 97.18 dedicated server
reported before this plugin changed anything (read with `ServerPerformance.CVar <name>` on the test
server); "not read" means nobody has checked it yet, so run that command to see it. **Shipped** is what
`config.json` sets; anything else is left at ARK's value. All of these can be tried live with
`ServerPerformance.CVar <name> <value>` unless marked as startup-only.

**Garbage collection: the interval**

| Variable | ARK value | Shipped | What it does | Finding |
|---|---|---|---|---|
| `gc.PrimalDedicatedServerOnlyTimeBetweenPurgingPendingKillObjects` | 720 | **300** | Seconds between collections on ARK's dedicated server. | Tuned. The one interval ARK's server actually uses. |
| `gc.TimeBetweenPurgingPendingKillObjectsOnIdleServerMultiplier` | 10 | **1** | Multiplier on the interval while no players are on. | Tuned. At 10 an empty map collects every 2 hours. |
| `gc.PrimalDedicatedServerOnlyMemoryPressureTimeBetweenPurgingPendingKillObjects` | 180 | - | Interval ARK uses when the server is under memory pressure. | Untested. |
| `gc.TimeBetweenPurgingPendingKillObjects` | 61.1 | - | Unreal's own interval. | No effect: accepted but ignored by ARK's dedicated server. |
| `gc.LowMemory.MemoryThresholdMB` | 0 (off) | - | Below this much free memory, Unreal's low-memory interval applies. | Untested. Commented example in `config.commented.json`. |
| `gc.LowMemory.TimeBetweenPurgingPendingKillObjects` | not read | - | Interval while in low-memory mode. | Untested. |
| `gc.NumRetriesBeforeForcingGC` | 10 | **5** | Collections skipped (object tables locked) before one is forced. | Kept from the old setup; effect not measured. |

**Garbage collection: how each collection runs**

| Variable | ARK value | Shipped | What it does | Finding |
|---|---|---|---|---|
| `gc.UnreachableObjectsFullPurgeThreshold` | 25000 | - | Waiting objects that force a full purge. | No practical effect: ARK does a full purge on every collection anyway. |
| `gc.IncrementalGCTimePerFrame` | 0.05 | - | Seconds per frame for an incremental purge. | Used only with `SpreadDestroy_Ms`, which sets it. |
| `gc.LowMemory.IncrementalGCTimePerFrame` | not read | - | The same, in low-memory mode. | No practical effect expected. |
| `gc.IncrementalBeginDestroyEnabled` | 1 | - | Destroy objects incrementally with a per-frame time limit. | Already on. |
| `gc.AllowParallelGC` | 1 | - | Scan objects on several threads. | Already on. Collection time also depends on the cores Process Lasso gives the server. |
| `gc.CreateGCClusters` | 1 | - | Group objects into clusters for faster scanning. | Already on. |
| `gc.ActorClusteringEnabled` | 1 | 1 | Cluster an actor's objects together. | Already on; the shipped entry changes nothing. |
| `gc.UseDisregardForGCOnDedicatedServers` | 1 | - | Keep startup objects out of every scan. | Already on (Stats shows them as "outside GC"). |
| `gc.MaxObjectsNotConsideredByGC` | startup only | - | Size of that startup pool. | Can only be set in `Engine.ini` before start. |
| `gc.MaxObjectsInGame` | startup only | - | Size of the object table (Stats shows it as the UObject capacity, 25,231,360). | Can only be set in `Engine.ini`. Plenty of headroom (about 8% used on Lost Colony). |
| `gc.AllowIncrementalReachability` | 0 | - | **Experimental.** Spread the scan over several frames. | Untested. The only option that shortens the ~0.2 s fixed cost; risky with mods. |
| `gc.AllowIncrementalGather` | not read | - | **Experimental.** Part of the same mode. | Untested. |
| `gc.IncrementalReachabilityTimeLimit` | not read | - | **Experimental.** Per-frame budget for that mode. | Untested. |

**Garbage collection: ARK's pause system**

| Variable | ARK value | Shipped | What it does | Finding |
|---|---|---|---|---|
| `gc.PauseGCTimeLimitSeconds` | 30 | - | A paused GC resumes after this many seconds. | Not tuned. Nothing found that pauses GC. |
| `gc.PauseGCFreeMemThresholdMB` | 300 | - | A paused GC resumes when free memory drops below this. | Not tuned. |
| `gc.PauseGCForceNoFullPurgeOnResume` | not read | - | Drop full-purge requests made while paused. | Untested. |
| `gc.PauseGCDeferredMapLoadTrim` | not read | - | Map-load memory trim after GC resumes. | Untested. |

**Debug only: never set these on a live server**

| Variable | What it does |
|---|---|
| `gc.CollectGarbageEveryFrame` | Collects every N frames. |
| `gc.ContinuousIncrementalGC` | Starts a new incremental collection as soon as the last one ends. |

**Server tick and replication**

| Variable | ARK value | Shipped | What it does | Finding |
|---|---|---|---|---|
| `t.MaxFPS` | 0 (no cap) | **30** | Server frame-rate cap. | Holds a steady 29.9 on Lost Colony. |
| `net.UseAdaptiveNetUpdateFrequency` | not read | - | Replicate idle actors less often. | No effect: ARK's replication graph doesn't read it. |
| `p.Chaos.MaxSubSteps` | does not exist | - | (Physics substeps in other games.) | Not a console variable in ASA. |

**Network limits (Engine.ini settings, not console variables)**

| Setting | Section | What it does |
|---|---|---|
| `MaxClientRate`, `MaxInternetClientRate` | `[/Script/OnlineSubsystemUtils.IpNetDriver]` and `[/script/socketsubsystemepic.epicnetdriver]` | Bytes per second for one player. |
| `TotalNetBandwidth` | `[/script/engine.gamenetworkmanager]` | Bytes per second for the whole server, shared between its players. |
| `MaxDynamicBandwidth`, `MinDynamicBandwidth` | `[/script/engine.gamenetworkmanager]` | Range each player's share is kept in. |

Each player gets `TotalNetBandwidth` divided by the number of players, kept between the dynamic minimum
and maximum. Up to 4 players on a map each get the full 5 MB/s per player at 20 MB/s total. The Network
line in `ServerPerformance.Stats` shows whether players are hitting their limit ("bandwidth-limited").

### Structures

| Setting | Default | Meaning |
|---|---|---|
| `Enabled` | `false` | Turn the structure pass on. Test on a test server first: a lowered structure's changes reach players later. |
| `NetUpdateFrequency` | `0.2` | Updates per second for structures above this (0.2 = every 5 s). 0.01 to 100. |
| `MinNetUpdateFrequency` | `0.1` | Lowest rate the engine's adaptive replication may use. ARK's replication graph doesn't read it, so it has no effect. Kept at or below `NetUpdateFrequency`. |
| `CheckInterval_Seconds` | `300` | Seconds between passes (picks up newly placed structures). 10 to 86400. |
| `ExcludeClassesContaining` | turrets, doors, gates, elevators, lifts, teleporters, transmitters | Structures whose class path contains any of these (not case-sensitive) are left alone. |

### Replication

| Setting | Default | Meaning |
|---|---|---|
| `GridUpdate_Frames` | `1` | Refresh the replication graph's grid of moving actors every this many frames. `1` = every frame, the engine's own behaviour, with no hook. 1 to 10. |
| `GridUpdate_MaxPostpone_Frames` | `2` | When a refresh is due in a frame that is already running long, wait for a shorter one, at most this many frames. `0` = never wait. 0 to 10. Only used while `GridUpdate_Frames` is above 1. |

The server keeps a grid of its creatures to work out which ones are near which player. The engine goes
through every creature in it every frame to refresh it, wherever the players are, so on a map with
tens of thousands of creatures it can be most of the cost of replication. A
[profiler](#profiler) capture shows it as `grid` under "Replication by stage".

With `3`, two refreshes out of three are skipped. A creature that spawns or comes into a player's range can
show up two frames later. Creatures already in view are still sent as before. The frame that does the
refresh costs the same as without the setting. The first refresh after a garbage collection is never
skipped, nor is any while the engine is still destroying objects or the first one after that. If the latest
refresh was skipped when a collection is due, the collection waits one frame so that a refresh can run first.

A refresh that falls in a frame something else has already made long would make that hitch worse, so it
waits for a shorter frame, up to `GridUpdate_MaxPostpone_Frames`. "Long" means at least 5 ms and 35% more work
than the recent average before the refresh is reached, so it adapts to how busy the server is. With `3` and
`2`, a creature can show up four frames later at worst.

Both can be changed or turned off with `ServerPerformance.Reload`. `ServerPerformance.Stats` shows how many
refreshes were held back, how many of those because the frame was running long, and how many ran because of a
garbage collection.

### Stats

| Setting | Default | Meaning |
|---|---|---|
| `LogInterval_Seconds` | `300` | Seconds between stats lines in the stats log. Each line's tick figures cover the time since the previous one. `0` = no lines (the command still works). |
| `AlsoWriteToApiLog` | `false` | Also write routine messages (stats lines, collections, structure passes) to the API log. |
| `CountDinosAndStructures` | `true` | Include dino and structure counts (one object lookup of each, only when stats are taken). |
| `IncludeNetwork` | `true` | Sample every player connection once a second for the network figures (a few field reads per player). |
| `HitchThreshold_TicksPerSecond` | `25` | Log every second with fewer server frames than this to the stats log, with its length. With `t.MaxFPS 30`, 25 catches garbage collections (~0.25 s) and anything longer. `0` = off. |
| `LogFileMaxSize_MB` | `5` | Size at which the stats log starts a new file. |
| `LogFilesKept` | `3` | Old stats log files kept. |

### Profiler

| Setting | Default | Meaning |
|---|---|---|
| `Enabled` | `true` | `false`: `ServerPerformance.Profile` refuses to start, and the profiler's engine functions aren't looked up when the plugin loads, so a game update that moves one can't stop the plugin loading. Turning it back on needs the plugin reloaded, not only its config. |
| `DefaultCapture_Seconds` | `60` | Capture length when the command gives none. 5 to 3600. |
| `MaxCapture_Seconds` | `600` | Longest capture the command accepts. 5 to 3600. |
| `TimeBlueprintEvents` | `true` | Also time `UObject::ProcessEvent`, where Blueprint events (ReceiveTick, timers, custom events) and RPCs run. This is what names mod Blueprints. It is the busiest hook, so `false` lowers the overhead. |
| `TimePluginCallbacks` | `true` | Also time the every-frame and one-second callbacks of the other plugins, so the summary shows what each plugin costs by name. |
| `TimeReplicationStages` | `true` | Also time each stage of replication, count the actors it handles and name the classes behind them. It times every actor sent, so `false` lowers the overhead with many players on. Turning it on needs the plugin reloaded, not only its config. |
| `TimeEngineStages` | `true` | Also time the stages of the engine's own frame, the creature AI the world settings actor ticks, and the time left between the stages. Turning it on needs the plugin reloaded, not only its config. |
| `TraceSlowestFrames` | `10` | Slowest frames written to the trace file with every timed call in them. `0` = no trace file. |
| `TraceMinCall_Microseconds` | `50` | Shortest call written to the trace. Shorter calls still count in the summary and the CSV. |
| `SummaryRows` | `15` | Rows in the summary's top list. The CSV always has every row. |

## Profiler

`ServerPerformance.Profile [seconds]` times the game thread for that long (default
`DefaultCapture_Seconds`). It is meant for questions Unreal Insights would answer, on a server build
that has Insights' tracing compiled out: what is the game thread spending its frames on?

**What is timed.** Only calls on the game thread, each with its inclusive time (the call and
everything inside it) and exclusive time (minus the timed calls inside it):

| Kind | Hooked function | Grouped by |
|---|---|---|
| `ActorTick` | `FActorTickFunction::ExecuteTick` | the actor's class (`/Game/Mods/.../BP_Thing.BP_Thing_C`) |
| `ComponentTick` | `FActorComponentTickFunction::ExecuteTick` | the component's class |
| `Event` | `UObject::ProcessEvent` (if `TimeBlueprintEvents`) | the function (`.../BP_Thing_C:ReceiveTick`) |
| `Replication` | `UNetDriver::ServerReplicateActors` | - |
| `GarbageCollect` | `CollectGarbage`, `TryCollectGarbage` | - |
| `GarbagePurge` | `IncrementalPurgeGarbage` | - |
| `Navigation` | `UNavigationSystemV1::Tick` | - |
| `Tickables` | `FTickableGameObject::TickObjects` | - |
| `PluginTick` | none: AsaApi's every-frame callbacks (if `TimePluginCallbacks`) | the callback (`Plugin: callback ID`) |
| `PluginTimer` | none: AsaApi's one-second callbacks (if `TimePluginCallbacks`) | the callback (`Plugin: callback ID`) |
| `RepConnection`, `RepSort`, `RepSend` | stages of `UReplicationGraph::ServerReplicateActors` (if `TimeReplicationStages`) | - |
| `RepGrid`, `RepGather` | the graph's grids and gathering nodes (if `TimeReplicationStages`) | the node's class |
| `RepPreUpdate` | `AActor::CallPreReplication` (if `TimeReplicationStages`) | the actor's class |
| `RepActor` | `UActorChannel::ReplicateActor` (if `TimeReplicationStages`) | the actor's class |
| `TickGroup` | `FTickTaskManager::RunTickGroup` (if `TimeEngineStages`) | the tick group |
| `EngineStage` | 18 other parts of the engine's frame (if `TimeEngineStages`) | the stage |
| `DeferredTick` | `APrimalDinoAIController::Tick`, when the world settings actor calls it (if `TimeEngineStages`) | the creature's class |
| `FrameWait` | `UEngine::UpdateTimeAndHandleMaxTickRate` (if `TimeEngineStages`) | - |

A Blueprint calling another Blueprint function stays inside the event that started it, so a heavy
graph shows up as its event (often `ReceiveTick` or a timer), with the class path naming the mod.

**Plugins.** The summary lists every plugin whose callbacks ran, with their time per frame (including
the engine calls they caused) and the longest single callback. What to know when reading it:

- Work a plugin does inside its own hooks isn't in its row. It shows up as time inside the engine
  function it hooks, or as engine work outside the timed calls.
- Delayed and repeating tasks made with `API::Timer` run from AsaApi's own callback, so they are listed
  under AsaApi, all plugins together. So are the replies to web requests made with `API::Requests`.
- ServerPerformance's own callback and work on a plugin's own threads aren't listed.
- A plugin loaded during a capture isn't timed until the next one.

AsaApi has no public way to list callbacks, so the profiler finds them in its memory and checks the
place with a callback of its own first. If an AsaApi update moves them, the summary says that plugin
callbacks were not timed, and everything else works as before.

**Replication.** ARK replicates through a replication graph. With players on, the summary splits it into
its stages:

- **grid**: once per frame, the graph updates the position of every actor in its grids, wherever the
  players are and however rarely the actor is sent. High means too many actors in the world.
- **gather**: for each player, it collects the actors in the grid cells around them, and those that are
  always sent.
- **sort**: for each player, it drops what is too far away or not due yet, and puts the rest in order.
- **send**: for each player, it updates the actors in that order. High means particular classes are
  expensive to send, and they are listed by name.

Below that come the classes that fill the grids and the classes that took the most time to update. The
grids' contents are counted once per capture, which takes several ms in that one frame; the CSV lists
them as `RepInGrid` rows, with the number of actors under `calls`. While the stages are timed, the
`Replication` row's exclusive time is only what is left outside them; its inclusive time is the total.

**Engine stages.** The summary lists the parts of the engine's frame with their time per frame, how much
of that is outside the timed calls inside them, and the longest single one. For a tick group, that second
figure is scheduling plus the tick functions that belong to neither an actor nor a component. Stages can be
inside one another: replication is part of `network: replicate and send`, the creature AI is part of the
world settings actor's tick, and `level streaming: take an area out of the world` is part of
`level streaming: load and unload`.

Below that comes the time between the stages that no timed call accounts for, with the stages on either side
of it and the frame its longest one was in. Timers run between the tick groups and `Tickables`. The profiler
doesn't time those as a stage; the Blueprint functions they call are listed as events, and what is left
shows up there.

Waiting for the next frame is on its own line and isn't counted as timed work. A server that can't keep up
with its frame rate limit hardly waits.

**What you get.** When the capture ends (or `ServerPerformance.Profile stop`), the summary goes to
the API log and the stats log, and three files go to `ArkApi/Plugins/ServerPerformance/Profiles`:

- `Profile_<time>_UTC.txt`: the summary. Frames and their average and longest length, the game
  thread's CPU use over the capture (100% = one core flat out), how much of each frame's CPU the timed
  calls account for, totals by kind, the top classes and functions by exclusive time, the engine's stages,
  replication by stage, and the time spent in each plugin's callbacks.
- `Profile_<time>_UTC.csv`: every class and function timed, with calls, exclusive and inclusive
  time (total and per frame) and its longest single call.
- `Profile_<time>_UTC_slowest_frames.json`: the slowest frames with every timed call in them at
  its real time, as a Chrome trace. Open it at https://ui.perfetto.dev (drag the file in) for an
  Insights-like timeline.

Reading it: if the timed calls account for most of the CPU per frame, the top of the list is the
answer. If they account for little while CPU is near 100%, the time is in engine work that isn't
hooked (or in a plugin's own hook), which narrows where to look next.

**Cost.** A capture starts within a second of the command. Nothing is hooked between captures. During one, every timed call costs a little extra
(a clock read and a table lookup), and the first call of each new class or function also looks up its
name, which is timed and reported as overhead rather than charged to the call. Expect the server to
run slightly slower while profiling. The files are written on a separate
thread, a moment after the summary appears.

**Unloading.** A running capture is dropped (hooks removed, nothing written) when the plugin is
unloaded or hot-reloaded through the API. Don't unload the plugin with a command, in-game or over RCON,
while a capture is running: the command itself runs inside one of the timed functions. The file-drop
reload is fine.

## Commands

All on RCON, or in the in-game console as an admin (`cheat ServerPerformance.Stats`).

| Command | What it does |
|---|---|
| `ServerPerformance.Stats` | Uptime, players, tick rate, hitches, UObjects, dinos, structures, memory, network and forced collections. |
| `ServerPerformance.Stats verbose` | Adds the current engine value of every configured variable. |
| `ServerPerformance.Stats json` | All stats and configured variables as one line of JSON for monitoring tools. |
| `ServerPerformance.CVar <name>` | The engine's current value of any console variable. |
| `ServerPerformance.CVar <name> <value>` | Sets it now and confirms the engine took it. Not saved: add it to `ConsoleVariables` to keep it. A variable that is also in the config goes back to the config value on the next reapply. |
| `ServerPerformance.CVars` | Each configured variable: wanted value, engine value, status (`applied`, `rejected`, `not found`), the value it had before, and the engine's reason if refused. |
| `ServerPerformance.ForceGC [full\|quick]` | Requests a collection now (default: `FullPurge` from the config). 2 minutes later a `Memory release (command)` line in the API log and stats log shows private memory before and after. |
| `ServerPerformance.TrimMemory` | Has the engine's memory allocator hand its cached free memory back to Windows straight away (no collection), and replies with private memory and working set before and after. For testing whether the trim alone frees memory. |
| `ServerPerformance.Profile [seconds]` | Starts a [profiler](#profiler) capture for that many seconds (default `DefaultCapture_Seconds`, at most `MaxCapture_Seconds`). |
| `ServerPerformance.Profile status` | Seconds elapsed and frames recorded so far. |
| `ServerPerformance.Profile stop` | Ends the capture now and writes its reports. |
| `ServerPerformance.Reload` | Re-reads `config.json`. If the file has a mistake, the old settings stay and the error is reported. Variables removed from the config go back to their earlier values. |

**Tuning a variable:** read it with `ServerPerformance.CVar <name>`, set a trial value with
`ServerPerformance.CVar <name> <value>`, watch `ServerPerformance.Stats` (tick rate, UObjects, memory) for
a while under normal load, and put the value you settle on in `config.json`.

## Troubleshooting

- **The plugin doesn't load, and the API log names a missing offset.** A game or AsaApi update removed a
  function or field the plugin uses. It is checked while loading on purpose, so the server keeps running
  without the plugin instead of stopping later. Rebuild against the current AsaApi, or update the name in
  `src\EngineBridge.h`.
- **`Config not loaded: ...` at startup.** The message says what is wrong. Fix the file and run
  `ServerPerformance.Reload`. Until then nothing is changed.
- **`<name> = <value> not applied: not a console variable in this game build`.** The name is misspelled
  or this engine build doesn't have it. `ServerPerformance.CVar <name>` gives the same answer on demand.
- **`... not applied: the engine made it ..., so ... was put back`.** The engine can't use the value as
  written, for example text for a variable that takes a number, or a number outside its range.
- **`... not applied: the engine kept ...`.** The engine refused the value, usually because the variable
  is read-only at runtime or was set by a higher-priority source (command line, device profile). Set it in
  `Engine.ini` instead, or remove it from the config.
- **`<name> was changed to ... outside this plugin; setting it back`.** Something else sets the same
  variable: another plugin, a mod, or the game itself. Find it and keep only one, otherwise they keep
  overriding each other.
- **`The UObject array does not look like the server API headers this plugin was built with`.** The
  plugin was built against a different AsaApi version than the server runs (the array's layout changes
  between game versions). Before counting, it checks that sampled objects carry their own slot number and
  stops if they don't, so the UObject figures show `?` instead of wrong numbers. Everything else keeps
  working. Rebuild against the AsaApi version on the servers.
- **Network shows a high bandwidth-limited share.** Players' connections are hitting their per-client rate
  limit, so updates queue up and players see rubber-banding or late updates. Raising `MaxClientRate` /
  `MaxInternetClientRate` in `Engine.ini` helps if the server's upload has room (compare the upload average
  and peak with your line). Lowering what is sent (the structure pass, adaptive replication) helps either way.
- **`Hitch:` lines in the stats log.** Each is a stall that ended at that time; subtract its length to see
  when it started, then look at the server log just before. A line every collection interval is garbage
  collection (about 0.25 s on a big map); one about every 15 minutes is the world save (about 1 s). Several
  seconds with nothing in the log is often a console window: selecting text in a Windows console window
  (QuickEdit mode) pauses the whole server until the selection is cleared. Turn QuickEdit off in the
  console window's Properties, and copy lines from the log files instead.
- **Tick rate lower than `t.MaxFPS`.** The server can't keep up at that rate under the current load; the
  cap is a ceiling, not a target.

## Tests

`tests\logic_tests.cpp` covers config parsing and warnings, console-variable name and value checks, reading
the engine's replies, value comparison, tick-rate, hitch and network sampling, the stats text, and the
profiler's counting (nesting, exclusive time, frames, slowest-frame selection) and reports. It needs no game and no
Windows. From a Visual Studio developer prompt in this folder:

```
cl /std:c++20 /EHsc /I extern\AsaApi\AsaApi\Core\Public /I src tests\logic_tests.cpp
logic_tests.exe configs\config.json
```

Passing a config file validates it and prints any warnings, which is a quick way to check an edit before
putting it on a server.

Add `--shipped` after the path to also check the file against the values expected from the shipped
config. Run it on both shipped files after changing either, since they must hold the same values:

```
logic_tests.exe configs\config.json --shipped
logic_tests.exe configs\config.commented.json --shipped
```

## Files

| File | Purpose |
|---|---|
| `src\Main.cpp` | Timer, console-variable apply/reapply/restore, timed GC, structure pass, stats, commands. |
| `src\EngineBridge.h` | Engine access for AsaApi: running console commands and capturing their output, GC requests, frame counter, UObject array, process memory, and the load-time symbol check. |
| `src\GridUpdate.h` | The replication grid throttle: its hook and the checks that let an update run anyway. |
| `src\SpreadPurge.h` | Spreads the destroying part of a collection over later frames. |
| `src\PerfLogic.h` | Config parsing, name/value checks, reply parsing, tick-rate window, stats text. No game dependencies. |
| `src\Profiler.h` | The profiler's hooks, game-thread filter and capture (installs the hooks, removes them, writes the reports). |
| `src\PluginCallbacks.h` | Finds other plugins' tick and timer callbacks in AsaApi and wraps them with a timer during a capture. |
| `src\ProfileLogic.h` | The profiler's counting and its summary, CSV and trace output. No game dependencies. |
| `configs\config.json` | Default configuration. |
| `configs\config.commented.json` | The same configuration with every setting explained. Not read by the plugin. |
| `configs\PluginInfo.json` | Plugin metadata read by AsaApi. |
| `..\THIRD-PARTY-NOTICES.md` | License notices for nlohmann/json, spdlog and the fmt copy bundled with spdlog, compiled into the DLL. Copied into the build output. |
| `tests\logic_tests.cpp` | Stand-alone tests for `PerfLogic.h`, `ProfileLogic.h` and the shipped config. |
| `vcpkg.json` | vcpkg manifest (fmt). |
| `extern\AsaApi` | AsaApi submodule the plugin builds against. |
