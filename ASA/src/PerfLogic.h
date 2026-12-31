#pragma once

// Pure logic for ServerPerformance: config parsing, console-variable reply parsing and comparison,
// tick-rate sampling and the stats report text.
//
// This header deliberately has no dependency on the game or on server API game types (only on the
// nlohmann json.hpp that ships with AsaApi and AseApi), so it can be compiled and unit-tested on any
// machine, and shared unchanged by the ASA and ASE builds. See tests/logic_tests.cpp.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "json.hpp"

namespace Perf
{
	// ------------------------------------------------------------------------------------------
	// Text helpers
	// ------------------------------------------------------------------------------------------

	inline std::string Lower(std::string text)
	{
		for (char& c : text)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return text;
	}

	inline std::string Trim(const std::string& text)
	{
		size_t begin = 0;
		size_t end = text.size();
		while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
			++begin;
		while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
			--end;
		return text.substr(begin, end - begin);
	}

	inline bool StartsWithNoCase(const std::string& text, const std::string& prefix)
	{
		return text.size() >= prefix.size() && Lower(text.substr(0, prefix.size())) == Lower(prefix);
	}

	inline bool ContainsNoCase(const std::string& text, const std::string& part)
	{
		return Lower(text).find(Lower(part)) != std::string::npos;
	}

	// Splits on whitespace.
	inline std::vector<std::string> Tokens(const std::string& text)
	{
		std::vector<std::string> out;
		std::string current;
		for (const char c : text)
		{
			if (std::isspace(static_cast<unsigned char>(c)))
			{
				if (!current.empty())
					out.push_back(std::move(current));
				current.clear();
			}
			else
			{
				current += c;
			}
		}
		if (!current.empty())
			out.push_back(std::move(current));
		return out;
	}

	// The whole string is a number (no trailing text).
	inline std::optional<double> ParseNumber(const std::string& text)
	{
		const std::string trimmed = Trim(text);
		if (trimmed.empty())
			return std::nullopt;
		char* end = nullptr;
		const double value = std::strtod(trimmed.c_str(), &end);
		if (end == nullptr || *end != '\0' || !std::isfinite(value))
			return std::nullopt;
		return value;
	}

	// Shortest plain form: 20, 0.2, 1.5 (no exponent, no trailing zeros).
	inline std::string FormatNumber(double value)
	{
		if (std::fabs(value - std::round(value)) < 1e-9 && std::fabs(value) < 1e15)
			return std::to_string(static_cast<long long>(std::llround(value)));

		char buffer[64];
		std::snprintf(buffer, sizeof(buffer), "%.6f", value);
		std::string out = buffer;
		while (!out.empty() && out.back() == '0')
			out.pop_back();
		if (!out.empty() && out.back() == '.')
			out.pop_back();
		return out;
	}

	// ------------------------------------------------------------------------------------------
	// Console variables
	// ------------------------------------------------------------------------------------------

	// Console variable names look like "gc.TimeBetweenPurgingPendingKillObjects": letters, digits,
	// '.' and '_', with at least one '.'. Anything else is refused, so neither config.json nor the
	// CVar command can be used to run an arbitrary engine command (the value is sent to the engine's
	// command processor).
	inline bool IsValidCVarName(const std::string& name)
	{
		if (name.empty() || name.size() > 128 || name.find('.') == std::string::npos)
			return false;
		if (name.front() == '.' || name.back() == '.')
			return false;
		for (const char c : name)
		{
			if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_')
				return false;
		}
		return true;
	}

	// Values are numbers or simple words: letters, digits and . _ - +
	inline bool IsValidCVarValue(const std::string& value)
	{
		if (value.empty() || value.size() > 64)
			return false;
		for (const char c : value)
		{
			if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_' && c != '-' && c != '+')
				return false;
		}
		return true;
	}

	// True when the engine's value is the one wanted. Numbers compare numerically (the engine prints
	// floats its own way, e.g. "20.000000"); true/false compare with 1/0; anything else compares as
	// text, ignoring case.
	inline bool ValuesMatch(const std::string& wanted, const std::string& actual)
	{
		auto as_number = [](const std::string& text) -> std::optional<double>
		{
			const std::string lower = Lower(Trim(text));
			if (lower == "true") return 1.0;
			if (lower == "false") return 0.0;
			return ParseNumber(lower);
		};

		const std::optional<double> a = as_number(wanted);
		const std::optional<double> b = as_number(actual);
		if (a && b)
			return std::fabs(*a - *b) <= 1e-4 * (std::max)(1.0, std::fabs(*a));
		return Lower(Trim(wanted)) == Lower(Trim(actual));
	}

	// Finds the value of `name` in what the engine printed after a console-variable query, e.g.
	//   gc.TimeBetweenPurgingPendingKillObjects = "20"      LastSetBy: Console
	//   t.MaxFPS = 30
	inline std::optional<std::string> ParseCVarReply(const std::string& name, const std::string& reply)
	{
		size_t start = 0;
		while (start <= reply.size())
		{
			size_t end = reply.find('\n', start);
			if (end == std::string::npos)
				end = reply.size();
			const std::string line = Trim(reply.substr(start, end - start));
			start = end + 1;

			if (!StartsWithNoCase(line, name))
				continue;
			std::string rest = Trim(line.substr(name.size()));
			if (rest.empty() || rest.front() != '=')
				continue;
			rest = Trim(rest.substr(1));

			if (!rest.empty() && rest.front() == '"')
			{
				const size_t close = rest.find('"', 1);
				if (close == std::string::npos)
					return rest.substr(1);
				return rest.substr(1, close - 1);
			}
			const std::vector<std::string> words = Tokens(rest);
			if (words.empty())
				return std::nullopt;
			return words.front();
		}
		return std::nullopt;
	}

	struct CVarSetting
	{
		std::string name;
		std::string value;   // as text, the way it is sent to the engine
	};

	// ------------------------------------------------------------------------------------------
	// Settings
	// ------------------------------------------------------------------------------------------

