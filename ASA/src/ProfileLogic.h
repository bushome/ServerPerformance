#pragma once

// Pure logic for the ServerPerformance game-thread profiler: per-class and per-function timing with
// inclusive and exclusive time, the slowest frames with every timed call in them, and the reports
// (summary text, CSV, and a Chrome trace that opens in https://ui.perfetto.dev).
//
// Like PerfLogic.h this header has no dependency on the game or on server API game types, so it is
// unit-tested on any machine and shared unchanged by the ASA and ASE builds. The game side
// (Profiler.h) only passes in opaque keys (the address of a class or function), timestamps in CPU
// ticks, and names. See tests/logic_tests.cpp.
//
// Everything here runs on the game thread only; nothing is locked.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "json.hpp"

namespace Prof
{
	using Ticks = std::uint64_t;

	// What a timed call is. Each kind is one hook on the game side.
	enum class Kind : std::uint8_t
	{
		ActorTick,        // an actor's tick function, keyed by the actor's class
		ComponentTick,    // a component's tick function, keyed by the component's class
		Event,            // UObject::ProcessEvent: Blueprint events, RPCs, keyed by the function
		Replication,      // sending actor updates to the connected players
		GarbageCollect,   // a garbage collection (reachability analysis)
		GarbagePurge,     // destroying what a collection found, spread over frames
		Navigation,       // the navigation system's tick
		Tickables,        // FTickableGameObject: subsystems and other non-actor tickers
		PluginTick,       // a plugin's every-frame callback, keyed by the callback
		PluginTimer,      // a plugin's one-second callback, keyed by the callback
		RepConnection,    // replication graph: getting a player's connection ready
		RepGrid,          // replication graph: updating the position of every actor in a grid, keyed by the grid's class
		RepGather,        // replication graph: collecting the actors around a player, keyed by the node's class
		RepSort,          // replication graph: distance, frequency and priority of what was collected, per player
		RepSend,          // replication graph: going through the sorted actors, per player
		RepPreUpdate,     // an actor's own preparation for its update, keyed by the actor's class
		RepActor,         // sending one actor to one player, keyed by the actor's class
		TickGroup,        // running one of the engine's tick groups, keyed by the group
		EngineStage,      // another part of the engine's frame, keyed by its name
		DeferredTick,     // a creature's AI, ticked by the world settings actor, keyed by the creature's class
		FrameWait,        // waiting for the next frame to be due: not work
		Count
	};

	inline const char* KindName(Kind kind)
	{
		switch (kind)
		{
		case Kind::ActorTick: return "ActorTick";
		case Kind::ComponentTick: return "ComponentTick";
		case Kind::Event: return "Event";
		case Kind::Replication: return "Replication";
		case Kind::GarbageCollect: return "GarbageCollect";
		case Kind::GarbagePurge: return "GarbagePurge";
		case Kind::Navigation: return "Navigation";
		case Kind::Tickables: return "Tickables";
		case Kind::PluginTick: return "PluginTick";
		case Kind::PluginTimer: return "PluginTimer";
		case Kind::RepConnection: return "RepConnection";
		case Kind::RepGrid: return "RepGrid";
		case Kind::RepGather: return "RepGather";
		case Kind::RepSort: return "RepSort";
		case Kind::RepSend: return "RepSend";
		case Kind::RepPreUpdate: return "RepPreUpdate";
		case Kind::RepActor: return "RepActor";
		case Kind::TickGroup: return "TickGroup";
		case Kind::EngineStage: return "EngineStage";
		case Kind::DeferredTick: return "DeferredTick";
		case Kind::FrameWait: return "FrameWait";
		default: return "?";
		}
	}

	// Calls the engine makes one after the other in every frame. The time between two of them that no
	// timed call accounts for is reported by where it sits (Gap).
	inline bool IsFrameStage(Kind kind)
	{
		return kind == Kind::TickGroup || kind == Kind::EngineStage || kind == Kind::FrameWait
			|| kind == Kind::Navigation || kind == Kind::Tickables;
	}

	struct Options
	{
		int worst_frames = 10;              // frames kept with every call in them, for the trace
		Ticks min_trace_event_ticks = 0;    // calls shorter than this are left out of the trace
		std::size_t max_events_per_frame = 20000;
	};

	struct Stat
	{
		std::uint64_t calls = 0;
		Ticks inclusive = 0;   // the call and everything it called
		Ticks exclusive = 0;   // the call minus the timed calls inside it
		Ticks longest = 0;     // longest single call, inclusive
	};

	struct Entry
	{
		Kind kind = Kind::Count;
		const void* key = nullptr;
		std::string name;
		std::string plugin;   // the plugin it belongs to; empty for anything but plugin callbacks
		Stat stat;
	};

