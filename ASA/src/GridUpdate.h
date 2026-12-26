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
//     that is gone without that is only dropped by the update. The stages after it check a weak
//     pointer for every actor before touching it, and no update is held back while the garbage
//     collector is still destroying objects.
//
// The hook exists only while GridUpdate_Frames is above 1. So does the every-frame callback that notes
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
	inline constexpr const char* kPurgePending = "Global.IsIncrementalPurgePending()";
	inline constexpr const char* kNeedsRebuild = "UReplicationGraphNode_GridSpatialization2D.bNeedsRebuild";
	inline constexpr const char* kPathName = "UObjectBaseUtility.GetPathName(UObject*,FString&)";
	inline constexpr const char* kClass = "UObjectBase.ClassPrivate";
	inline constexpr const char* kGameThread = "Global.GGameThreadId";
	inline constexpr const char* kFrameCallback = PROJECT_NAME ".GridFrameStart";
	inline constexpr const char* kMovingGrid = "/Script/ShooterGame.ShooterGraphNode_DynamicSpatialGrid";

	inline bool g_checked = false;   // the names above were looked up while the plugin loaded

	// Call while the plugin loads: a missing name then stops the load instead of the server.
	inline void RequireSymbols()
	{
		for (const char* name : { kUpdate, kPurgePending, kPathName })
			(void)GetAddress(std::string(name));
		for (const char* name : { kNeedsRebuild, kClass })
			(void)GetAddress(static_cast<const void*>(nullptr), std::string(name));
		(void)GetDataAddress(std::string(kGameThread));
		g_checked = true;
	}

	namespace Detail
	{
		// Read and written on the game thread only.
		using Clock = std::chrono::steady_clock;
		inline Perf::EveryNth g_gate;
		inline Perf::FrameLoad g_load;
		inline Clock::time_point g_frame_start{};   // when this frame's work started; empty = not seen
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

		// If anything is off, the engine's update runs as usual.
		inline bool ShouldUpdate(const UObject* node) noexcept
		{
			try
			{
				if (node == nullptr || GetCurrentThreadId() != g_game_thread || !IsMovingGrid(node))
					return true;
				const bool rebuild = *(reinterpret_cast<const char*>(node) + g_needs_rebuild) != 0;
				const bool running_long = g_load.IsLong(MillisecondsIntoFrame());
				return g_gate.ShouldRun(rebuild || g_purge_pending(), running_long);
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
	} // namespace Detail

	// The hook. Make and destroy it on the game thread, outside the engine's replication.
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
			g_gate = Perf::EveryNth{};
			g_load = Perf::FrameLoad{};
			g_frame_start = Clock::time_point{};
			Set(frames, max_postpone);
			frame_start_ = PluginGuards::TickCallback(kFrameCallback, [](float) { g_frame_start = Clock::now(); });
			hook_ = PluginGuards::HookGuard(kUpdate, &Hook_GridSpatialization2D_Update, &GridSpatialization2D_Update_original);
		}

		Throttle(const Throttle&) = delete;
		Throttle& operator=(const Throttle&) = delete;

		void Set(int frames, int max_postpone)
		{
			Detail::g_gate.SetMaxPostpone(max_postpone);
			if (frames != Detail::g_gate.Interval())
				Detail::g_gate.SetInterval(frames);
		}

		std::string Describe() const
		{
			return "Replication grid: positions updated every " + std::to_string(Detail::g_gate.Interval()) + " frames ("
				+ std::to_string(Detail::g_gate.Held()) + " of " + std::to_string(Detail::g_gate.Calls()) + " updates held back, "
				+ std::to_string(Detail::g_gate.Postponed()) + " of them because the frame was running long)";
		}

	private:
		PluginGuards::Registration frame_start_;
		PluginGuards::HookGuard hook_;
	};
} // namespace GridUpdate
