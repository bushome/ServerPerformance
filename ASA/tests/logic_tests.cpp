// Stand-alone tests for src/PerfLogic.h and src/ProfileLogic.h. No game, server API DLL or Windows needed.
//
// Build and run from the project folder (any C++20 compiler):
//   cl /std:c++20 /EHsc /I extern\AsaApi\AsaApi\Core\Public /I src tests\logic_tests.cpp && logic_tests.exe configs\config.json
//   clang++ -std=c++20 -I extern/AsaApi/AsaApi/Core/Public -I src tests/logic_tests.cpp -o logic_tests && ./logic_tests configs/config.json
// (ASE folder: use extern\AseApi\version\Core\Public as the first include path.)
//
// The optional argument is a config.json to validate. Add --shipped after it to also check the file
// against the expectations for the shipped config at the bottom of this file:
//   logic_tests.exe configs\config.json --shipped
// configs\config.commented.json holds the same values, so it must pass the same check.

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "PerfLogic.h"
#include "ProfileLogic.h"

using namespace Perf;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(condition) \
	do { \
		++g_checks; \
		if (!(condition)) { \
			++g_failures; \
			std::cerr << "FAILED line " << __LINE__ << ": " #condition "\n"; \
		} \
	} while (false)

static bool Near(double a, double b) { return std::fabs(a - b) < 1e-9; }

static Settings Parse(const char* text)
{
	return ParseSettings(nlohmann::json::parse(text, nullptr, true, true));
}

static bool HasWarning(const Settings& s, const std::string& part)
{
	for (const std::string& warning : s.warnings)
		if (warning.find(part) != std::string::npos)
			return true;
	return false;
}

static void TestDefaults()
{
	const Settings s = Parse("{}");
	CHECK(!s.auto_gc && s.auto_gc_minutes == 15 && !s.full_purge && s.spread_destroy_ms == 0.0);
	CHECK(s.post_boot_release_minutes == 0 && s.release_above_private_mb == 0);
	CHECK(s.release_cooldown_minutes == 60 && !s.release_trim);
	CHECK(Near(s.hitch_threshold, 25.0));
	CHECK(s.cvars.empty());
	CHECK(s.cvar_reapply_seconds == 300);
	CHECK(!s.structures);
	CHECK(Near(s.structure_net_frequency, 0.2) && Near(s.structure_min_net_frequency, 0.1));
	CHECK(s.structure_check_seconds == 300 && s.structure_exclude.empty());
	CHECK(s.stats_seconds == 300 && !s.stats_to_api_log && s.count_actors && s.network);
	CHECK(s.stats_log_max_mb == 5 && s.stats_log_files == 3);
	CHECK(s.warnings.empty());
}

static void TestParsing()
{
	const Settings s = Parse(R"({
		// comments are allowed
		"GarbageCollection": { "AutoGC_Enabled": true, "AutoGC_Interval_Minutes": 30, "FullPurge": true,
			"PostBootRelease_Minutes": 45, "ReleaseAbovePrivate_MB": 16000, "ReleaseCooldown_Minutes": 120, "ReleaseTrimMemory": true },
		"ConsoleVariables": { "t.MaxFPS": 60, "gc.ActorClusteringEnabled": true, "p.Ratio": 0.25, "r.Mode": "Fast" },
		"ConsoleVariables_Reapply_Seconds": 0,
		"Structures": { "Enabled": true, "NetUpdateFrequency": 0.5, "MinNetUpdateFrequency": 0.25,
			"CheckInterval_Seconds": 60, "ExcludeClassesContaining": [ " Turret ", "Door" ] },
		"Stats": { "LogInterval_Seconds": 0, "AlsoWriteToApiLog": true, "CountDinosAndStructures": false, "IncludeNetwork": false,
			"HitchThreshold_TicksPerSecond": 0,
			"LogFileMaxSize_MB": 10, "LogFilesKept": 5 }
	})");
	CHECK(s.auto_gc && s.auto_gc_minutes == 30 && s.full_purge);
	CHECK(s.post_boot_release_minutes == 45 && s.release_above_private_mb == 16000);
	CHECK(s.release_cooldown_minutes == 120 && s.release_trim);
	CHECK(s.cvars.size() == 4);
	// nlohmann sorts object keys, so variables apply in name order
	CHECK(s.cvars[0].name == "gc.ActorClusteringEnabled" && s.cvars[0].value == "1");
	CHECK(s.cvars[1].name == "p.Ratio" && s.cvars[1].value == "0.25");
	CHECK(s.cvars[2].name == "r.Mode" && s.cvars[2].value == "Fast");
	CHECK(s.cvars[3].name == "t.MaxFPS" && s.cvars[3].value == "60");
	CHECK(s.cvar_reapply_seconds == 0);
	CHECK(s.structures && Near(s.structure_net_frequency, 0.5) && Near(s.structure_min_net_frequency, 0.25));
	CHECK(s.structure_check_seconds == 60);
	CHECK(s.structure_exclude.size() == 2 && s.structure_exclude[0] == "Turret");
	CHECK(s.stats_seconds == 0 && s.stats_to_api_log && !s.count_actors && !s.network);
	CHECK(Near(s.hitch_threshold, 0.0));
	CHECK(s.stats_log_max_mb == 10 && s.stats_log_files == 5);
	CHECK(s.warnings.empty());
}

static void TestWarnings()
{
	const Settings s = Parse(R"({
		"GarbageCollection": { "AutoGC_Enabled": "yes", "AutoGC_Interval_Minutes": 0 },
		"ConsoleVariables": {
			"exit": 1,
			"t.MaxFPS; quit": 1,
			"t.Good": [1, 2],
			"t.Bad": "two words",
			"t.Ok": 5
		},
		"Structures": { "NetUpdateFrequency": 0.1, "MinNetUpdateFrequency": 0.5, "ExcludeClassesContaining": "Door" },
		"Stats": 5,
		"Typo": true
	})");
	CHECK(!s.auto_gc);                      // bad type keeps the default
	CHECK(HasWarning(s, "AutoGC_Enabled"));
	CHECK(s.auto_gc_minutes == 1);          // clamped
	CHECK(HasWarning(s, "AutoGC_Interval_Minutes"));
	CHECK(s.cvars.size() == 1 && s.cvars[0].name == "t.Ok");
	CHECK(HasWarning(s, "'exit' is not a console variable name"));
	CHECK(HasWarning(s, "'t.MaxFPS; quit' is not a console variable name"));
	CHECK(HasWarning(s, "t.Good must be"));
	CHECK(HasWarning(s, "'two words' is not a valid value"));
	CHECK(Near(s.structure_min_net_frequency, 0.1));   // pulled down to NetUpdateFrequency
	CHECK(HasWarning(s, "MinNetUpdateFrequency is above"));
	CHECK(HasWarning(s, "ExcludeClassesContaining must be a list"));
	CHECK(HasWarning(s, "Stats must be an object"));
	CHECK(HasWarning(s, "unknown setting 'Typo'"));

	bool threw = false;
	try { (void)Parse("[1, 2]"); }
	catch (const std::exception&) { threw = true; }
	CHECK(threw);
}