	// How many actors replication handled. The grids are counted on every pass; what is in them, by
	// class, only once per capture, because looking at every actor takes several ms.
	struct ReplicationCounts
	{
		struct ClassCount
		{
			std::string name;
			std::uint64_t actors = 0;
		};

		struct Grid
		{
			std::uint64_t walked = 0;   // actors walked, over all passes
			bool classes_counted = false;
		};

		bool stages_timed = false;       // the capture hooked the stages
		bool has_driver = false;         // the server replicates through a replication graph
		std::uint64_t sorted = 0;        // actors left to send after sorting, over all players and passes
		std::unordered_map<const void*, Grid> grids;          // by the grid's class, like the RepGrid entries
		std::unordered_map<const void*, ClassCount> classes;  // actors in all grids together

		// Classes in the grids, most common first.
		std::vector<const ClassCount*> MostCommon() const
		{
			std::vector<const ClassCount*> order;
			order.reserve(classes.size());
			for (const auto& item : classes)
				order.push_back(&item.second);
			std::sort(order.begin(), order.end(), [](const ClassCount* a, const ClassCount* b)
				{
					return a->actors != b->actors ? a->actors > b->actors : a->name < b->name;
				});
			return order;
		}
	};

	// Time between two frame stages that no timed call accounts for.
	struct Gap
	{
		std::uint32_t after = 0;    // entry of the stage before it
		std::uint32_t before = 0;   // entry of the stage that follows
		std::uint64_t count = 0;
		Ticks total = 0;
		Ticks longest = 0;
		std::uint64_t longest_frame = 0;
	};

	struct TraceEvent
	{
		std::uint32_t entry = 0;
		std::uint16_t depth = 0;
		Ticks start = 0;      // ticks since the capture started
		Ticks duration = 0;
	};

	struct FrameRecord
	{
		std::uint64_t number = 0;   // the engine's frame counter
		Ticks start = 0;            // since the capture started: the first timed call of the frame
		Ticks interval = 0;         // to the first timed call of the next frame
		Ticks covered = 0;          // time inside timed calls at the outermost level
		Ticks thread_cycles = 0;    // game-thread CPU cycles during the frame (0 = not measured)
		std::vector<TraceEvent> events;
		bool events_truncated = false;
	};

	// Collects one capture. Use: Index() for the key (and SetName() if it was new), Push() when a
	// timed call starts, Pop() when it ends. BeginFrame() whenever the engine's frame counter moved.
	class Recorder
	{
	public:
		static constexpr std::size_t kMaxDepth = 128;

		explicit Recorder(Options options, Ticks capture_start)
			: options_(options), capture_start_(capture_start)
		{
			entries_.reserve(4096);
			index_.reserve(8192);
			current_.events.reserve(1024);
		}

		// Index of the entry for this kind and key; `created` tells whether it is new (and needs a name).
		std::uint32_t Index(Kind kind, const void* key, bool& created)
		{
			const KeyType k{ key, kind };
			const auto it = index_.find(k);
			if (it != index_.end())
			{
				created = false;
				return it->second;
			}
			created = true;
			const auto index = static_cast<std::uint32_t>(entries_.size());
			Entry entry;
			entry.kind = kind;
			entry.key = key;
			entry.name = KindName(kind);
			entries_.push_back(std::move(entry));
			index_.emplace(k, index);
			return index;
		}

		void SetName(std::uint32_t index, std::string name)
		{
			if (index < entries_.size() && !name.empty())
				entries_[index].name = std::move(name);
		}

		void SetPlugin(std::uint32_t index, std::string plugin)
		{
			if (index < entries_.size())
				entries_[index].plugin = std::move(plugin);
		}

		std::uint64_t CurrentFrame() const { return current_.number; }
		bool HasFrame() const { return have_frame_; }

		// The engine's frame counter changed. `now` is the time of the first timed call in the new frame.
		void BeginFrame(std::uint64_t number, Ticks now, Ticks thread_cycles_total)
		{
			const Ticks t = Since(now);
			if (have_frame_)
			{
				current_.interval = t > current_.start ? t - current_.start : 0;
				current_.thread_cycles = (thread_cycles_total >= frame_cycles_start_ && frame_cycles_start_ != 0)
					? thread_cycles_total - frame_cycles_start_ : 0;
				FinishFrame();
			}
			have_frame_ = true;
			current_.number = number;
			current_.start = t;
			current_.interval = 0;
			current_.covered = 0;
			current_.thread_cycles = 0;
			current_.events.clear();
			current_.events_truncated = false;
			frame_cycles_start_ = thread_cycles_total;
		}