	struct Settings
	{
		// Garbage collection requested by the plugin (off by default: the engine's own schedule,
		// set through ConsoleVariables, does the work)
		bool auto_gc = false;
		int auto_gc_minutes = 15;
		bool full_purge = false;
		double spread_destroy_ms = 0.0;       // destroy unused objects over later frames, this long in each; 0 = all at once

		// Memory release: a requested collection, which (unlike the engine's scheduled ones on ARK)
		// lets the server hand memory back to Windows
		int post_boot_release_minutes = 0;    // once, this long after the world loads; 0 = off
		int release_above_private_mb = 0;     // whenever private memory is over this; 0 = off
		int release_cooldown_minutes = 60;    // at least this long between memory-limit releases
		bool release_trim = false;            // also trim the memory allocator after each release

		// Console variables, applied in this order
		std::vector<CVarSetting> cvars;
		int cvar_reapply_seconds = 300;   // 0 = only when loaded or reloaded

		// Structure replication
		bool structures = false;
		double structure_net_frequency = 0.2;
		double structure_min_net_frequency = 0.1;
		int structure_check_seconds = 300;
		std::vector<std::string> structure_exclude;

		// Replication graph
		int grid_update_frames = 1;   // update the positions in the grid every this many frames; 1 = the engine's own
		int grid_max_postpone = 2;    // frames a due update may wait for one that isn't running long; 0 = never waits

		// Stats
		int stats_seconds = 300;   // 0 = no periodic stats lines
		bool stats_to_api_log = false;
		bool count_actors = true;
		bool network = true;
		double hitch_threshold = 25.0;   // a second below this many server frames is logged; 0 = off
		int stats_log_max_mb = 5;
		int stats_log_files = 3;

		// Profiler (ServerPerformance.Profile). Its hooks exist only while a capture runs.
		bool profiler = true;
		int profiler_default_seconds = 60;
		int profiler_max_seconds = 600;
		bool profiler_events = true;          // also time UObject::ProcessEvent (Blueprint events, RPCs)
		bool profiler_plugins = true;         // also time other plugins' tick and timer callbacks
		bool profiler_replication = true;     // also time the stages of replication and count its actors
		bool profiler_engine = true;          // also time the stages of the engine's frame
		int profiler_worst_frames = 10;       // slowest frames written to the trace with every call
		int profiler_trace_min_us = 50;       // calls shorter than this are left out of the trace
		int profiler_summary_top = 15;        // rows in the summary

		std::vector<std::string> warnings;
	};

	namespace Detail
	{
		inline const nlohmann::json* Child(const nlohmann::json& parent, const char* key)
		{
			if (!parent.is_object())
				return nullptr;
			const auto it = parent.find(key);
			return it == parent.end() || it->is_null() ? nullptr : &*it;
		}

		inline void ReadBool(const nlohmann::json& parent, const char* key, bool& out, const std::string& where,
			std::vector<std::string>& warnings)
		{
			const nlohmann::json* value = Child(parent, key);
			if (value == nullptr)
				return;
			if (value->is_boolean())
				out = value->get<bool>();
			else
				warnings.push_back(where + key + " must be true or false; using " + (out ? "true" : "false"));
		}

		inline void ReadInt(const nlohmann::json& parent, const char* key, int& out, int min, int max,
			const std::string& where, std::vector<std::string>& warnings)
		{
			const nlohmann::json* value = Child(parent, key);
			if (value == nullptr)
				return;
			if (!value->is_number())
			{
				warnings.push_back(where + key + " must be a number; using " + std::to_string(out));
				return;
			}
			const double number = value->get<double>();
			const double clamped = (std::min)((std::max)(std::round(number), static_cast<double>(min)), static_cast<double>(max));
			if (clamped != number)
				warnings.push_back(where + key + " " + FormatNumber(number) + " is out of range ("
					+ std::to_string(min) + " to " + std::to_string(max) + "); using " + FormatNumber(clamped));
			out = static_cast<int>(clamped);
		}

		inline void ReadDouble(const nlohmann::json& parent, const char* key, double& out, double min, double max,
			const std::string& where, std::vector<std::string>& warnings)
		{
			const nlohmann::json* value = Child(parent, key);
			if (value == nullptr)
				return;
			if (!value->is_number())
			{
				warnings.push_back(where + key + " must be a number; using " + FormatNumber(out));
				return;
			}
			const double number = value->get<double>();
			const double clamped = (std::min)((std::max)(number, min), max);
			if (clamped != number)
				warnings.push_back(where + key + " " + FormatNumber(number) + " is out of range ("
					+ FormatNumber(min) + " to " + FormatNumber(max) + "); using " + FormatNumber(clamped));
			out = clamped;
		}

		inline const nlohmann::json& Section(const nlohmann::json& root, const char* key, std::vector<std::string>& warnings)
		{
			static const nlohmann::json empty = nlohmann::json::object();
			const nlohmann::json* section = Child(root, key);
			if (section == nullptr)
				return empty;
			if (!section->is_object())
			{
				warnings.push_back(std::string(key) + " must be an object { ... }; using its defaults");
				return empty;
			}
			return *section;
		}
	}

	// SpreadDestroy_Ms works through the engine's own per-frame limit, so it is set like any other console
	// variable (checked, set again when something changes it, put back at the end). One already in
	// ConsoleVariables wins.
	inline constexpr const char* kPurgeTimeCVar = "gc.IncrementalGCTimePerFrame";

	inline void AddSpreadDestroyCVar(Settings& s)
	{
		if (s.spread_destroy_ms <= 0.0)
			return;
		for (const CVarSetting& existing : s.cvars)
			if (Lower(existing.name) == Lower(kPurgeTimeCVar))
				return;
		s.cvars.push_back({ kPurgeTimeCVar, FormatNumber(s.spread_destroy_ms / 1000.0) });
	}

	// The collections seen since SpreadDestroy_Ms was turned on, for Stats.
	class CollectionLog
	{
	public:
		void Add(double freeze_ms, bool full)
		{
			++count_;
			full_ += full ? 1 : 0;
			last_ = freeze_ms;
			longest_ = (std::max)(longest_, freeze_ms);
		}