static void TestCVarNames()
{
	CHECK(IsValidCVarName("gc.TimeBetweenPurgingPendingKillObjects"));
	CHECK(IsValidCVarName("p.Chaos.MaxSubSteps"));
	CHECK(IsValidCVarName("net_x.Y_2"));
	CHECK(!IsValidCVarName("exit"));             // no dot: a command, not a variable
	CHECK(!IsValidCVarName(".x"));
	CHECK(!IsValidCVarName("x."));
	CHECK(!IsValidCVarName("t.MaxFPS 30"));
	CHECK(!IsValidCVarName("t.MaxFPS|quit"));
	CHECK(!IsValidCVarName(""));
	CHECK(IsValidCVarValue("30") && IsValidCVarValue("-1.5") && IsValidCVarValue("1e+3") && IsValidCVarValue("Fast"));
	CHECK(!IsValidCVarValue("") && !IsValidCVarValue("1 2") && !IsValidCVarValue("1;quit") && !IsValidCVarValue("\"x\""));
}

static void TestValuesMatch()
{
	CHECK(ValuesMatch("20", "20.000000"));
	CHECK(ValuesMatch("0.2", "0.200000"));
	CHECK(ValuesMatch("1", "true"));
	CHECK(ValuesMatch("0", "False"));
	CHECK(ValuesMatch("Fast", "fast"));
	CHECK(!ValuesMatch("20", "60"));
	CHECK(!ValuesMatch("0.2", "0.21"));
	CHECK(!ValuesMatch("Fast", "Slow"));
}

static void TestReplyParsing()
{
	// UE5 query reply
	CHECK(ParseCVarReply("gc.TimeBetweenPurgingPendingKillObjects",
		"gc.TimeBetweenPurgingPendingKillObjects = \"20\"      LastSetBy: Console").value_or("") == "20");
	// UE4 style, unquoted, different case, other lines around it
	CHECK(ParseCVarReply("t.MaxFPS", "Some other line\r\nT.MAXFPS = 30.000000\r\n").value_or("") == "30.000000");
	// set reply
	CHECK(ParseCVarReply("p.Chaos.MaxSubSteps", "p.Chaos.MaxSubSteps = \"2\"").value_or("") == "2");
	// a longer name that starts the same does not match
	CHECK(!ParseCVarReply("t.MaxFPS", "t.MaxFPSSmoothing = \"1\"").has_value());
	// help text or errors are not a value
	CHECK(!ParseCVarReply("t.MaxFPS", "Unable to edit t.MaxFPS: read only").has_value());
	CHECK(!ParseCVarReply("t.MaxFPS", "").has_value());
}

static void TestHelpers()
{
	CHECK(FormatNumber(20) == "20");
	CHECK(FormatNumber(0.2) == "0.2");
	CHECK(FormatNumber(-1.5) == "-1.5");
	CHECK(FormatNumber(0.000001) == "0.000001");
	CHECK(Tokens("  ServerPerformance.CVar   t.MaxFPS  30 ").size() == 3);
	CHECK(IsExcluded("Blueprint'/Game/Structures/StructureBP_Turret.StructureBP_Turret_C'", { "turret" }));
	CHECK(!IsExcluded("Blueprint'/Game/Structures/Wall.Wall_C'", { "turret", "door" }));
	CHECK(NeedsLowering(1.0, 0.2) && !NeedsLowering(0.2, 0.2) && !NeedsLowering(0.1, 0.2));
	CHECK(FormatDuration(-1) == "never");
	CHECK(FormatDuration(59) == "59s");
	CHECK(FormatDuration(3725) == "1h 2m");
	CHECK(FormatDuration(90061) == "1d 1h 1m");
}

static void TestMemoryRelease()
{
	// over the limit, never released: due
	CHECK(MemoryReleaseDue(20000, 16000, 1000, -1, 60));
	// under or at the limit, or limit off, or memory unknown: not due
	CHECK(!MemoryReleaseDue(15000, 16000, 1000, -1, 60));
	CHECK(!MemoryReleaseDue(16000, 16000, 1000, -1, 60));
	CHECK(!MemoryReleaseDue(20000, 0, 1000, -1, 60));
	CHECK(!MemoryReleaseDue(-1, 16000, 1000, -1, 60));
	// cooldown: 60 minutes since the last release
	CHECK(!MemoryReleaseDue(20000, 16000, 1000 + 3599, 1000, 60));
	CHECK(MemoryReleaseDue(20000, 16000, 1000 + 3600, 1000, 60));

	CHECK(FormatRelease("after boot", 22100.4, 10300.2, 120) ==
		"Memory release (after boot): private 22100 MB before, 10300 MB 2 min later (-11800 MB)");
	CHECK(FormatRelease("command", 10000, 10050, 90).find("10050 MB 90 s later (+50 MB)") != std::string::npos);
	CHECK(FormatRelease("command", -1, 10000, 120).find("unavailable") != std::string::npos);
	CHECK(FormatTrim(22100, 10300, 22000, 10200) ==
		"Memory trim: private 22100 -> 10300 MB (-11800 MB), working set 22000 -> 10200 MB (-11800 MB)");
	CHECK(FormatTrim(-1, 0, 0, 0).find("unavailable") != std::string::npos);
	CHECK(FormatSignedMb(0) == "0 MB");
}

static void TestHitch()
{
	// a normal second at a 30 fps cap
	CHECK(!DescribeHitch(30, 1.0, 25.0).has_value());
	// a garbage collection: ~0.25 s lost in one second
	const std::optional<std::string> gc = DescribeHitch(22, 1.0, 25.0);
	CHECK(gc.has_value() && gc->find("22 frames in 1.0 s (22.0 per second)") != std::string::npos);
	// a freeze arrives as one long sample
	const std::optional<std::string> freeze = DescribeHitch(16, 7.3, 25.0);
	CHECK(freeze.has_value() && freeze->find("16 frames in 7.3 s (2.2 per second)") != std::string::npos);
	// threshold 0 turns it off; a zero-length sample is ignored
	CHECK(!DescribeHitch(1, 10.0, 0.0).has_value());
	CHECK(!DescribeHitch(0, 0.0, 25.0).has_value());
}