		void Push(std::uint32_t entry, Ticks now)
		{
			if (depth_ >= kMaxDepth)
			{
				++overflow_depth_;
				++overflow_calls_;
				return;
			}
			if (depth_ == 0 && IsFrameStage(entries_[entry].kind))
				CloseGap(entry, now);
			stack_[depth_++] = Frame{ entry, now, 0 };
		}

		void Pop(Ticks now)
		{
			if (overflow_depth_ > 0)
			{
				--overflow_depth_;
				return;
			}
			if (depth_ == 0)
				return;
			const Frame frame = stack_[--depth_];
			const Ticks inclusive = now > frame.start ? now - frame.start : 0;
			const Ticks exclusive = inclusive > frame.child ? inclusive - frame.child : 0;

			Stat& stat = entries_[frame.entry].stat;
			++stat.calls;
			stat.inclusive += inclusive;
			stat.exclusive += exclusive;
			stat.longest = (std::max)(stat.longest, inclusive);

			if (depth_ > 0)
				stack_[depth_ - 1].child += inclusive;
			else
			{
				const Kind kind = entries_[frame.entry].kind;
				if (kind != Kind::FrameWait)
				{
					current_.covered += inclusive;
					covered_total_ += inclusive;
				}
				if (IsFrameStage(kind))
				{
					have_stage_ = true;
					stage_ = frame.entry;
					stage_end_ = now;
					timed_since_stage_ = 0;
				}
				else
					timed_since_stage_ += inclusive;
			}

			if (have_frame_ && inclusive >= options_.min_trace_event_ticks)
			{
				if (current_.events.size() < options_.max_events_per_frame)
					current_.events.push_back(TraceEvent{ frame.entry, static_cast<std::uint16_t>(depth_), Since(frame.start), inclusive });
				else
					current_.events_truncated = true;
			}
		}

		// Time the profiler spent on its own work (naming a new class or function) inside the current
		// call: taken out of that call's exclusive time and reported separately.
		void AddOverhead(Ticks ticks)
		{
			overhead_ += ticks;
			if (depth_ > 0)
				stack_[depth_ - 1].child += ticks;
			else
				timed_since_stage_ += ticks;
		}

		// CPU cycles the game thread used while it waited for the next frame.
		void AddWaitCycles(Ticks cycles) { wait_cycles_ += cycles; }
		Ticks WaitCycles() const { return wait_cycles_; }

		// The untimed time between frame stages, largest total first.
		std::vector<Gap> Gaps() const
		{
			std::vector<Gap> order;
			order.reserve(gaps_.size());
			for (const auto& item : gaps_)
				order.push_back(item.second);
			std::sort(order.begin(), order.end(), [](const Gap& a, const Gap& b)
				{
					if (a.total != b.total)
						return a.total > b.total;
					return a.after != b.after ? a.after < b.after : a.before < b.before;
				});
			return order;
		}

		ReplicationCounts& Replication() { return replication_; }
		const ReplicationCounts& Replication() const { return replication_; }

		std::size_t Depth() const { return depth_; }
		const std::vector<Entry>& Entries() const { return entries_; }
		const std::vector<FrameRecord>& WorstFrames() const { return worst_; }
		std::uint64_t FramesFinished() const { return frames_finished_; }
		Ticks IntervalTotal() const { return interval_total_; }
		Ticks LongestInterval() const { return longest_interval_; }
		Ticks CoveredTotal() const { return covered_total_; }
		Ticks CoveredInFinishedFrames() const { return covered_finished_; }
		Ticks CyclesInFinishedFrames() const { return cycles_finished_; }
		Ticks Overhead() const { return overhead_; }
		std::uint64_t OverflowCalls() const { return overflow_calls_; }
		Ticks CaptureStart() const { return capture_start_; }

	private:
		struct Frame
		{
			std::uint32_t entry;
			Ticks start;
			Ticks child;
		};

		struct KeyType
		{
			const void* key;
			Kind kind;
			bool operator==(const KeyType& other) const { return key == other.key && kind == other.kind; }
		};

		struct KeyHash
		{
			std::size_t operator()(const KeyType& k) const noexcept
			{
				auto v = reinterpret_cast<std::uintptr_t>(k.key) ^ (static_cast<std::uintptr_t>(k.kind) << 56);
				v ^= v >> 33;
				v *= 0xff51afd7ed558ccdULL;
				v ^= v >> 33;
				return static_cast<std::size_t>(v);
			}
		};

		Ticks Since(Ticks now) const { return now > capture_start_ ? now - capture_start_ : 0; }