		long long Count() const { return count_; }

		std::string Describe(bool destroying_now) const
		{
			std::string text = "Garbage collection: destroying is spread over later frames; ";
			if (count_ == 0)
				return text + "no collection yet";
			char numbers[160];
			std::snprintf(numbers, sizeof(numbers), "%lld collection(s), %lld of them full, last freeze %.0f ms, longest %.0f ms",
				count_, full_, last_, longest_);
			return text + numbers + (destroying_now ? "; destroying now" : "");
		}

	private:
		long long count_ = 0;
		long long full_ = 0;
		double last_ = 0.0;
		double longest_ = 0.0;
	};

	inline Settings ParseSettings(const nlohmann::json& root)
	{
		using namespace Detail;

		if (!root.is_object())
			throw std::runtime_error("the top level of config.json must be an object { ... }");

		Settings s;
		std::vector<std::string>& w = s.warnings;

		const nlohmann::json& gc = Section(root, "GarbageCollection", w);
		ReadBool(gc, "AutoGC_Enabled", s.auto_gc, "GarbageCollection.", w);
		ReadInt(gc, "AutoGC_Interval_Minutes", s.auto_gc_minutes, 1, 1440, "GarbageCollection.", w);
		ReadBool(gc, "FullPurge", s.full_purge, "GarbageCollection.", w);
		ReadDouble(gc, "SpreadDestroy_Ms", s.spread_destroy_ms, 0.0, 50.0, "GarbageCollection.", w);
		ReadInt(gc, "PostBootRelease_Minutes", s.post_boot_release_minutes, 0, 1440, "GarbageCollection.", w);
		ReadInt(gc, "ReleaseAbovePrivate_MB", s.release_above_private_mb, 0, 1048576, "GarbageCollection.", w);
		ReadInt(gc, "ReleaseCooldown_Minutes", s.release_cooldown_minutes, 1, 1440, "GarbageCollection.", w);
		ReadBool(gc, "ReleaseTrimMemory", s.release_trim, "GarbageCollection.", w);

		if (const nlohmann::json* cvars = Child(root, "ConsoleVariables"))
		{
			if (!cvars->is_object())
			{
				w.push_back("ConsoleVariables must be an object { \"name\": value, ... }; no console variables are set");
			}
			else
			{
				for (auto it = cvars->begin(); it != cvars->end(); ++it)
				{
					const std::string& name = it.key();
					const nlohmann::json& value = it.value();

					if (!IsValidCVarName(name))
					{
						w.push_back("ConsoleVariables: '" + name + "' is not a console variable name; skipped");
						continue;
					}

					std::string text;
					if (value.is_boolean())
						text = value.get<bool>() ? "1" : "0";
					else if (value.is_number())
						text = FormatNumber(value.get<double>());
					else if (value.is_string())
						text = Trim(value.get<std::string>());
					else
					{
						w.push_back("ConsoleVariables." + name + " must be a number, true/false or a word; skipped");
						continue;
					}

					if (!IsValidCVarValue(text))
					{
						w.push_back("ConsoleVariables." + name + ": '" + text + "' is not a valid value; skipped");
						continue;
					}

					const auto duplicate = std::find_if(s.cvars.begin(), s.cvars.end(),
						[&](const CVarSetting& existing) { return Lower(existing.name) == Lower(name); });
					if (duplicate != s.cvars.end())
					{
						w.push_back("ConsoleVariables: '" + name + "' is listed twice; the last one is used");
						duplicate->value = text;
						continue;
					}
					s.cvars.push_back({ name, text });
				}
			}
		}
		ReadInt(root, "ConsoleVariables_Reapply_Seconds", s.cvar_reapply_seconds, 0, 86400, "", w);

		const nlohmann::json& st = Section(root, "Structures", w);
		ReadBool(st, "Enabled", s.structures, "Structures.", w);
		ReadDouble(st, "NetUpdateFrequency", s.structure_net_frequency, 0.01, 100.0, "Structures.", w);
		ReadDouble(st, "MinNetUpdateFrequency", s.structure_min_net_frequency, 0.01, 100.0, "Structures.", w);
		ReadInt(st, "CheckInterval_Seconds", s.structure_check_seconds, 10, 86400, "Structures.", w);
		if (const nlohmann::json* exclude = Child(st, "ExcludeClassesContaining"))
		{
			if (!exclude->is_array())
				w.push_back("Structures.ExcludeClassesContaining must be a list [ \"...\", ... ]; nothing is excluded");
			else
				for (const nlohmann::json& entry : *exclude)
				{
					if (entry.is_string() && !Trim(entry.get<std::string>()).empty())
						s.structure_exclude.push_back(Trim(entry.get<std::string>()));
					else
						w.push_back("Structures.ExcludeClassesContaining: entries must be non-empty text; one entry skipped");
				}
		}
		if (s.structure_min_net_frequency > s.structure_net_frequency)
		{
			w.push_back("Structures.MinNetUpdateFrequency is above NetUpdateFrequency; using "
				+ FormatNumber(s.structure_net_frequency) + " for both");
			s.structure_min_net_frequency = s.structure_net_frequency;
		}

		const nlohmann::json& rep = Section(root, "Replication", w);
		ReadInt(rep, "GridUpdate_Frames", s.grid_update_frames, 1, 10, "Replication.", w);
		ReadInt(rep, "GridUpdate_MaxPostpone_Frames", s.grid_max_postpone, 0, 10, "Replication.", w);

		const nlohmann::json& stats = Section(root, "Stats", w);
		ReadInt(stats, "LogInterval_Seconds", s.stats_seconds, 0, 86400, "Stats.", w);
		ReadBool(stats, "AlsoWriteToApiLog", s.stats_to_api_log, "Stats.", w);
		ReadBool(stats, "CountDinosAndStructures", s.count_actors, "Stats.", w);
		ReadBool(stats, "IncludeNetwork", s.network, "Stats.", w);
		ReadDouble(stats, "HitchThreshold_TicksPerSecond", s.hitch_threshold, 0.0, 1000.0, "Stats.", w);
		ReadInt(stats, "LogFileMaxSize_MB", s.stats_log_max_mb, 1, 1024, "Stats.", w);
		ReadInt(stats, "LogFilesKept", s.stats_log_files, 1, 50, "Stats.", w);

		const nlohmann::json& prof = Section(root, "Profiler", w);
		ReadBool(prof, "Enabled", s.profiler, "Profiler.", w);
		ReadInt(prof, "DefaultCapture_Seconds", s.profiler_default_seconds, 5, 3600, "Profiler.", w);
		ReadInt(prof, "MaxCapture_Seconds", s.profiler_max_seconds, 5, 3600, "Profiler.", w);
		ReadBool(prof, "TimeBlueprintEvents", s.profiler_events, "Profiler.", w);
		ReadBool(prof, "TimePluginCallbacks", s.profiler_plugins, "Profiler.", w);
		ReadBool(prof, "TimeReplicationStages", s.profiler_replication, "Profiler.", w);
		ReadBool(prof, "TimeEngineStages", s.profiler_engine, "Profiler.", w);
		ReadInt(prof, "TraceSlowestFrames", s.profiler_worst_frames, 0, 100, "Profiler.", w);
		ReadInt(prof, "TraceMinCall_Microseconds", s.profiler_trace_min_us, 0, 1000000, "Profiler.", w);
		ReadInt(prof, "SummaryRows", s.profiler_summary_top, 1, 200, "Profiler.", w);
		if (s.profiler_default_seconds > s.profiler_max_seconds)
		{
			w.push_back("Profiler.DefaultCapture_Seconds is above MaxCapture_Seconds; using "
				+ std::to_string(s.profiler_max_seconds) + " for both");
			s.profiler_default_seconds = s.profiler_max_seconds;
		}

		// Anything else at the top level is probably a typo.
		static const char* known[] = { "GarbageCollection", "ConsoleVariables", "ConsoleVariables_Reapply_Seconds",
			"Structures", "Replication", "Stats", "Profiler" };
		for (auto it = root.begin(); it != root.end(); ++it)
		{
			if (std::find_if(std::begin(known), std::end(known), [&](const char* k) { return it.key() == k; }) == std::end(known))
				w.push_back("unknown setting '" + it.key() + "' is ignored");
		}

		return s;
	}