static void TestTickWindow()
{
	TickWindow w;
	CHECK(w.Count() == 0 && Near(w.Average(), 0) && Near(w.Min(), 0));
	w.Add(30); w.Add(20); w.Add(40); w.Add(-1);   // negative samples are ignored
	CHECK(w.Count() == 3 && Near(w.Average(), 30) && Near(w.Min(), 20) && Near(w.Max(), 40));
	w.Reset();
	CHECK(w.Count() == 0);

	CHECK(Near(TicksPerSecond(100, 130, 1.0), 30));
	CHECK(Near(TicksPerSecond(100, 130, 2.0), 15));
	CHECK(TicksPerSecond(130, 100, 1.0) < 0);
	CHECK(TicksPerSecond(100, 130, 0.0) < 0);
}

static ConnectionSample Conn(double ping, long long in_b, long long out_b, long long in_p, long long out_p,
	long long in_l, long long out_l, long long queued)
{
	ConnectionSample c;
	c.ping_seconds = ping; c.in_bytes = in_b; c.out_bytes = out_b; c.in_packets = in_p; c.out_packets = out_p;
	c.in_lost = in_l; c.out_lost = out_l; c.queued_bits = queued;
	return c;
}

static void TestNetWindow()
{
	NetWindow w;
	CHECK(w.Summary().samples == 0 && w.Summary().connections == -1 && w.Summary().out_kbps_avg < 0);

	// second 1: two players
	w.Add({ Conn(0.050, 1024, 10240, 30, 60, 0, 1, -500), Conn(0.150, 2048, 20480, 30, 39, 0, 0, 800) });
	// second 2: nobody online
	w.Add({});
	NetStats n = w.Summary();
	CHECK(n.samples == 2 && n.connections == 0);
	CHECK(Near(n.out_kbps_avg, 15.0));    // (10 + 20 KB) over 2 seconds
	CHECK(Near(n.out_kbps_peak, 30.0));
	CHECK(Near(n.in_kbps_avg, 1.5) && Near(n.in_kbps_peak, 3.0));
	CHECK(Near(n.ping_ms_avg, 100.0) && Near(n.ping_ms_max, 150.0));
	CHECK(Near(n.out_loss_pct, 1.0));     // 1 lost of 99 sent + 1 lost
	CHECK(Near(n.in_loss_pct, 0.0));
	CHECK(Near(n.saturated_pct, 50.0));   // one of two connection-seconds had queued data

	// fields this server build doesn't report stay unknown
	NetWindow partial;
	ConnectionSample only_ping;
	only_ping.ping_seconds = 0.02;
	partial.Add({ only_ping });
	n = partial.Summary();
	CHECK(n.out_kbps_avg < 0 && n.out_loss_pct < 0 && n.saturated_pct < 0);
	CHECK(Near(n.ping_ms_avg, 20.0));

	w.Reset();
	CHECK(w.Samples() == 0);
}

static void TestStatsText()
{
	Snapshot s;
	s.uptime_seconds = 3725;
	s.players = 12;
	s.tick_samples = 300; s.tick_avg = 29.94; s.tick_min = 18.0; s.tick_max = 30.0; s.hitches = 2;
	s.uobjects = 1500000; s.uobject_slots = 1600000; s.uobject_capacity = 2162688; s.objects_outside_gc = 400000;
	s.dinos = 3000; s.structures = 90000;
	s.working_set_mb = 18432.4; s.peak_working_set_mb = 20000; s.private_mb = 19000; s.system_available_mb = 100000; s.system_total_mb = 262144;
	s.forced_gcs = 4; s.seconds_since_forced_gc = 120;
	s.cvars = { { "t.MaxFPS", "30" } };
	s.network = true;
	s.net.samples = 300; s.net.connections = 12; s.net.out_kbps_avg = 850.4; s.net.out_kbps_peak = 2100;
	s.net.in_kbps_avg = 120; s.net.in_kbps_peak = 300; s.net.ping_ms_avg = 45; s.net.ping_ms_max = 210;
	s.net.out_loss_pct = 0.25; s.net.in_loss_pct = 0.1; s.net.saturated_pct = 1.2;

	const std::string text = FormatStatsText(s, true);
	CHECK(FormatStatsText(s, false).find("t.MaxFPS") == std::string::npos);
	CHECK(text.find("Uptime 1h 2m, players 12") != std::string::npos);
	CHECK(text.find("avg 29.9, min 18.0, max 30.0, hitches 2") != std::string::npos);
	CHECK(text.find("1500000 live, 1600000 slots used of 2162688") != std::string::npos);
	CHECK(text.find("Dinos 3000, structures 90000") != std::string::npos);
	CHECK(text.find("working set 18432 MB") != std::string::npos);
	CHECK(text.find("Forced GCs: 4, last 2m 0s ago") != std::string::npos);
	CHECK(text.find("t.MaxFPS = 30") != std::string::npos);
	CHECK(text.find("Network (last 300s): 12 connections, out avg 850 KB/s (peak 2100)") != std::string::npos);
	CHECK(text.find("ping avg 45 ms (max 210), loss out 0.2% / in 0.1%, bandwidth-limited 1.2%") != std::string::npos);
	CHECK(text.back() != '\n');

	const std::string line = FormatStatsLine(s);
	CHECK(line.find("players=12 tick_avg=29.9") != std::string::npos);
	CHECK(line.find("hitches=2") != std::string::npos);
	CHECK(line.find("dinos=3000 structures=90000") != std::string::npos);
	CHECK(line.find('\n') == std::string::npos);
	CHECK(line.find("connections=12 out_kbps_avg=850 out_kbps_peak=2100") != std::string::npos);
	CHECK(line.find("saturated_pct=1.2") != std::string::npos);

	const nlohmann::json j = StatsJson(s);
	CHECK(j["players"] == 12);
	CHECK(j["tick"]["hitches"] == 2);
	CHECK(j["uobjects"]["live"] == 1500000);
	CHECK(j["cvars"]["t.MaxFPS"] == "30");
	CHECK(j["network"]["connections"] == 12);
	CHECK(Near(j["network"]["ping_ms_max"].get<double>(), 210));

	Snapshot unknown;
	CHECK(FormatStatsText(unknown, false).find("UObjects: ? live") != std::string::npos);
	CHECK(FormatStatsText(unknown, false).find("Dinos") == std::string::npos);
	CHECK(StatsJson(unknown)["players"].is_null());
	CHECK(StatsJson(unknown)["network"].is_null());
	CHECK(FormatStatsLine(unknown).find("connections=") == std::string::npos);
}

