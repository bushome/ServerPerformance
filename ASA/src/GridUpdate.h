#pragma once

// Replication.GridUpdate_Frames: updates the positions in the replication graph's grid of moving
// actors every Nth frame instead of every frame. Replication.GridUpdate_MaxPostpone_Frames: an update
// that is due waits for a frame that isn't running long, up to that many frames.
//
// ARK replicates through a replication graph. Once per frame that graph walks every actor in its grid
// (nearly all of them creatures, wherever the players are) to store its position and move it between
// grid cells. With tens of thousands of creatures that is most of the cost of
// replication. The grid only decides which actors are looked at for which player, so it can lag a few
// frames; the actors themselves are still sent from their live state every frame.
//
// What holding an update back means:
//   * An actor that spawned since the last update is in no cell yet, so nobody receives it until the
//     next one. One that crossed into a player's range arrives equally late.
//   * An actor removed the normal way leaves its cells straight away, not through this update. One
//     that is gone without that is only dropped by the update. The update itself and the stages after
//     it check a weak pointer before touching an actor, with one exception: when the grid is being
//     rebuilt (bNeedsRebuild, which the update itself can also set), it reads the actor first. An
//     entry must therefore not still be there when a garbage collection frees its actor's memory:
//       - When a collection is due and the latest update was held back, the collection waits one frame
//         and the update in that frame runs. The hook on TryCollectGarbage answers "not now", as that
//         function does itself while the object tables are locked; UEngine::ConditionalCollectGarbage
//         then tries again in the next frame. Not covered: direct CollectGarbage calls (map loads,
//         ARK's creature hibernation). The admin cheats that collect at once don't try again, so with
//         this setting on they may need to be repeated; ServerPerformance.ForceGC doesn't.
//       - The first update after any collection runs, and so does every one while objects are still
//         being destroyed and the first one after that.
//   * Each grid has its own count, so one that must update doesn't change when the others do.
//
// The hooks exist only while GridUpdate_Frames is above 1. So does the every-frame callback that notes
// when the frame's work starts (AsaApi runs it just before UWorld::Tick, after the engine's wait).

#include "API/ARK/Ark.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

#include "PerfLogic.h"
#include "PluginGuards.h"
#include "Profiler.h"

namespace GridUpdate
{
	inline constexpr const char* kUpdate = Profiler::kRepGrid;
	inline constexpr const char* kTryCollect = Profiler::kTryCollect;
	inline constexpr const char* kPurgePending = "Global.IsIncrementalPurgePending()";
	inline constexpr const char* kNeedsRebuild = "UReplicationGraphNode_GridSpatialization2D.bNeedsRebuild";
	inline constexpr const char* kPathName = "UObjectBaseUtility.GetPathName(UObject*,FString&)";
	inline constexpr const char* kClass = "UObjectBase.ClassPrivate";
	inline constexpr const char* kGameThread = "Global.GGameThreadId";
	inline constexpr const char* kFrameCounter = "Global.GFrameCounter";
	inline constexpr const char* kLastCollection = "Global.GLastGCFrame";   // the engine sets it in every collection
	inline constexpr const char* kFrameCallback = PROJECT_NAME ".GridFrameStart";
	inline constexpr const char* kMovingGrid = "/Script/ShooterGame.ShooterGraphNode_DynamicSpatialGrid";

	inline bool g_checked = false;   // the names above were looked up while the plugin loaded

	// Call while the plugin loads: a missing name then stops the load instead of the server.
	inline void RequireSymbols()
	{
		for (const char* name : { kUpdate, kTryCollect, kPurgePending, kPathName })
			(void)GetAddress(std::string(name));
		for (const char* name : { kNeedsRebuild, kClass })
			(void)GetAddress(static_cast<const void*>(nullptr), std::string(name));
		for (const char* name : { kGameThread, kFrameCounter, kLastCollection })
			(void)GetDataAddress(std::string(name));
		g_checked = true;
	}

	namespace Detail
	{
		// Read and written on the game thread only.
		using Clock = std::chrono::steady_clock;
		inline Perf::GridGates g_gates;
		inline Perf::FrameLoad g_load;
		inline Clock::time_point g_frame_start{};   // when this frame's work started; empty = not seen
		inline std::uint64_t g_load_frame = 0;      // the frame g_running_long is about
		inline bool g_running_long = false;
		inline const std::uint64_t* g_frame_counter = nullptr;
		inline const std::uint64_t* g_last_collection = nullptr;
		inline std::unordered_map<const UClass*, bool> g_moving_grid;   // is this node class the moving grid?
		inline bool(__fastcall* g_purge_pending)() = nullptr;
		inline DWORD64 g_needs_rebuild = 0;
		inline DWORD64 g_class = 0;
		inline DWORD g_game_thread = 0;

		// Only the grid of moving actors is held back. The one for dormant actors shares this function
		// but costs next to nothing, and structures wait on it.
		inline bool IsMovingGrid(const UObject* node)
		{
			const auto* type = *reinterpret_cast<const UClass* const*>(reinterpret_cast<const char*>(node) + g_class);
			const auto known = g_moving_grid.find(type);
			if (known != g_moving_grid.end())
				return known->second;
			return g_moving_grid.emplace(type, Profiler::Detail::PathOf(type) == kMovingGrid).first->second;
		}