	// ------------------------------------------------------------------------------------------
	// Work done every Nth frame
	// ------------------------------------------------------------------------------------------

	// Lets one call in every `interval` through. A call that must run anyway restarts the count. When
	// one is due but the moment is bad, it can be postponed, up to max_postpone calls. So there are
	// never more than interval - 1 + max_postpone calls in a row held back.
	class EveryNth
	{
	public:
		void SetInterval(int interval)
		{
			interval_ = (std::max)(interval, 1);
			held_ = interval_;   // the next call is due
			waited_ = 0;
		}

		void SetMaxPostpone(int calls) { max_postpone_ = (std::max)(calls, 0); }

		bool ShouldRun(bool must_run, bool bad_moment = false)
		{
			++calls_;
			const bool due = held_ + 1 >= interval_;
			const bool postpone = due && bad_moment && waited_ < max_postpone_;
			if (!must_run && (!due || postpone))
			{
				++held_;
				++held_total_;
				if (postpone)
				{
					++waited_;
					++postponed_total_;
				}
				return false;
			}
			held_ = 0;
			waited_ = 0;
			return true;
		}

		int Interval() const { return interval_; }
		std::uint64_t Calls() const { return calls_; }
		std::uint64_t Held() const { return held_total_; }             // postponed ones included
		std::uint64_t Postponed() const { return postponed_total_; }

	private:
		int interval_ = 1;
		int held_ = 0;
		int max_postpone_ = 0;
		int waited_ = 0;
		std::uint64_t calls_ = 0;
		std::uint64_t held_total_ = 0;
		std::uint64_t postponed_total_ = 0;
	};

	// One EveryNth per replication grid, plus the rules for garbage collections: a grid's calls run while
	// objects are still being destroyed, and so does its first call after that and after any collection.
	// DelayCollection lets a held back call run before a collection starts.
	//
	// A grid is known by its address. The engine gives another one the same address only after a
	// collection has freed the first, so its first call runs like any other first call after a
	// collection. (If something replaced a grid in place, the new one would go on with the old count.)
	class GridGates
	{
	public:
		// A grid not seen for this many frames is forgotten. The first call of a new or forgotten one runs.
		static constexpr std::uint64_t kForgetFrames = 300;
		static constexpr std::uint64_t kDelayApartFrames = 10;

		void SetInterval(int interval)
		{
			interval_ = (std::max)(interval, 1);
			for (auto& entry : grids_)
				entry.second.gate.SetInterval(interval_);
		}

		void SetMaxPostpone(int calls)
		{
			max_postpone_ = (std::max)(calls, 0);
			for (auto& entry : grids_)
				entry.second.gate.SetMaxPostpone(max_postpone_);
		}

		// `grid` only tells the grids apart and is never read through. `collection` is the frame of the
		// last collection. If that is the frame of the grid's last call, the collection may have come
		// before or after that call, so it counts as after.
		bool ShouldRun(const void* grid, std::uint64_t frame, std::uint64_t collection, bool purging, bool must_run, bool bad_moment)
		{
			auto found = grids_.find(grid);
			if (found != grids_.end() && frame - found->second.frame > kForgetFrames)
			{
				grids_.erase(found);
				found = grids_.end();
			}
			const bool first = found == grids_.end();
			if (first)
			{
				ForgetOld(frame);
				Grid fresh;
				fresh.gate.SetInterval(interval_);
				fresh.gate.SetMaxPostpone(max_postpone_);
				found = grids_.emplace(grid, fresh).first;
			}

			Grid& state = found->second;
			const bool collected = purging || state.purging || state.wanted || (!first && collection >= state.frame);
			state.frame = frame;
			state.purging = purging;

			const std::uint64_t postponed = state.gate.Postponed();
			const bool run = state.gate.ShouldRun(must_run || first || collected, bad_moment);
			state.held = !run;
			state.wanted = false;
			++calls_;
			held_total_ += run ? 0 : 1;
			postponed_total_ += state.gate.Postponed() - postponed;
			collected_total_ += collected ? 1 : 0;
			return run;
		}