// Expectations for configs/config.json and configs/config.commented.json (same values).
static void TestProfilerSettings()
{
	const Settings d = Parse("{}");
	CHECK(d.profiler && d.profiler_default_seconds == 60 && d.profiler_max_seconds == 600);
	CHECK(d.profiler_plugins && d.profiler_replication && d.profiler_engine);
	CHECK(!Parse(R"({ "Profiler": { "TimeEngineStages": false } })").profiler_engine);
	CHECK(!Parse(R"({ "Profiler": { "TimeReplicationStages": false } })").profiler_replication);
	CHECK(d.profiler_events && d.profiler_worst_frames == 10 && d.profiler_trace_min_us == 50 && d.profiler_summary_top == 15);

	const Settings s = Parse(R"({ "Profiler": { "Enabled": false, "DefaultCapture_Seconds": 30, "MaxCapture_Seconds": 120,
		"TimeBlueprintEvents": false, "TimePluginCallbacks": false, "TraceSlowestFrames": 0, "TraceMinCall_Microseconds": 10, "SummaryRows": 5 } })");
	CHECK(!s.profiler && s.profiler_default_seconds == 30 && s.profiler_max_seconds == 120);
	CHECK(!s.profiler_plugins);
	CHECK(!s.profiler_events && s.profiler_worst_frames == 0 && s.profiler_trace_min_us == 10 && s.profiler_summary_top == 5);
	CHECK(s.warnings.empty());

	const Settings c = Parse(R"({ "Profiler": { "DefaultCapture_Seconds": 900, "MaxCapture_Seconds": 300 } })");
	CHECK(c.profiler_default_seconds == 300 && HasWarning(c, "DefaultCapture_Seconds"));
	CHECK(HasWarning(Parse(R"({ "Profiler": 5 })"), "Profiler must be an object"));
	CHECK(!HasWarning(Parse(R"({ "Profiler": {} })"), "unknown setting"));
}

static void TestGridUpdate()
{
	CHECK(Parse("{}").grid_update_frames == 1);
	CHECK(Parse(R"({ "Replication": { "GridUpdate_Frames": 3 } })").grid_update_frames == 3);
	CHECK(!HasWarning(Parse(R"({ "Replication": {} })"), "unknown setting"));
	CHECK(HasWarning(Parse(R"({ "Replication": { "GridUpdate_Frames": 0 } })"), "GridUpdate_Frames"));
	CHECK(HasWarning(Parse(R"({ "Replication": { "GridUpdate_Frames": 99 } })"), "GridUpdate_Frames"));

	auto pattern = [](EveryNth& gate, int calls)
	{
		std::string out;
		for (int i = 0; i < calls; ++i)
			out += gate.ShouldRun(false) ? 'R' : '.';
		return out;
	};
	EveryNth gate;
	CHECK(pattern(gate, 4) == "RRRR");   // 1 = every call
	gate.SetInterval(3);
	CHECK(pattern(gate, 7) == "R..R..R");
	CHECK(gate.Calls() == 11 && gate.Held() == 4);
	CHECK(!gate.ShouldRun(false));
	CHECK(gate.ShouldRun(true));         // must run: runs, and the count starts again
	CHECK(pattern(gate, 3) == "..R");
	for (int i = 0; i < 5; ++i)
		CHECK(gate.ShouldRun(true));
	gate.SetInterval(2);
	CHECK(pattern(gate, 4) == "R.R.");
	gate.SetInterval(0);
	CHECK(gate.Interval() == 1 && pattern(gate, 3) == "RRR");

	CHECK(Parse("{}").grid_max_postpone == 2);
	CHECK(Parse(R"({ "Replication": { "GridUpdate_MaxPostpone_Frames": 0 } })").grid_max_postpone == 0);
	CHECK(HasWarning(Parse(R"({ "Replication": { "GridUpdate_MaxPostpone_Frames": 11 } })"), "GridUpdate_MaxPostpone_Frames"));

	// L = a frame running long, s = a normal one, M = must run.
	auto play = [](EveryNth& g, const std::string& frames)
	{
		std::string out;
		for (char f : frames)
			out += g.ShouldRun(f == 'M', f != 's') ? 'R' : '.';
		return out;
	};
	EveryNth wait;
	wait.SetInterval(3);
	CHECK(play(wait, "sssLs") == "R..R." && wait.Postponed() == 0);   // may not wait by default
	wait = EveryNth{};
	wait.SetInterval(3);
	wait.SetMaxPostpone(2);
	CHECK(play(wait, "sLLs") == "R..R");         // long frames that aren't due change nothing
	CHECK(wait.Postponed() == 0);
	CHECK(play(wait, "ssLssss") == "...R..R");   // due on a long one: runs on the next, then counts from there
	CHECK(wait.Postponed() == 1);
	CHECK(play(wait, "LLLLLLLLLL") == "....R....R");   // all long: still runs, every 3 + 2
	CHECK(play(wait, "ssLMss") == "...R..");     // must run beats waiting
	CHECK(play(wait, "LLLs") == "..R." );        // and the wait starts afresh: two more allowed
	CHECK(wait.Calls() == wait.Held() + 8);

	// Two grids, each called once per frame. c = a collection after the calls (where the engine has it),
	// b = one before them, d = both, p = still destroying objects. The answers for grid A.
	auto grids = [](GridGates& g, std::uint64_t& frame, std::uint64_t& collection, const std::string& frames)
	{
		static const int a = 0, b = 0;
		std::string first, second;
		for (char f : frames)
		{
			++frame;
			if (f == 'b' || f == 'd')
				collection = frame;
			first += g.ShouldRun(&a, frame, collection, f == 'p', f == 'M', f == 'L') ? 'R' : '.';
			second += g.ShouldRun(&b, frame, collection, f == 'p', f == 'M', f == 'L') ? 'R' : '.';
			if (f == 'c' || f == 'd')
				collection = frame;
		}
		return first == second ? first : first + "/" + second;
	};
	std::uint64_t frame = 1000, collection = 0;
	GridGates two;
	two.SetInterval(3);
	two.SetMaxPostpone(2);
	CHECK(grids(two, frame, collection, "sssssss") == "R..R..R");   // each keeps its own count
	CHECK(two.Grids() == 2 && two.Calls() == 14 && two.Held() == 8 && two.Collected() == 0);
	CHECK(grids(two, frame, collection, "scsss") == "..R..");       // a collection: the next call runs
	CHECK(two.Collected() == 2);
	CHECK(grids(two, frame, collection, "bssss") == "RR..R");       // before the calls: that one, and the next to be sure
	CHECK(grids(two, frame, collection, "dssss") == "RR..R");       // two in one frame leave the same number
	CHECK(two.Collected() == 10);
	CHECK(grids(two, frame, collection, "cpppsssss") == ".RRRR..R.");   // while destroying, and once after it
	CHECK(two.Collected() == 18);
	CHECK(grids(two, frame, collection, "spsss") == ".RR..");       // destroying that started without a new number
	CHECK(grids(two, frame, collection, "LLLss") == "..R..");       // long frames: waits two, then runs
	CHECK(two.Postponed() == 4);
	CHECK(grids(two, frame, collection, "Msss") == "R..R");
	two.SetInterval(1);
	CHECK(two.Interval() == 1 && grids(two, frame, collection, "sss") == "RRR");
	two.SetInterval(3);
	CHECK(grids(two, frame, collection, "ss") == "R.");
	frame += GridGates::kForgetFrames;
	CHECK(grids(two, frame, collection, "Ls") == "R.");             // not seen for a while: runs at once
	static const int c = 0;
	frame += GridGates::kForgetFrames + 1;
	CHECK(two.ShouldRun(&c, frame, collection, false, false, true) && two.Grids() == 1);   // the old ones are gone

	// A collection waits one frame for a held back call.
	GridGates late;
	late.SetInterval(5);
	CHECK(!late.DelayCollection(frame));                          // no grid at all
	CHECK(grids(late, frame, collection, "s") == "R" && !late.DelayCollection(frame));
	CHECK(grids(late, frame, collection, "s") == "." && late.DelayCollection(frame));
	CHECK(!late.DelayCollection(frame));                          // asked again: not twice
	CHECK(grids(late, frame, collection, "s") == "R");            // the call it waited for
	CHECK(!late.DelayCollection(frame));
	collection = frame;                                           // the collection
	CHECK(grids(late, frame, collection, "sss") == "R..");
	CHECK(!late.DelayCollection(frame));                          // held back, but too soon after the last delay
	CHECK(grids(late, frame, collection, "ssssssss") == "..R....R");
	CHECK(grids(late, frame, collection, "s") == "." && !late.DelayCollection(frame + 2));   // not called lately
	CHECK(late.DelayCollection(frame + 1) && !late.DelayCollection(frame + 2));   // the call never comes: go ahead
	CHECK(late.Delays() == 2);

	FrameLoad load;
	CHECK(!load.IsLong(-1.0) && load.Average() < 0.0);
	CHECK(!load.IsLong(std::nan("")) && load.Average() < 0.0);
	CHECK(!load.IsLong(20.0) && load.Average() == 20.0);
	CHECK(!load.IsLong(26.0));    // under 1.35 times
	CHECK(load.IsLong(40.0));
	for (int i = 0; i < 30 * 20; ++i)   // one long frame a second stays long
		CHECK(load.IsLong(i % 30 == 0 ? 40.0 : 20.0) == (i % 30 == 0));
	CHECK(load.Average() > 20.0 && load.Average() < 22.0);
	CHECK(load.IsLong(600.0) && load.Average() < 22.5);   // a freeze barely moves it
	for (int i = 0; i < 400; ++i)
		(void)load.IsLong(40.0);
	CHECK(!load.IsLong(41.0));    // always this busy: normal now
	FrameLoad idle;
	(void)idle.IsLong(2.0);
	CHECK(!idle.IsLong(6.0) && idle.IsLong(8.0));   // a nearly idle server: 5 ms over at least
}