		// A frame stage starts: whatever passed since the last one ended, minus the timed calls in
		// between, was spent outside the timed calls.
		void CloseGap(std::uint32_t entry, Ticks now)
		{
			if (!have_stage_)
				return;
			const Ticks passed = now > stage_end_ ? now - stage_end_ : 0;
			const Ticks untimed = passed > timed_since_stage_ ? passed - timed_since_stage_ : 0;
			Gap& gap = gaps_[(static_cast<std::uint64_t>(stage_) << 32) | entry];
			gap.after = stage_;
			gap.before = entry;
			++gap.count;
			gap.total += untimed;
			if (untimed > gap.longest)
			{
				gap.longest = untimed;
				gap.longest_frame = current_.number;
			}
			have_stage_ = false;
		}

		void FinishFrame()
		{
			++frames_finished_;
			interval_total_ += current_.interval;
			longest_interval_ = (std::max)(longest_interval_, current_.interval);
			covered_finished_ += current_.covered;
			cycles_finished_ += current_.thread_cycles;

			if (options_.worst_frames <= 0)
				return;
			const auto limit = static_cast<std::size_t>(options_.worst_frames);
			if (worst_.size() < limit)
			{
				worst_.push_back(std::move(current_));
				current_ = FrameRecord{};
				current_.events.reserve(1024);
				return;
			}
			const auto smallest = std::min_element(worst_.begin(), worst_.end(),
				[](const FrameRecord& a, const FrameRecord& b) { return a.interval < b.interval; });
			if (current_.interval > smallest->interval)
				std::swap(*smallest, current_);   // the old record's buffer is reused for the next frame
		}

		Options options_;
		ReplicationCounts replication_;
		Ticks capture_start_ = 0;
		std::vector<Entry> entries_;
		std::unordered_map<KeyType, std::uint32_t, KeyHash> index_;
		std::array<Frame, kMaxDepth> stack_{};
		std::size_t depth_ = 0;
		std::size_t overflow_depth_ = 0;
		std::uint64_t overflow_calls_ = 0;

		bool have_frame_ = false;
		FrameRecord current_;
		Ticks frame_cycles_start_ = 0;
		std::vector<FrameRecord> worst_;
		std::uint64_t frames_finished_ = 0;
		Ticks interval_total_ = 0;
		Ticks longest_interval_ = 0;
		Ticks covered_total_ = 0;
		Ticks covered_finished_ = 0;
		Ticks cycles_finished_ = 0;
		Ticks overhead_ = 0;

		bool have_stage_ = false;            // a frame stage ended and the next hasn't started
		std::uint32_t stage_ = 0;
		Ticks stage_end_ = 0;
		Ticks timed_since_stage_ = 0;
		std::unordered_map<std::uint64_t, Gap> gaps_;
		Ticks wait_cycles_ = 0;
	};

	// ------------------------------------------------------------------------------------------
	// Reports
	// ------------------------------------------------------------------------------------------

	struct Report
	{
		double seconds = 0.0;             // capture length
		double ticks_per_ms = 0.0;        // calibration of the tick counter
		double thread_cpu_percent = -1.0; // game-thread CPU over the whole capture; -1 = not measured
		double cycles_per_ms = 0.0;       // calibration of the per-frame thread cycles; 0 = same as ticks
	};

	inline double CyclesPerMs(const Report& report) { return report.cycles_per_ms > 0.0 ? report.cycles_per_ms : report.ticks_per_ms; }

	inline std::string Fixed(double value, int decimals)
	{
		char buffer[64];
		std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
		return buffer;
	}

	inline double Ms(Ticks ticks, double ticks_per_ms) { return ticks_per_ms > 0.0 ? static_cast<double>(ticks) / ticks_per_ms : 0.0; }