		// Call when a collection is about to start. true = put it off to the next frame: a grid's latest
		// call was held back, and its next one will now run. Never true twice within kDelayApartFrames, so
		// the engine's next try goes ahead whether or not that call comes. A grid that wasn't called in this
		// frame or the last one is left out: the engine isn't updating it either (nobody is connected).
		bool DelayCollection(std::uint64_t frame)
		{
			if (delayed_ && frame - delayed_frame_ < kDelayApartFrames)
				return false;
			bool wanted = false;
			for (auto& entry : grids_)
			{
				Grid& state = entry.second;
				if (!state.held || frame - state.frame > 1)
					continue;
				state.wanted = true;
				wanted = true;
			}
			if (wanted)
			{
				delayed_ = true;
				delayed_frame_ = frame;
				++delays_total_;
			}
			return wanted;
		}

		int Interval() const { return interval_; }
		std::size_t Grids() const { return grids_.size(); }
		std::uint64_t Calls() const { return calls_; }
		std::uint64_t Held() const { return held_total_; }             // postponed ones included
		std::uint64_t Postponed() const { return postponed_total_; }
		std::uint64_t Collected() const { return collected_total_; }   // run because of a collection
		std::uint64_t Delays() const { return delays_total_; }         // collections put off by a frame

	private:
		struct Grid
		{
			EveryNth gate;
			std::uint64_t frame = 0;   // of its last call
			bool purging = false;      // objects were still being destroyed at its last call
			bool held = false;         // its last call was held back
			bool wanted = false;       // a collection is waiting for its next call
		};

		void ForgetOld(std::uint64_t frame)
		{
			for (auto it = grids_.begin(); it != grids_.end();)
				it = frame - it->second.frame > kForgetFrames ? grids_.erase(it) : std::next(it);
		}

		std::unordered_map<const void*, Grid> grids_;
		int interval_ = 1;
		int max_postpone_ = 0;
		std::uint64_t calls_ = 0;
		std::uint64_t held_total_ = 0;
		std::uint64_t postponed_total_ = 0;
		std::uint64_t collected_total_ = 0;
		std::uint64_t delays_total_ = 0;
		std::uint64_t delayed_frame_ = 0;
		bool delayed_ = false;
	};

	// Tells whether a frame is running long, from how far into the frame the same point is reached
	// each time. "Long" is relative to the recent average, so it needs no setting and keeps its meaning
	// as the server gets busier.
	class FrameLoad
	{
	public:
		static constexpr double kLongFactor = 1.35;   // times the average, and
		static constexpr double kLongExtraMs = 5.0;   // at least this much over it

		// `ms`: time since the frame's work started. Negative or not a number = unknown, never long.
		bool IsLong(double ms)
		{
			if (!(ms >= 0.0))
				return false;
			if (average_ < 0.0)
			{
				average_ = ms;
				return false;
			}
			const bool is_long = ms > average_ * kLongFactor && ms > average_ + kLongExtraMs;
			// One freeze must not move the average much, or the frames after it would all look short.
			const double limit = average_ * 2.0 + kLongExtraMs;
			average_ += ((std::min)(ms, limit) - average_) / 64.0;
			return is_long;
		}

		double Average() const { return average_; }

	private:
		double average_ = -1.0;
	};

	// ------------------------------------------------------------------------------------------
	// Memory release
	// ------------------------------------------------------------------------------------------

	// A release for memory pressure is due when private memory is over the limit and the last
	// release (of any kind; -1 = none yet) is at least the cooldown ago. Times are in seconds.
	inline bool MemoryReleaseDue(double private_mb, int limit_mb, long long now, long long last_release, int cooldown_minutes)
	{
		if (limit_mb <= 0 || private_mb < 0.0 || private_mb <= static_cast<double>(limit_mb))
			return false;
		return last_release < 0 || now - last_release >= static_cast<long long>(cooldown_minutes) * 60;
	}

	inline std::string FormatSignedMb(double mb)
	{
		const long long rounded = std::llround(mb);
		return (rounded > 0 ? "+" : "") + std::to_string(rounded) + " MB";
	}

	// "Memory release (after boot): private 22100 MB before, 10300 MB 2 min later (-11800 MB)"
	inline std::string FormatRelease(const std::string& reason, double before_mb, double after_mb, int seconds_later)
	{
		std::string out = "Memory release (" + reason + "): private ";
		if (before_mb < 0 || after_mb < 0)
			return out + "memory unavailable";
		const std::string later = seconds_later % 60 == 0 ? std::to_string(seconds_later / 60) + " min" : std::to_string(seconds_later) + " s";
		out += FormatNumber(std::round(before_mb)) + " MB before, " + FormatNumber(std::round(after_mb)) + " MB " + later + " later ("
			+ FormatSignedMb(after_mb - before_mb) + ")";
		return out;
	}

	// "Memory trim: private 22100 -> 10300 MB (-11800 MB), working set 22000 -> 10200 MB (-11800 MB)"
	inline std::string FormatTrim(double private_before, double private_after, double ws_before, double ws_after)
	{
		if (private_before < 0 || private_after < 0 || ws_before < 0 || ws_after < 0)
			return "Memory trim: done (memory figures unavailable)";
		return "Memory trim: private " + FormatNumber(std::round(private_before)) + " -> " + FormatNumber(std::round(private_after))
			+ " MB (" + FormatSignedMb(private_after - private_before) + "), working set " + FormatNumber(std::round(ws_before))
			+ " -> " + FormatNumber(std::round(ws_after)) + " MB (" + FormatSignedMb(ws_after - ws_before) + ")";
	}

	// True when a structure's class path contains one of the exclusion entries (case-insensitive).
	inline bool IsExcluded(const std::string& class_path, const std::vector<std::string>& exclude)
	{
		return std::any_of(exclude.begin(), exclude.end(),
			[&](const std::string& part) { return ContainsNoCase(class_path, part); });
	}