static void TestEngineStages()
{
	using namespace Prof;
	int prephysics = 0, network = 0, function = 0, timer = 0;
	Report report;
	report.seconds = 1.0;
	report.ticks_per_ms = 10.0;
	bool created = false;
	Recorder r(Options{}, 0);
	const auto wait = r.Index(Kind::FrameWait, nullptr, created);
	const auto group = r.Index(Kind::TickGroup, &prephysics, created);
	const auto net = r.Index(Kind::EngineStage, &network, created);
	const auto actor = r.Index(Kind::ActorTick, &function, created);
	const auto event = r.Index(Kind::Event, &timer, created);
	r.SetName(group, "tick group: before physics");
	r.SetName(net, "network: send");
	CHECK(FormatStages(r, report, 5).empty());

	// Two frames of 400. Waiting [0,100], 10 untimed, tick group [110,210] with an actor [120,180] in
	// it, then a timer event [230,260] with 20 untimed before and 40 (first frame) or 90 after it,
	// then sending until 370.
	for (int f = 0; f < 2; ++f)
	{
		const Ticks t = static_cast<Ticks>(f) * 400;
		const Ticks send = t + (f == 0 ? 300 : 350);
		r.BeginFrame(static_cast<std::uint64_t>(f) + 7, t, 1000 + t);
		r.Push(wait, t); r.Pop(t + 100);
		r.AddWaitCycles(5);
		r.Push(group, t + 110); r.Push(actor, t + 120); r.Pop(t + 180); r.Pop(t + 210);
		r.Push(event, t + 230); r.Pop(t + 260);
		r.Push(net, send); r.Pop(t + 370);
	}
	r.BeginFrame(9, 800, 1800);

	// Waiting isn't work: 100 + 30 + 70 and 100 + 30 + 20.
	CHECK(r.CoveredInFinishedFrames() == 350);
	const std::vector<Gap> gaps = r.Gaps();
	CHECK(gaps.size() == 3);
	CHECK(gaps[0].after == group && gaps[0].before == net && gaps[0].count == 2);
	CHECK(gaps[0].total == 170 && gaps[0].longest == 110 && gaps[0].longest_frame == 8);   // the event is not in it
	CHECK(gaps[1].after == net && gaps[1].before == wait && gaps[1].total == 30 && gaps[1].count == 1);
	CHECK(gaps[2].after == wait && gaps[2].before == group && gaps[2].total == 20);

	const std::string text = FormatStages(r, report, 5);
	CHECK(text.find("Waiting for the next frame: 10.00 ms per frame, 0.50 ms of it") != std::string::npos);
	CHECK(text.find("  10.000  4.000  10.00  tick group: before physics") != std::string::npos);
	CHECK(text.find("  4.500  4.500  7.00  network: send") != std::string::npos);
	CHECK(text.find("outside any timed call: 11.000 ms per frame") != std::string::npos);
	CHECK(text.find("  8.500  11.00  after tick group: before physics, before network: send (longest in frame 8)") != std::string::npos);
	// Only the largest one, and any with a long single one.
	const std::string one = FormatStages(r, report, 0);
	CHECK(one.find("after tick group") != std::string::npos && one.find("after network") == std::string::npos);
	// 17.5 ms timed and 0.5 ms spent waiting, of 40 ms.
	CHECK(FormatSummary(r, report, 5).find("timed work 17.50 ms per frame of 40.00 ms CPU per frame (45% accounted") != std::string::npos);
	CHECK(FormatSummary(r, report, 5).find("Engine stages (") != std::string::npos);

	// Naming time and nested stages stay out of the gaps.
	Recorder n(Options{}, 0);
	const auto outer = n.Index(Kind::EngineStage, &network, created);
	const auto inner = n.Index(Kind::EngineStage, &timer, created);
	n.BeginFrame(1, 0, 0);
	n.Push(outer, 0); n.Push(inner, 5); n.Pop(8); n.Pop(10);
	n.AddOverhead(15);
	n.Push(outer, 30); n.Pop(40);
	CHECK(n.Gaps().size() == 1 && n.Gaps()[0].total == 5 && n.Gaps()[0].after == outer);
}