	// Entry indices sorted by exclusive time, largest first.
	inline std::vector<std::uint32_t> ByExclusive(const Recorder& recorder)
	{
		const auto& entries = recorder.Entries();
		std::vector<std::uint32_t> order(entries.size());
		for (std::uint32_t i = 0; i < order.size(); ++i)
			order[i] = i;
		std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b)
			{
				if (entries[a].stat.exclusive != entries[b].stat.exclusive)
					return entries[a].stat.exclusive > entries[b].stat.exclusive;
				return a < b;
			});
		return order;
	}

	// "ArkShop" for "D:\\...\\ArkShop.dll": a DLL's file name up to its first dot.
	inline std::string ModuleLabel(const std::string& path)
	{
		const std::size_t slash = path.find_last_of("\\/");
		std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
		name.resize((std::min)(name.find('.'), name.size()));
		return name.empty() ? "(unknown)" : name;
	}

	// One plugin's callbacks added up.
	struct PluginTotal
	{
		std::string plugin;
		Ticks inclusive = 0;   // everything its callbacks did, including engine calls they caused
		Ticks longest = 0;     // longest single callback
	};

	// Every plugin with a callback that ran, largest inclusive time first.
	inline std::vector<PluginTotal> PluginTotals(const Recorder& recorder)
	{
		std::vector<PluginTotal> totals;
		for (const Entry& e : recorder.Entries())
		{
			if (e.plugin.empty() || e.stat.calls == 0)
				continue;
			auto it = std::find_if(totals.begin(), totals.end(), [&](const PluginTotal& t) { return t.plugin == e.plugin; });
			if (it == totals.end())
				it = totals.insert(totals.end(), PluginTotal{ e.plugin, 0, 0 });
			it->inclusive += e.stat.inclusive;
			it->longest = (std::max)(it->longest, e.stat.longest);
		}
		std::stable_sort(totals.begin(), totals.end(),
			[](const PluginTotal& a, const PluginTotal& b) { return a.inclusive > b.inclusive; });
		return totals;
	}

	inline std::string CsvField(const std::string& text)
	{
		if (text.find_first_of(",\"\r\n") == std::string::npos)
			return text;
		std::string out = "\"";
		for (char c : text)
		{
			if (c == '"')
				out += '"';
			out += c;
		}
		return out + "\"";
	}

	// One row per class or function, largest exclusive time first. Per-frame figures are averages
	// over the frames the capture finished.
	inline std::string FormatCsv(const Recorder& recorder, const Report& report)
	{
		const double frames = (std::max)(1.0, static_cast<double>(recorder.FramesFinished()));
		std::string out = "kind,name,calls,calls_per_frame,exclusive_ms,exclusive_ms_per_frame,inclusive_ms,inclusive_ms_per_frame,longest_call_ms\n";
		for (std::uint32_t index : ByExclusive(recorder))
		{
			const Entry& e = recorder.Entries()[index];
			if (e.stat.calls == 0)
				continue;
			out += KindName(e.kind);
			out += ',' + CsvField(e.name);
			out += ',' + std::to_string(e.stat.calls);
			out += ',' + Fixed(static_cast<double>(e.stat.calls) / frames, 2);
			out += ',' + Fixed(Ms(e.stat.exclusive, report.ticks_per_ms), 3);
			out += ',' + Fixed(Ms(e.stat.exclusive, report.ticks_per_ms) / frames, 4);
			out += ',' + Fixed(Ms(e.stat.inclusive, report.ticks_per_ms), 3);
			out += ',' + Fixed(Ms(e.stat.inclusive, report.ticks_per_ms) / frames, 4);
			out += ',' + Fixed(Ms(e.stat.longest, report.ticks_per_ms), 3);
			out += '\n';
		}
		// The classes in the replication grids: one count, no times.
		for (const ReplicationCounts::ClassCount* c : recorder.Replication().MostCommon())
			out += "RepInGrid," + CsvField(c->name) + ',' + std::to_string(c->actors) + ",,,,,,\n";
		return out;
	}

	// Totals by kind, exclusive time.
	inline std::array<Ticks, static_cast<std::size_t>(Kind::Count)> ExclusiveByKind(const Recorder& recorder)
	{
		std::array<Ticks, static_cast<std::size_t>(Kind::Count)> totals{};
		for (const Entry& e : recorder.Entries())
			if (e.kind < Kind::Count)
				totals[static_cast<std::size_t>(e.kind)] += e.stat.exclusive;
		return totals;
	}

	// One kind added up over all its keys.
	inline Stat TotalOfKind(const Recorder& recorder, Kind kind)
	{
		Stat total;
		for (const Entry& e : recorder.Entries())
		{
			if (e.kind != kind)
				continue;
			total.calls += e.stat.calls;
			total.inclusive += e.stat.inclusive;
			total.exclusive += e.stat.exclusive;
			total.longest = (std::max)(total.longest, e.stat.longest);
		}
		return total;
	}

	// "BP_Thing_C" for "/Game/Mods/.../BP_Thing.BP_Thing_C".
	inline std::string ShortName(const std::string& path)
	{
		const std::size_t dot = path.find_last_of("./");
		return dot == std::string::npos ? path : path.substr(dot + 1);
	}

	// The replication part of the summary: time by stage, how many actors each stage handled, and the
	// classes behind them. Empty if the stages weren't timed or nothing replicated.
	inline std::string FormatReplication(const Recorder& recorder, const Report& report, int top)
	{
		const ReplicationCounts& rep = recorder.Replication();
		const Stat all = TotalOfKind(recorder, Kind::Replication);
		const std::uint64_t frames = recorder.FramesFinished();
		if (!rep.stages_timed || all.calls == 0 || frames == 0)
			return {};
		const double tpm = report.ticks_per_ms;
		const double per = 1.0 / static_cast<double>(frames);
		const auto rows = static_cast<std::size_t>((std::max)(top, 0));
		auto line = [&](Ticks ticks, Ticks longest, const std::string& label)
			{
				return "  " + Fixed(Ms(ticks, tpm) * per, 3) + "  " + Fixed(Ms(longest, tpm), 2) + "  " + label + "\n";
			};

		std::string out = "Replication by stage (ms per frame, longest call ms):\n";
		out += line(all.inclusive, all.longest, "all of it");
		const Stat grid = TotalOfKind(recorder, Kind::RepGrid);
		const Stat gather = TotalOfKind(recorder, Kind::RepGather);
		const Stat sort = TotalOfKind(recorder, Kind::RepSort);
		if (grid.calls + gather.calls + sort.calls == 0)
		{
			out += rep.has_driver
				? "  No stage was seen (nobody connected, or the engine no longer calls them separately).\n"
				: "  The server doesn't use a replication graph, so there is no breakdown.\n";
			return out;
		}
		const Stat connection = TotalOfKind(recorder, Kind::RepConnection);
		const Stat send = TotalOfKind(recorder, Kind::RepSend);
		const Stat pre = TotalOfKind(recorder, Kind::RepPreUpdate);
		const Stat actor = TotalOfKind(recorder, Kind::RepActor);

		// Gather nodes call each other and sorting ends by sending, so those two use exclusive time.
		out += line(connection.exclusive, connection.longest, "connections: get each player's connection ready");
		out += line(grid.exclusive, grid.longest, "grid: update the position of every actor in it, near a player or not");
		for (std::uint32_t index : ByExclusive(recorder))
		{
			const Entry& e = recorder.Entries()[index];
			if (e.kind != Kind::RepGrid || e.stat.calls == 0)
				continue;
			const auto it = rep.grids.find(e.key);
			const double walked = it == rep.grids.end() ? 0.0 : static_cast<double>(it->second.walked) / static_cast<double>(e.stat.calls);
			out += line(e.stat.exclusive, e.stat.longest, "  " + ShortName(e.name) + ", " + Fixed(walked, 0) + " actors");
		}
		out += line(gather.exclusive, gather.longest, "gather: collect the actors around each player");
		out += "  " + Fixed(Ms(sort.exclusive, tpm) * per, 3) + "  -  sort: distance, frequency and priority for each player\n";
		out += line(send.inclusive, send.longest, "send: go through the sorted actors for each player");
		out += line(pre.inclusive, pre.longest, "  of which the actors' own preparation");
		out += line(actor.inclusive, actor.longest, "  of which updating the actors");
		out += "  " + Fixed(Ms(all.exclusive, tpm) * per, 3) + "  -  anything else\n";
		out += "Per frame, over all players: " + Fixed(static_cast<double>(rep.sorted) * per, 0) + " actors to send, "
			+ Fixed(static_cast<double>(actor.calls) * per, 0) + " updates made\n";

		const std::vector<const ReplicationCounts::ClassCount*> common = rep.MostCommon();
		if (!common.empty())
		{
			std::uint64_t total = 0;
			for (const ReplicationCounts::ClassCount* c : common)
				total += c->actors;
			out += "Most common in the grids (counted once, " + std::to_string(total) + " actors of " + std::to_string(common.size()) + " classes):\n";
			for (std::size_t i = 0; i < common.size() && i < rows; ++i)
				out += "  " + std::to_string(common[i]->actors) + "  " + common[i]->name + "\n";
		}

		std::size_t shown = 0;
		for (std::uint32_t index : ByExclusive(recorder))
		{
			const Entry& e = recorder.Entries()[index];
			if (e.kind != Kind::RepActor || e.stat.calls == 0)
				continue;
			if (shown >= rows)
				break;
			if (shown++ == 0)
				out += "Most time spent updating (ms per frame, updates per frame, longest ms):\n";
			out += "  " + Fixed(Ms(e.stat.exclusive, tpm) * per, 3) + "  " + Fixed(static_cast<double>(e.stat.calls) * per, 1)
				+ "  " + Fixed(Ms(e.stat.longest, tpm), 2) + "  " + e.name + "\n";
		}
		return out;
	}

	// The engine's frame, stage by stage, and the untimed time between the stages. Empty if the stages
	// weren't timed.
	inline std::string FormatStages(const Recorder& recorder, const Report& report, int top)
	{
		const std::uint64_t frames = recorder.FramesFinished();
		if (frames == 0 || TotalOfKind(recorder, Kind::TickGroup).calls + TotalOfKind(recorder, Kind::EngineStage).calls == 0)
			return {};
		const double tpm = report.ticks_per_ms;
		const double per = 1.0 / static_cast<double>(frames);
		const auto& entries = recorder.Entries();

		std::string out;
		const Stat wait = TotalOfKind(recorder, Kind::FrameWait);
		if (wait.calls > 0)
			out += "Waiting for the next frame: " + Fixed(Ms(wait.inclusive, tpm) * per, 2) + " ms per frame, "
				+ Fixed(Ms(recorder.WaitCycles(), CyclesPerMs(report)) * per, 2) + " ms of it on the CPU\n";

		std::vector<std::uint32_t> stages;
		for (std::uint32_t i = 0; i < entries.size(); ++i)
			if (IsFrameStage(entries[i].kind) && entries[i].kind != Kind::FrameWait && entries[i].stat.calls > 0)
				stages.push_back(i);
		std::stable_sort(stages.begin(), stages.end(), [&](std::uint32_t a, std::uint32_t b)
			{
				return entries[a].stat.inclusive > entries[b].stat.inclusive;
			});
		out += "Engine stages (ms per frame, of which outside the timed calls in it, longest ms):\n";
		for (std::uint32_t i : stages)
			out += "  " + Fixed(Ms(entries[i].stat.inclusive, tpm) * per, 3) + "  " + Fixed(Ms(entries[i].stat.exclusive, tpm) * per, 3)
				+ "  " + Fixed(Ms(entries[i].stat.longest, tpm), 2) + "  " + entries[i].name + "\n";

		const std::vector<Gap> gaps = recorder.Gaps();
		Ticks total = 0;
		for (const Gap& gap : gaps)
			total += gap.total;
		out += "Between the stages, outside any timed call: " + Fixed(Ms(total, tpm) * per, 3) + " ms per frame (ms per frame, longest ms, where):\n";
		// By total, plus the ones that are small on average but had a long one.
		int shown = 0;
		for (const Gap& gap : gaps)
		{
			if (shown >= top && Ms(gap.longest, tpm) < 5.0)
				continue;
			++shown;
			out += "  " + Fixed(Ms(gap.total, tpm) * per, 3) + "  " + Fixed(Ms(gap.longest, tpm), 2) + "  after " + entries[gap.after].name
				+ ", before " + entries[gap.before].name + " (longest in frame " + std::to_string(gap.longest_frame) + ")\n";
		}
		return out;
	}

	// The text for the command reply and the logs.
	inline std::string FormatSummary(const Recorder& recorder, const Report& report, int top)
	{
		const double tpm = report.ticks_per_ms;
		const std::uint64_t frames = recorder.FramesFinished();
		const double per = frames > 0 ? 1.0 / static_cast<double>(frames) : 0.0;
		std::string out = "Profile: " + Fixed(report.seconds, 1) + " s, " + std::to_string(frames) + " frames";
		if (frames > 0)
		{
			const double avg_interval = Ms(recorder.IntervalTotal(), tpm) * per;
			out += " (" + Fixed(avg_interval > 0 ? 1000.0 / avg_interval : 0.0, 1) + " per second), frame avg "
				+ Fixed(avg_interval, 2) + " ms, longest " + Fixed(Ms(recorder.LongestInterval(), tpm), 1) + " ms";
		}
		out += "\n";
		if (report.thread_cpu_percent >= 0.0)
			out += "Game thread CPU: " + Fixed(report.thread_cpu_percent, 1) + "% of one core";
		if (frames > 0)
		{
			const double covered = Ms(recorder.CoveredInFinishedFrames(), tpm) * per;
			out += std::string(report.thread_cpu_percent >= 0.0 ? "; " : "") + "timed work " + Fixed(covered, 2) + " ms per frame";
			if (recorder.CyclesInFinishedFrames() > 0)
			{
				const double cpu = Ms(recorder.CyclesInFinishedFrames(), CyclesPerMs(report)) * per;
				const double waiting = Ms(recorder.WaitCycles(), CyclesPerMs(report)) * per;
				// Timed work is wall time, so waits for other threads inside it can take it past the CPU time.
				out += " of " + Fixed(cpu, 2) + " ms CPU per frame (" + Fixed(cpu > 0 ? (std::min)(100.0, 100.0 * (covered + waiting) / cpu) : 0.0, 0)
					+ "% accounted for; the rest is engine work outside the timed calls)";
			}
		}
		out += "\n";

		const auto kinds = ExclusiveByKind(recorder);
		out += "By kind (ms per frame):";
		for (std::size_t k = 0; k < kinds.size(); ++k)
			if (kinds[k] > 0)
				out += std::string(" ") + KindName(static_cast<Kind>(k)) + " " + Fixed(Ms(kinds[k], tpm) * per, 3);
		out += "\n";

		out += "Top by exclusive time (ms per frame, calls per frame, longest call ms):\n";
		int shown = 0;
		for (std::uint32_t index : ByExclusive(recorder))
		{
			if (shown >= top)
				break;
			const Entry& e = recorder.Entries()[index];
			if (e.stat.calls == 0)
				continue;
			++shown;
			out += "  " + Fixed(Ms(e.stat.exclusive, tpm) * per, 3) + "  " + Fixed(static_cast<double>(e.stat.calls) * per, 1)
				+ "  " + Fixed(Ms(e.stat.longest, tpm), 2) + "  " + KindName(e.kind) + " " + e.name + "\n";
		}
		out += FormatStages(recorder, report, (std::min)(top, 10));
		out += FormatReplication(recorder, report, (std::min)(top, 10));
		const std::vector<PluginTotal> plugins = PluginTotals(recorder);
		if (!plugins.empty())
		{
			out += "Plugin callbacks by plugin (ms per frame including what they call, longest callback ms):\n";
			for (const PluginTotal& p : plugins)
				out += "  " + Fixed(Ms(p.inclusive, tpm) * per, 3) + "  " + Fixed(Ms(p.longest, tpm), 2) + "  " + p.plugin + "\n";
		}
		if (recorder.Overhead() > 0)
			out += "Profiler naming overhead (excluded): " + Fixed(Ms(recorder.Overhead(), tpm), 1) + " ms\n";
		if (recorder.OverflowCalls() > 0)
			out += "Calls nested deeper than " + std::to_string(Recorder::kMaxDepth) + " (counted in their parent): "
				+ std::to_string(recorder.OverflowCalls()) + "\n";
		return out;
	}

	// Chrome trace (JSON object format) of the slowest frames: one track with a bar per frame and one
	// with the timed calls, at their real times. Opens in https://ui.perfetto.dev or chrome://tracing.
	inline nlohmann::json ChromeTrace(const Recorder& recorder, const Report& report)
	{
		const double ticks_per_us = report.ticks_per_ms / 1000.0;
		auto us = [&](Ticks t) { return ticks_per_us > 0.0 ? static_cast<double>(t) / ticks_per_us : 0.0; };

		nlohmann::json events = nlohmann::json::array();
		events.push_back({ { "name", "thread_name" }, { "ph", "M" }, { "pid", 1 }, { "tid", 1 }, { "args", { { "name", "Slowest frames" } } } });
		events.push_back({ { "name", "thread_name" }, { "ph", "M" }, { "pid", 1 }, { "tid", 2 }, { "args", { { "name", "Game thread (timed calls)" } } } });
		events.push_back({ { "name", "process_name" }, { "ph", "M" }, { "pid", 1 }, { "args", { { "name", "ServerPerformance profile" } } } });

		std::vector<const FrameRecord*> frames;
		for (const FrameRecord& f : recorder.WorstFrames())
			frames.push_back(&f);
		std::sort(frames.begin(), frames.end(), [](const FrameRecord* a, const FrameRecord* b) { return a->start < b->start; });

		const auto& entries = recorder.Entries();
		for (const FrameRecord* f : frames)
		{
			nlohmann::json args = {
				{ "frame", f->number },
				{ "frame_ms", Ms(f->interval, report.ticks_per_ms) },
				{ "timed_ms", Ms(f->covered, report.ticks_per_ms) },
			};
			if (f->thread_cycles > 0)
				args["cpu_ms"] = Ms(f->thread_cycles, CyclesPerMs(report));
			if (f->events_truncated)
				args["note"] = "more calls than the per-frame limit; the rest are left out";
			events.push_back({ { "name", "Frame " + std::to_string(f->number) + " (" + Fixed(Ms(f->interval, report.ticks_per_ms), 1) + " ms)" },
				{ "cat", "Frame" }, { "ph", "X" }, { "pid", 1 }, { "tid", 1 },
				{ "ts", us(f->start) }, { "dur", us(f->interval) }, { "args", args } });

			for (const TraceEvent& e : f->events)
			{
				const Entry& entry = entries[e.entry];
				events.push_back({ { "name", entry.name }, { "cat", KindName(entry.kind) }, { "ph", "X" }, { "pid", 1 }, { "tid", 2 },
					{ "ts", us(e.start) }, { "dur", us(e.duration) } });
			}
		}
		return { { "traceEvents", std::move(events) }, { "displayTimeUnit", "ms" } };
	}
} // namespace Prof