	// True when the structure pass would treat every structure the same with both settings. If not, what
	// the old settings lowered has to be put back before the new ones apply.
	inline bool SameStructureRules(const Settings& a, const Settings& b)
	{
		return a.structures == b.structures && a.structure_net_frequency == b.structure_net_frequency
			&& a.structure_min_net_frequency == b.structure_min_net_frequency && a.structure_exclude == b.structure_exclude;
	}

	// The structure pass only ever lowers: a structure already at or below the target is left alone.
	inline bool NeedsLowering(double current, double target)
	{
		return current > target + 1e-6;
	}

	// ------------------------------------------------------------------------------------------
	// Tick rate
	// ------------------------------------------------------------------------------------------

	// Server ticks per second, sampled once per second from the engine's frame counter.
	class TickWindow
	{
	public:
		void Add(double ticks_per_second)
		{
			if (!std::isfinite(ticks_per_second) || ticks_per_second < 0.0)
				return;
			min_ = (std::min)(min_, ticks_per_second);
			max_ = (std::max)(max_, ticks_per_second);
			sum_ += ticks_per_second;
			++count_;
		}

		void Reset() { *this = TickWindow{}; }

		int Count() const { return count_; }
		double Min() const { return count_ > 0 ? min_ : 0.0; }
		double Max() const { return count_ > 0 ? max_ : 0.0; }
		double Average() const { return count_ > 0 ? sum_ / count_ : 0.0; }

	private:
		double min_ = (std::numeric_limits<double>::max)();
		double max_ = 0.0;
		double sum_ = 0.0;
		int count_ = 0;
	};

	// Frames between two samples divided by the real time between them.
	inline double TicksPerSecond(unsigned long long frames_before, unsigned long long frames_after, double seconds)
	{
		if (seconds <= 0.0 || frames_after < frames_before)
			return -1.0;
		return static_cast<double>(frames_after - frames_before) / seconds;
	}

	// A stall: the server ran fewer than `threshold` frames per second over a sample. Samples are
	// taken once per game second, so a freeze shows up as one long sample (e.g. 16 frames in 7.3 s)
	// rather than several short ones. Returns the log text, or nothing when the sample is normal.
	inline std::optional<std::string> DescribeHitch(unsigned long long frames, double seconds, double threshold)
	{
		if (threshold <= 0.0 || seconds <= 0.0)
			return std::nullopt;
		const double rate = static_cast<double>(frames) / seconds;
		if (rate >= threshold)
			return std::nullopt;
		char buffer[160];
		std::snprintf(buffer, sizeof(buffer), "Hitch: %llu frames in %.1f s (%.1f per second), ending now", frames, seconds, rate);
		return std::string(buffer);
	}

	// ------------------------------------------------------------------------------------------
	// Network
	// ------------------------------------------------------------------------------------------

	// One player connection as the engine reports it (its rates cover the engine's last one-second
	// stat period). A field the server build doesn't have stays empty.
	struct ConnectionSample
	{
		std::optional<double> ping_seconds;
		std::optional<long long> in_bytes;      // per second
		std::optional<long long> out_bytes;     // per second
		std::optional<long long> in_packets;    // per second
		std::optional<long long> out_packets;   // per second
		std::optional<long long> in_lost;       // packets lost in the last period
		std::optional<long long> out_lost;
		std::optional<long long> queued_bits;   // above 0: the connection has more to send than its rate allows
	};

	struct NetStats
	{
		int samples = 0;            // seconds sampled
		int connections = -1;       // at the last sample
		double out_kbps_avg = -1.0; // all connections together, KB/s
		double out_kbps_peak = -1.0;
		double in_kbps_avg = -1.0;
		double in_kbps_peak = -1.0;
		double ping_ms_avg = -1.0;
		double ping_ms_max = -1.0;
		double out_loss_pct = -1.0;
		double in_loss_pct = -1.0;
		double saturated_pct = -1.0; // share of connection-seconds that were bandwidth-limited
	};

	// Server-wide network figures, sampled once per second over a window.
	class NetWindow
	{
	public:
		void Add(const std::vector<ConnectionSample>& connections)
		{
			++samples_;
			connections_ = static_cast<int>(connections.size());

			long long out_total = 0;
			long long in_total = 0;
			bool have_out = false;
			bool have_in = false;
			for (const ConnectionSample& c : connections)
			{
				if (c.out_bytes) { out_total += (std::max)(0LL, *c.out_bytes); have_out = true; }
				if (c.in_bytes) { in_total += (std::max)(0LL, *c.in_bytes); have_in = true; }
				if (c.ping_seconds && *c.ping_seconds >= 0.0)
				{
					ping_sum_ += *c.ping_seconds;
					ping_max_ = (std::max)(ping_max_, *c.ping_seconds);
					++ping_count_;
				}
				if (c.out_packets && c.out_lost)
				{
					out_packets_ += (std::max)(0LL, *c.out_packets);
					out_lost_ += (std::max)(0LL, *c.out_lost);
					have_out_loss_ = true;
				}
				if (c.in_packets && c.in_lost)
				{
					in_packets_ += (std::max)(0LL, *c.in_packets);
					in_lost_ += (std::max)(0LL, *c.in_lost);
					have_in_loss_ = true;
				}
				if (c.queued_bits)
				{
					++queued_samples_;
					if (*c.queued_bits > 0)
						++saturated_samples_;
				}
			}
			// A second with no players counts as 0 traffic, once the build is known to report it.
			have_out_ = have_out_ || have_out;
			have_in_ = have_in_ || have_in;
			out_sum_ += static_cast<double>(out_total);
			in_sum_ += static_cast<double>(in_total);
			out_peak_ = (std::max)(out_peak_, static_cast<double>(out_total));
			in_peak_ = (std::max)(in_peak_, static_cast<double>(in_total));
		}

		void Reset() { *this = NetWindow{}; }

		int Samples() const { return samples_; }