		// -1 = unknown. Each start is used once, so a missed callback can't make a frame look long.
		inline double MillisecondsIntoFrame()
		{
			const Clock::time_point start = std::exchange(g_frame_start, Clock::time_point{});
			return start == Clock::time_point{} ? -1.0 : std::chrono::duration<double, std::milli>(Clock::now() - start).count();
		}

		// Measured at the first grid of a frame; the others get the same answer.
		inline bool RunningLong(std::uint64_t frame)
		{
			if (frame != g_load_frame)
			{
				g_load_frame = frame;
				g_running_long = g_load.IsLong(MillisecondsIntoFrame());
			}
			return g_running_long;
		}

		// If anything is off, the engine's update runs as usual.
		inline bool ShouldUpdate(const UObject* node) noexcept
		{
			try
			{
				if (node == nullptr || GetCurrentThreadId() != g_game_thread || !IsMovingGrid(node))
					return true;
				const bool rebuild = *(reinterpret_cast<const char*>(node) + g_needs_rebuild) != 0;
				const std::uint64_t frame = *g_frame_counter;
				return g_gates.ShouldRun(node, frame, *g_last_collection, g_purge_pending(), rebuild, RunningLong(frame));
			}
			catch (...)
			{
				return true;
			}
		}

		DECLARE_HOOK(GridSpatialization2D_Update, void, UObject*);

		void __fastcall Hook_GridSpatialization2D_Update(UObject* node)
		{
			if (ShouldUpdate(node))
				GridSpatialization2D_Update_original(node);
		}

		DECLARE_HOOK(TryCollectGarbage_Grid, bool, unsigned int, bool);

		bool __fastcall Hook_TryCollectGarbage_Grid(unsigned int keep_flags, bool full_purge)
		{
			if (GetCurrentThreadId() == g_game_thread && g_gates.DelayCollection(*g_frame_counter))
				return false;
			return TryCollectGarbage_Grid_original(keep_flags, full_purge);
		}
	} // namespace Detail

	// The hooks. Make and destroy it on the game thread, outside the engine's replication.
	class Throttle
	{
	public:
		Throttle(int frames, int max_postpone)
		{
			using namespace Detail;
			g_purge_pending = reinterpret_cast<bool(__fastcall*)()>(GetAddress(std::string(kPurgePending)));
			g_needs_rebuild = GetAddress(static_cast<const void*>(nullptr), kNeedsRebuild);
			g_class = GetAddress(static_cast<const void*>(nullptr), kClass);
			g_game_thread = static_cast<DWORD>(*reinterpret_cast<const unsigned int*>(GetDataAddress(kGameThread)));
			g_frame_counter = reinterpret_cast<const std::uint64_t*>(GetDataAddress(kFrameCounter));
			g_last_collection = reinterpret_cast<const std::uint64_t*>(GetDataAddress(kLastCollection));
			g_gates = Perf::GridGates{};
			g_load = Perf::FrameLoad{};
			g_frame_start = Clock::time_point{};
			g_load_frame = 0;
			g_running_long = false;
			Set(frames, max_postpone);
			frame_start_ = PluginGuards::TickCallback(kFrameCallback, [](float) { g_frame_start = Clock::now(); });
			collect_hook_ = PluginGuards::HookGuard(kTryCollect, &Hook_TryCollectGarbage_Grid, &TryCollectGarbage_Grid_original);
			hook_ = PluginGuards::HookGuard(kUpdate, &Hook_GridSpatialization2D_Update, &GridSpatialization2D_Update_original);
		}

		~Throttle()
		{
			hook_.Reset();
			collect_hook_.Reset();
			Detail::g_gates = Perf::GridGates{};
			Detail::g_moving_grid.clear();
		}

		Throttle(const Throttle&) = delete;
		Throttle& operator=(const Throttle&) = delete;

		void Set(int frames, int max_postpone)
		{
			Detail::g_gates.SetMaxPostpone(max_postpone);
			if (frames != Detail::g_gates.Interval())
				Detail::g_gates.SetInterval(frames);
		}

		std::string Describe() const
		{
			const Perf::GridGates& gates = Detail::g_gates;
			return "Replication grid: positions updated every " + std::to_string(gates.Interval()) + " frames ("
				+ std::to_string(gates.Held()) + " of " + std::to_string(gates.Calls()) + " updates held back, "
				+ std::to_string(gates.Postponed()) + " of them because the frame was running long; "
				+ std::to_string(gates.Collected()) + " run because of a garbage collection; "
				+ std::to_string(gates.Delays()) + " collections waited a frame; grids: "
				+ std::to_string(gates.Grids()) + ")";
		}

	private:
		PluginGuards::Registration frame_start_;
		PluginGuards::HookGuard collect_hook_;
		PluginGuards::HookGuard hook_;
	};
} // namespace GridUpdate