static void TestReplicationReport()
{
	using namespace Prof;
	int dino = 0, box = 0, moving = 0, still = 0, cell = 0;
	Report report;
	report.seconds = 1.0;
	report.ticks_per_ms = 10.0;
	bool created = false;
	CHECK(ShortName("/Script/ShooterGame.Grid") == "Grid" && ShortName("Grid") == "Grid");

	Recorder r(Options{}, 0);
	const auto all = r.Index(Kind::Replication, nullptr, created);
	const auto conn = r.Index(Kind::RepConnection, nullptr, created);
	const auto grid1 = r.Index(Kind::RepGrid, &moving, created);
	const auto grid2 = r.Index(Kind::RepGrid, &still, created);
	const auto gather1 = r.Index(Kind::RepGather, &moving, created);
	const auto gather2 = r.Index(Kind::RepGather, &cell, created);
	const auto sort = r.Index(Kind::RepSort, nullptr, created);
	const auto send = r.Index(Kind::RepSend, nullptr, created);
	const auto pre = r.Index(Kind::RepPreUpdate, &dino, created);
	const auto actor = r.Index(Kind::RepActor, &dino, created);
	CHECK(created);   // the same class under another kind is its own entry
	r.SetName(actor, "/Game/Dino.Dino_C");
	r.SetName(grid1, "/Script/ShooterGame.MovingGrid");
	r.SetName(grid2, "/Script/ShooterGame.DormantGrid");

	// One frame of 330: replication [0,200] = connection [0,5], grids [10,100] and [100,110],
	// gather [110,130] with another node [115,125] inside, sort [130,180] with send [160,175] inside
	// (pre-update [161,163], one actor [163,173]); 25 left over.
	r.BeginFrame(1, 0, 0);
	r.Push(all, 0);
	r.Push(conn, 0); r.Pop(5);
	r.Push(grid1, 10); r.Pop(100);
	r.Push(grid2, 100); r.Pop(110);
	r.Push(gather1, 110); r.Push(gather2, 115); r.Pop(125); r.Pop(130);
	r.Push(sort, 130);
	r.Push(send, 160); r.Push(pre, 161); r.Pop(163); r.Push(actor, 163); r.Pop(173); r.Pop(175);
	r.Pop(180);
	r.Pop(200);
	r.BeginFrame(2, 330, 0);

	CHECK(TotalOfKind(r, Kind::RepGrid).inclusive == 100 && TotalOfKind(r, Kind::RepGrid).longest == 90);
	CHECK(TotalOfKind(r, Kind::RepGather).inclusive == 30 && TotalOfKind(r, Kind::RepGather).exclusive == 20);
	CHECK(TotalOfKind(r, Kind::Replication).exclusive == 25);
	CHECK(FormatReplication(r, report, 5).empty());   // stages not timed: no section
	CHECK(FormatSummary(r, report, 5).find("Replication by stage") == std::string::npos);

	ReplicationCounts& counts = r.Replication();
	counts.stages_timed = true;
	counts.has_driver = true;
	counts.sorted = 70;
	counts.grids[&moving].walked = 50000;
	counts.classes[&dino] = { "/Game/Dino.Dino_C", 1600 };
	counts.classes[&box] = { "/Game/Box.Box_C", 50 };

	const std::string text = FormatReplication(r, report, 5);
	CHECK(text.find("  20.000  20.00  all of it") != std::string::npos);
	CHECK(text.find("  0.500  0.50  connections:") != std::string::npos);
	CHECK(text.find("  10.000  9.00  grid:") != std::string::npos);
	CHECK(text.find("  9.000  9.00    MovingGrid, 50000 actors") != std::string::npos);
	CHECK(text.find("  1.000  1.00    DormantGrid, 0 actors") != std::string::npos);
	CHECK(text.find("  2.000  2.00  gather:") != std::string::npos);
	CHECK(text.find("  3.500  -  sort:") != std::string::npos);
	CHECK(text.find("  1.500  1.50  send:") != std::string::npos);
	CHECK(text.find("  0.200  0.20    of which the actors' own preparation") != std::string::npos);
	CHECK(text.find("  1.000  1.00    of which updating the actors") != std::string::npos);
	CHECK(text.find("  2.500  -  anything else") != std::string::npos);   // the stages add up to all of it
	CHECK(text.find("70 actors to send, 1 updates made") != std::string::npos);
	CHECK(text.find("1650 actors of 2 classes") != std::string::npos);
	CHECK(text.find("  1600  /Game/Dino.Dino_C") < text.find("  50  /Game/Box.Box_C"));
	CHECK(text.find("  1.000  1.0  1.00  /Game/Dino.Dino_C") != std::string::npos);
	CHECK(FormatReplication(r, report, 1).find("Box_C") == std::string::npos);
	CHECK(FormatSummary(r, report, 5).find("Replication by stage") != std::string::npos);

	const std::string csv = FormatCsv(r, report);
	CHECK(csv.find("\nRepActor,/Game/Dino.Dino_C,1,") != std::string::npos);
	CHECK(csv.find("\nRepInGrid,/Game/Dino.Dino_C,1600,,,,,,\n") != std::string::npos);
	std::istringstream rows(csv);
	for (std::string row; std::getline(rows, row);)
		CHECK(std::count(row.begin(), row.end(), ',') == 8);   // every row has every column

	// No replication graph, or no stage seen: says so instead of printing zeros.
	Recorder other(Options{}, 0);
	const auto only = other.Index(Kind::Replication, nullptr, created);
	other.BeginFrame(1, 0, 0);
	other.Push(only, 0); other.Pop(50);
	other.BeginFrame(2, 100, 0);
	other.Replication().stages_timed = true;
	CHECK(FormatReplication(other, report, 5).find("doesn't use a replication graph") != std::string::npos);
	other.Replication().has_driver = true;
	CHECK(FormatReplication(other, report, 5).find("No stage was seen") != std::string::npos);
	CHECK(FormatReplication(other, report, 5).find("sort:") == std::string::npos);
}