		NetStats Summary() const
		{
			NetStats s;
			s.samples = samples_;
			if (samples_ == 0)
				return s;
			s.connections = connections_;
			if (have_out_)
			{
				s.out_kbps_avg = out_sum_ / samples_ / 1024.0;
				s.out_kbps_peak = out_peak_ / 1024.0;
			}
			if (have_in_)
			{
				s.in_kbps_avg = in_sum_ / samples_ / 1024.0;
				s.in_kbps_peak = in_peak_ / 1024.0;
			}
			if (ping_count_ > 0)
			{
				s.ping_ms_avg = ping_sum_ / ping_count_ * 1000.0;
				s.ping_ms_max = ping_max_ * 1000.0;
			}
			if (have_out_loss_)
				s.out_loss_pct = LossPercent(out_lost_, out_packets_);
			if (have_in_loss_)
				s.in_loss_pct = LossPercent(in_lost_, in_packets_);
			if (queued_samples_ > 0)
				s.saturated_pct = 100.0 * static_cast<double>(saturated_samples_) / static_cast<double>(queued_samples_);
			return s;
		}

	private:
		// Lost packets as a share of packets sent (or received) plus lost.
		static double LossPercent(long long lost, long long packets)
		{
			const long long total = lost + packets;
			return total > 0 ? 100.0 * static_cast<double>(lost) / static_cast<double>(total) : 0.0;
		}

		int samples_ = 0;
		int connections_ = 0;
		bool have_out_ = false;
		bool have_in_ = false;
		double out_sum_ = 0.0;
		double in_sum_ = 0.0;
		double out_peak_ = 0.0;
		double in_peak_ = 0.0;
		double ping_sum_ = 0.0;
		double ping_max_ = 0.0;
		long long ping_count_ = 0;
		bool have_out_loss_ = false;
		bool have_in_loss_ = false;
		long long out_packets_ = 0;
		long long out_lost_ = 0;
		long long in_packets_ = 0;
		long long in_lost_ = 0;
		long long queued_samples_ = 0;
		long long saturated_samples_ = 0;
	};

	// ------------------------------------------------------------------------------------------
	// Stats report
	// ------------------------------------------------------------------------------------------

	struct Snapshot
	{
		long long uptime_seconds = 0;
		int players = -1;

		// Tick rate over the current window
		int tick_samples = 0;
		int hitches = 0;   // samples below the hitch threshold in the window
		double tick_avg = 0.0;
		double tick_min = 0.0;
		double tick_max = 0.0;

		// UObjects: live objects, array slots in use, array capacity, objects outside GC
		long long uobjects = -1;
		long long uobject_slots = -1;
		long long uobject_capacity = -1;
		long long objects_outside_gc = -1;

		long long dinos = -1;
		long long structures = -1;

		// Process / machine memory in MB
		double working_set_mb = -1.0;
		double peak_working_set_mb = -1.0;
		double private_mb = -1.0;
		double system_available_mb = -1.0;
		double system_total_mb = -1.0;

		long long forced_gcs = 0;
		long long seconds_since_forced_gc = -1;   // -1 = none yet

		bool network = false;   // network figures were collected
		NetStats net;

		std::vector<std::pair<std::string, std::string>> cvars;   // name, current engine value ("?" = unknown)
	};

	inline std::string FormatDuration(long long seconds)
	{
		if (seconds < 0)
			return "never";
		const long long d = seconds / 86400;
		const long long h = (seconds % 86400) / 3600;
		const long long m = (seconds % 3600) / 60;
		const long long s = seconds % 60;
		char buffer[64];
		if (d > 0)
			std::snprintf(buffer, sizeof(buffer), "%lldd %lldh %lldm", d, h, m);
		else if (h > 0)
			std::snprintf(buffer, sizeof(buffer), "%lldh %lldm", h, m);
		else if (m > 0)
			std::snprintf(buffer, sizeof(buffer), "%lldm %llds", m, s);
		else
			std::snprintf(buffer, sizeof(buffer), "%llds", s);
		return buffer;
	}

	namespace Detail
	{
		inline std::string Count(long long value) { return value < 0 ? "?" : std::to_string(value); }
		inline std::string Mb(double value) { return value < 0 ? "?" : FormatNumber(std::round(value)) + " MB"; }
		inline std::string Tick(double value)
		{
			char buffer[32];
			std::snprintf(buffer, sizeof(buffer), "%.1f", value);
			return buffer;
		}
		// Rounded whole number, "?" when unknown (negative).
		inline std::string Num(double value) { return value < 0 ? "?" : FormatNumber(std::round(value)); }
		// One decimal, "?" when unknown.
		inline std::string Pct(double value) { return value < 0 ? "?" : Tick(value); }
	}

	// One line describing the network window, for the Stats command.
	inline std::string FormatNetText(const NetStats& n)
	{
		using namespace Detail;
		if (n.samples == 0)
			return "Network: no samples yet";
		return "Network (last " + std::to_string(n.samples) + "s): " + Count(n.connections) + " connections, out avg "
			+ Num(n.out_kbps_avg) + " KB/s (peak " + Num(n.out_kbps_peak) + "), in avg " + Num(n.in_kbps_avg) + " KB/s (peak "
			+ Num(n.in_kbps_peak) + "), ping avg " + Num(n.ping_ms_avg) + " ms (max " + Num(n.ping_ms_max) + "), loss out "
			+ Pct(n.out_loss_pct) + "% / in " + Pct(n.in_loss_pct) + "%, bandwidth-limited " + Pct(n.saturated_pct) + "% of the time";
	}