static void TestRecorder()
{
	using namespace Prof;
	int a_key = 0, b_key = 0, c_key = 0;
	Options options;
	options.worst_frames = 2;
	options.min_trace_event_ticks = 5;
	Recorder r(options, 1000);

	bool created = false;
	const auto a = r.Index(Kind::ActorTick, &a_key, created);
	CHECK(created);
	r.SetName(a, "/Game/A.A_C");
	CHECK(r.Index(Kind::ActorTick, &a_key, created) == a && !created);
	CHECK(r.Index(Kind::Event, &a_key, created) != a && created);   // same key, other kind: other entry
	const auto b = r.Index(Kind::Event, &b_key, created);
	const auto c = r.Index(Kind::Replication, &c_key, created);
	CHECK(r.Entries()[c].name == "Replication");

	// Frame 1: A [0,100] contains B [10,30]; overhead 4 inside A; then C [100,103] (too short to trace).
	r.BeginFrame(1, 1000, 500);
	r.Push(a, 1000);
	r.Push(b, 1010);
	r.Pop(1030);
	r.AddOverhead(4);
	r.Pop(1100);
	r.Push(c, 1100);
	r.Pop(1103);
	CHECK(r.Depth() == 0);
	const Stat& sa = r.Entries()[a].stat;
	const Stat& sb = r.Entries()[b].stat;
	CHECK(sa.calls == 1 && sa.inclusive == 100 && sa.exclusive == 76 && sa.longest == 100);
	CHECK(sb.calls == 1 && sb.inclusive == 20 && sb.exclusive == 20);
	CHECK(r.Overhead() == 4);
	CHECK(r.CoveredTotal() == 103);

	// Frames 2 and 3, short and long; frame 1 lasted 200.
	r.BeginFrame(2, 1200, 600);
	r.Push(a, 1200); r.Pop(1210);
	r.BeginFrame(3, 1250, 650);
	r.Push(a, 1250); r.Pop(1260);
	r.BeginFrame(4, 1600, 900);
	CHECK(r.FramesFinished() == 3);
	CHECK(r.IntervalTotal() == 200 + 50 + 350);
	CHECK(r.LongestInterval() == 350);
	CHECK(r.CyclesInFinishedFrames() == 100 + 50 + 250);

	// The two slowest (frames 1 and 3) are kept, with their calls.
	CHECK(r.WorstFrames().size() == 2);
	bool have1 = false, have3 = false;
	for (const FrameRecord& f : r.WorstFrames())
	{
		if (f.number == 1) { have1 = true; CHECK(f.interval == 200 && f.covered == 103 && f.events.size() == 2 && f.start == 0); }
		if (f.number == 3) { have3 = true; CHECK(f.interval == 350 && f.events.size() == 1); }
	}
	CHECK(have1 && have3);

	// Deeper than the stack: counted in the parent, the pops still match.
	Recorder deep(Options{}, 0);
	const auto d = deep.Index(Kind::Event, &a_key, created);
	for (std::size_t i = 0; i < Recorder::kMaxDepth + 3; ++i)
		deep.Push(d, i);
	for (std::size_t i = 0; i < Recorder::kMaxDepth + 3; ++i)
		deep.Pop(1000);
	CHECK(deep.Depth() == 0 && deep.OverflowCalls() == 3);
	CHECK(deep.Entries()[d].stat.calls == Recorder::kMaxDepth);
	deep.Pop(2000);   // unmatched: ignored
	CHECK(deep.Entries()[d].stat.calls == Recorder::kMaxDepth);

	// Reports. 10 ticks per ms.
	Report report;
	report.seconds = 1.0;
	report.ticks_per_ms = 10.0;
	report.thread_cpu_percent = 97.5;
	const std::string csv = FormatCsv(r, report);
	CHECK(csv.rfind("kind,name,calls,", 0) == 0);
	CHECK(csv.find("\nActorTick,/Game/A.A_C,3,") != std::string::npos);
	CHECK(csv.find("ActorTick") < csv.find("Event"));   // largest exclusive first
	CHECK(CsvField("a,b \"c\"") == "\"a,b \"\"c\"\"\"");

	const std::string summary = FormatSummary(r, report, 2);
	CHECK(summary.find("3 frames") != std::string::npos);
	CHECK(summary.find("Game thread CPU: 97.5%") != std::string::npos);
	CHECK(summary.find("ActorTick /Game/A.A_C") != std::string::npos);
	CHECK(summary.find("Profiler naming overhead") != std::string::npos);

	const nlohmann::json trace = ChromeTrace(r, report);
	CHECK(trace.contains("traceEvents") && trace["traceEvents"].is_array());
	int frames = 0, calls = 0;
	for (const auto& e : trace["traceEvents"])
	{
		if (e.value("cat", "") == "Frame") ++frames;
		else if (e.value("ph", "") == "X") ++calls;
	}
	CHECK(frames == 2 && calls == 3);
	CHECK(Near(trace["traceEvents"][3]["dur"].get<double>(), 20000.0));   // frame 1: 200 ticks = 20 ms = 20000 us
}

static void TestPluginTotals()
{
	using namespace Prof;
	CHECK(ModuleLabel("D:\\ArkApi\\Plugins\\ArkShop\\ArkShop.dll") == "ArkShop");
	CHECK(ModuleLabel("SpawnControl.dll.tmp") == "SpawnControl");
	CHECK(ModuleLabel("a/b/NoDot") == "NoDot");
	CHECK(ModuleLabel("") == "(unknown)");

	int k1 = 0, k2 = 0, k3 = 0, k4 = 0, k5 = 0;
	Recorder r(Options{}, 0);
	Report report;
	report.ticks_per_ms = 10.0;
	CHECK(PluginTotals(r).empty());
	CHECK(FormatSummary(r, report, 5).find("Plugin callbacks") == std::string::npos);

	bool created = false;
	auto add = [&](Kind kind, const void* key, const char* plugin, const char* name)
	{
		const std::uint32_t index = r.Index(kind, key, created);
		r.SetName(index, std::string(plugin) + ": " + name);
		r.SetPlugin(index, plugin);
		return index;
	};
	const auto small = add(Kind::PluginTick, &k1, "Small", "Tick");
	const auto big_tick = add(Kind::PluginTick, &k2, "Big", "Tick");
	const auto big_timer = add(Kind::PluginTimer, &k3, "Big", "Timer");
	add(Kind::PluginTimer, &k4, "Idle", "Timer");   // never ran: not listed
	const auto event = r.Index(Kind::Event, &k5, created);

	r.BeginFrame(1, 0, 0);
	r.Push(small, 0); r.Pop(5);
	r.Push(big_tick, 5); r.Pop(15);
	r.Push(big_timer, 20);
	r.Push(event, 30); r.Pop(60);   // an event the timer caused counts for the plugin
	r.Pop(70);
	r.BeginFrame(2, 100, 0);

	const std::vector<PluginTotal> totals = PluginTotals(r);
	CHECK(totals.size() == 2);
	CHECK(totals[0].plugin == "Big" && totals[0].inclusive == 60 && totals[0].longest == 50);
	CHECK(totals[1].plugin == "Small" && totals[1].inclusive == 5);
	CHECK(r.Entries()[big_timer].stat.exclusive == 20);
	const std::string summary = FormatSummary(r, report, 1);   // plugins are listed whatever SummaryRows is
	CHECK(summary.find("  6.000  5.00  Big\n") != std::string::npos);
	CHECK(summary.find("  0.500  0.50  Small\n") != std::string::npos);
	CHECK(FormatCsv(r, report).find("\nPluginTimer,Big: Timer,1,") != std::string::npos);
}

static void TestSpreadDestroy()
{
	Settings s = Parse(R"({ "GarbageCollection": { "SpreadDestroy_Ms": 5 }, "ConsoleVariables": { "t.MaxFPS": 30 } })");
	CHECK(Near(s.spread_destroy_ms, 5.0) && s.warnings.empty() && s.cvars.size() == 1);
	AddSpreadDestroyCVar(s);
	CHECK(s.cvars.size() == 2 && s.cvars[1].name == kPurgeTimeCVar && ValuesMatch("0.005", s.cvars[1].value));
	CHECK(IsValidCVarName(s.cvars[1].name) && IsValidCVarValue(s.cvars[1].value));
	AddSpreadDestroyCVar(s);   // never listed twice
	CHECK(s.cvars.size() == 2);

	Settings own = Parse(R"({ "GarbageCollection": { "SpreadDestroy_Ms": 2.5 }, "ConsoleVariables": { "GC.incrementalgctimeperframe": 0.01 } })");
	AddSpreadDestroyCVar(own);
	CHECK(own.cvars.size() == 1 && own.cvars[0].value == "0.01");

	Settings off = Parse("{}");
	AddSpreadDestroyCVar(off);
	CHECK(off.cvars.empty());
	CHECK(!Parse(R"({ "GarbageCollection": { "SpreadDestroy_Ms": 500 } })").warnings.empty());

	Settings smallest = Parse(R"({ "GarbageCollection": { "SpreadDestroy_Ms": 0.5 } })");
	AddSpreadDestroyCVar(smallest);
	CHECK(smallest.cvars.size() == 1 && ValuesMatch("0.0005", smallest.cvars[0].value) && IsValidCVarValue(smallest.cvars[0].value));

	CollectionLog log;
	CHECK(log.Describe(false).find("no collection yet") != std::string::npos);
	log.Add(400.0, false);
	log.Add(610.4, true);
	log.Add(380.0, false);
	CHECK(log.Count() == 3);
	CHECK(log.Describe(false).find("3 collection(s), 1 of them full, last freeze 380 ms, longest 610 ms") != std::string::npos);
	CHECK(log.Describe(false).find("destroying now") == std::string::npos);
	CHECK(log.Describe(true).find("destroying now") != std::string::npos);
}

static void CheckShipped(const Settings& s)
{
	CHECK(s.warnings.empty());
	CHECK(s.spread_destroy_ms == 0.0);
	CHECK(!s.auto_gc && s.auto_gc_minutes == 15 && !s.full_purge);
	CHECK(s.post_boot_release_minutes == 0 && s.release_above_private_mb == 0);
	CHECK(s.release_cooldown_minutes == 60 && !s.release_trim);
	auto value_of = [&](const std::string& name) -> std::string
	{
		for (const CVarSetting& c : s.cvars)
			if (c.name == name) return c.value;
		return "";
	};
	// The ASA and ASE shipped configs differ only in their console variables.
	if (!value_of("gc.PrimalDedicatedServerOnlyTimeBetweenPurgingPendingKillObjects").empty())
	{
		// ASA
		CHECK(s.cvars.size() == 5);
		CHECK(value_of("gc.PrimalDedicatedServerOnlyTimeBetweenPurgingPendingKillObjects") == "300");
		CHECK(value_of("gc.TimeBetweenPurgingPendingKillObjectsOnIdleServerMultiplier") == "1");
		CHECK(value_of("gc.TimeBetweenPurgingPendingKillObjects").empty());   // ignored by ARK's dedicated server
		CHECK(value_of("gc.NumRetriesBeforeForcingGC") == "5");
		CHECK(value_of("gc.ActorClusteringEnabled") == "1");
	}
	else
	{
		// ASE: the engine's own interval, which the plugin writes as an engine setting
		CHECK(s.cvars.size() == 2);
		CHECK(value_of("gc.TimeBetweenPurgingPendingKillObjects") == "300");
	}
	CHECK(value_of("t.MaxFPS") == "30");
	CHECK(s.cvar_reapply_seconds == 300);
	CHECK(!s.structures);
	CHECK(Near(s.structure_net_frequency, 0.2) && Near(s.structure_min_net_frequency, 0.1));
	CHECK(s.structure_check_seconds == 300);
	CHECK(s.structure_exclude.size() == 7);
	CHECK(s.stats_seconds == 300 && !s.stats_to_api_log && s.count_actors && s.network);
	CHECK(Near(s.hitch_threshold, 25.0));
	CHECK(s.stats_log_max_mb == 5 && s.stats_log_files == 3);
	CHECK(s.profiler && s.profiler_default_seconds == 60 && s.profiler_max_seconds == 600);
	CHECK(s.profiler_plugins && s.profiler_replication && s.profiler_engine);
	CHECK(s.grid_update_frames == 1);
	CHECK(s.profiler_events && s.profiler_worst_frames == 10 && s.profiler_trace_min_us == 50 && s.profiler_summary_top == 15);
}

static void TestStructureRules()
{
	Settings a;
	a.structures = true;
	Settings b = a;
	CHECK(Perf::SameStructureRules(a, b));
	b.structure_check_seconds += 10;   // when to look, not what to do
	CHECK(Perf::SameStructureRules(a, b));
	b.structure_exclude.push_back("Vault");
	CHECK(!Perf::SameStructureRules(a, b));
	b = a;
	b.structure_net_frequency = 1.0;
	CHECK(!Perf::SameStructureRules(a, b));
	b = a;
	b.structures = false;
	CHECK(!Perf::SameStructureRules(a, b));
}

int main(int argc, char** argv)
{
	TestDefaults();
	TestSpreadDestroy();
	TestParsing();
	TestWarnings();
	TestCVarNames();
	TestValuesMatch();
	TestReplyParsing();
	TestHelpers();
	TestMemoryRelease();
	TestHitch();
	TestTickWindow();
	TestNetWindow();
	TestStatsText();
	TestProfilerSettings();
	TestRecorder();
	TestPluginTotals();
	TestGridUpdate();
	TestEngineStages();
	TestReplicationReport();
	TestStructureRules();

	if (argc > 1)
	{
		std::ifstream file(argv[1]);
		if (!file.is_open())
		{
			std::cerr << "cannot open " << argv[1] << "\n";
			return 2;
		}
		try
		{
			const Settings s = ParseSettings(nlohmann::json::parse(file, nullptr, true, true));
			std::cout << argv[1] << ": " << s.cvars.size() << " console variable(s), auto GC "
				<< (s.auto_gc ? "every " + std::to_string(s.auto_gc_minutes) + " min" : std::string("off"))
				<< ", structures " << (s.structures ? "on" : "off") << "\n";
			for (const std::string& warning : s.warnings)
				std::cout << "  warning: " << warning << "\n";
			if (argc > 2 && std::string(argv[2]) == "--shipped")
				CheckShipped(s);
		}
		catch (const std::exception& error)
		{
			std::cerr << argv[1] << ": " << error.what() << "\n";
			return 2;
		}
	}

	std::cout << g_checks - g_failures << "/" << g_checks << " checks passed\n";
	return g_failures == 0 ? 0 : 1;
}