	// Multi-line text for the Stats command.
	inline std::string FormatStatsText(const Snapshot& s, bool show_cvars)
	{
		using namespace Detail;
		std::string out;
		out += "Uptime " + FormatDuration(s.uptime_seconds) + ", players " + Count(s.players) + "\n";
		if (s.tick_samples > 0)
			out += "Tick rate (last " + std::to_string(s.tick_samples) + "s): avg " + Tick(s.tick_avg) + ", min "
				+ Tick(s.tick_min) + ", max " + Tick(s.tick_max) + ", hitches " + std::to_string(s.hitches) + "\n";
		else
			out += "Tick rate: no samples yet\n";
		out += "UObjects: " + Count(s.uobjects) + " live, " + Count(s.uobject_slots) + " slots used of "
			+ Count(s.uobject_capacity) + ", " + Count(s.objects_outside_gc) + " outside GC\n";
		if (s.dinos >= 0 || s.structures >= 0)
			out += "Dinos " + Count(s.dinos) + ", structures " + Count(s.structures) + "\n";
		out += "Memory: working set " + Mb(s.working_set_mb) + " (peak " + Mb(s.peak_working_set_mb) + "), private "
			+ Mb(s.private_mb) + "; machine " + Mb(s.system_available_mb) + " free of " + Mb(s.system_total_mb) + "\n";
		if (s.network)
			out += FormatNetText(s.net) + "\n";
		out += "Forced GCs: " + std::to_string(s.forced_gcs) + ", last " + (s.seconds_since_forced_gc < 0
			? std::string("never") : FormatDuration(s.seconds_since_forced_gc) + " ago") + "\n";
		if (show_cvars)
		{
			for (const auto& [name, value] : s.cvars)
				out += name + " = " + value + "\n";
		}
		if (!out.empty() && out.back() == '\n')
			out.pop_back();
		return out;
	}

	// One line for the stats log.
	inline std::string FormatStatsLine(const Snapshot& s)
	{
		using namespace Detail;
		std::string out = "players=" + Count(s.players);
		out += " tick_avg=" + Tick(s.tick_avg) + " tick_min=" + Tick(s.tick_min) + " tick_max=" + Tick(s.tick_max);
		out += " hitches=" + std::to_string(s.hitches);
		out += " uobjects=" + Count(s.uobjects) + " uobject_slots=" + Count(s.uobject_slots);
		if (s.dinos >= 0) out += " dinos=" + Count(s.dinos);
		if (s.structures >= 0) out += " structures=" + Count(s.structures);
		out += " ws_mb=" + (s.working_set_mb < 0 ? std::string("?") : FormatNumber(std::round(s.working_set_mb)));
		out += " private_mb=" + (s.private_mb < 0 ? std::string("?") : FormatNumber(std::round(s.private_mb)));
		out += " machine_free_mb=" + (s.system_available_mb < 0 ? std::string("?") : FormatNumber(std::round(s.system_available_mb)));
		if (s.network)
		{
			out += " connections=" + Count(s.net.connections);
			out += " out_kbps_avg=" + Num(s.net.out_kbps_avg) + " out_kbps_peak=" + Num(s.net.out_kbps_peak);
			out += " in_kbps_avg=" + Num(s.net.in_kbps_avg) + " in_kbps_peak=" + Num(s.net.in_kbps_peak);
			out += " ping_ms_avg=" + Num(s.net.ping_ms_avg) + " ping_ms_max=" + Num(s.net.ping_ms_max);
			out += " out_loss_pct=" + Pct(s.net.out_loss_pct) + " in_loss_pct=" + Pct(s.net.in_loss_pct);
			out += " saturated_pct=" + Pct(s.net.saturated_pct);
		}
		out += " forced_gcs=" + std::to_string(s.forced_gcs);
		return out;
	}

	// JSON for the Stats command with the "json" argument (for scripts and monitoring tools).
	inline nlohmann::json StatsJson(const Snapshot& s)
	{
		auto number_or_null = [](double value) -> nlohmann::json { return value < 0 ? nlohmann::json() : nlohmann::json(std::round(value)); };
		auto count_or_null = [](long long value) -> nlohmann::json { return value < 0 ? nlohmann::json() : nlohmann::json(value); };

		auto value_or_null = [](double value) -> nlohmann::json { return value < 0 ? nlohmann::json() : nlohmann::json(value); };

		nlohmann::json cvars = nlohmann::json::object();
		for (const auto& [name, value] : s.cvars)
			cvars[name] = value;

		return {
			{ "uptime_seconds", s.uptime_seconds },
			{ "players", count_or_null(s.players) },
			{ "tick", { { "samples", s.tick_samples }, { "avg", s.tick_avg }, { "min", s.tick_min }, { "max", s.tick_max },
				{ "hitches", s.hitches } } },
			{ "uobjects", { { "live", count_or_null(s.uobjects) }, { "slots_used", count_or_null(s.uobject_slots) },
				{ "capacity", count_or_null(s.uobject_capacity) }, { "outside_gc", count_or_null(s.objects_outside_gc) } } },
			{ "dinos", count_or_null(s.dinos) },
			{ "structures", count_or_null(s.structures) },
			{ "memory_mb", { { "working_set", number_or_null(s.working_set_mb) }, { "peak_working_set", number_or_null(s.peak_working_set_mb) },
				{ "private", number_or_null(s.private_mb) }, { "machine_available", number_or_null(s.system_available_mb) },
				{ "machine_total", number_or_null(s.system_total_mb) } } },
			{ "forced_gcs", s.forced_gcs },
			{ "seconds_since_forced_gc", count_or_null(s.seconds_since_forced_gc) },
			{ "cvars", cvars },
			{ "network", !s.network ? nlohmann::json() : nlohmann::json{
				{ "samples", s.net.samples }, { "connections", count_or_null(s.net.connections) },
				{ "out_kbps_avg", value_or_null(s.net.out_kbps_avg) }, { "out_kbps_peak", value_or_null(s.net.out_kbps_peak) },
				{ "in_kbps_avg", value_or_null(s.net.in_kbps_avg) }, { "in_kbps_peak", value_or_null(s.net.in_kbps_peak) },
				{ "ping_ms_avg", value_or_null(s.net.ping_ms_avg) }, { "ping_ms_max", value_or_null(s.net.ping_ms_max) },
				{ "out_loss_pct", value_or_null(s.net.out_loss_pct) }, { "in_loss_pct", value_or_null(s.net.in_loss_pct) },
				{ "saturated_pct", value_or_null(s.net.saturated_pct) } } },
		};
	}
} // namespace Perf
