#pragma once

// GarbageCollection.SpreadDestroy_Ms: after a garbage collection has found what is no longer used, that
// is destroyed over the following frames, up to this many milliseconds in each, instead of all at once.
//
// A collection has two parts. Finding the unused objects needs the game to stand still and stays one
// freeze (unless gc.AllowIncrementalReachability is on, which it isn't by default). Destroying them
// does not, and Unreal can spread it: UEngine::ConditionalCollectGarbage carries on with a pending
// purge every frame for gc.IncrementalGCTimePerFrame seconds. ARK never gets there, because its two
// calls to TryCollectGarbage in that function ask for a full purge whatever the settings say. The hook
// asks for an incremental one instead; everything after that is the engine's own code.
//
// What stays as it was:
//   * A full purge requested through this plugin (ForceGC full, the memory releases) is still full.
//     It is the next collection that is, whoever asked for that one. Any other request that comes
//     through TryCollectGarbage is spread even if it asked for a full purge: ARK's routine ones ask
//     for the same, so they can't be told apart.
//   * Anything that doesn't go through TryCollectGarbage: direct CollectGarbage calls (map loads,
//     ARK's creature hibernation) and the purge at shutdown.
//   * A collection that starts while objects are still waiting destroys those first, all at once.
// The engine shrinks its object lookup tables only after a full purge, so with this on they keep their
// largest size (the space is reused).
//
// The hook exists only while the setting is above 0.

#include "API/ARK/Ark.h"

#include <chrono>
#include <string>
#include <utility>

#include "PerfLogic.h"
#include "PluginGuards.h"
#include "Profiler.h"

namespace SpreadPurge
{
	inline constexpr const char* kTryCollect = Profiler::kTryCollect;
	inline constexpr const char* kPurgePending = "Global.IsIncrementalPurgePending()";

	inline bool g_checked = false;   // the names above were looked up while the plugin loaded

	// Call while the plugin loads: a missing name then stops the load instead of the server.
	inline void RequireSymbols()
	{
		for (const char* name : { kTryCollect, kPurgePending })
			(void)GetAddress(std::string(name));
		g_checked = true;
	}

	namespace Detail
	{
		// Read and written on the game thread only (the engine collects nowhere else).
		using Clock = std::chrono::steady_clock;
		inline Perf::CollectionLog g_log;
		inline bool g_full_next = false;   // the next collection was requested as a full purge

		DECLARE_HOOK(TryCollectGarbage_Spread, bool, unsigned int, bool);

		bool __fastcall Hook_TryCollectGarbage_Spread(unsigned int keep_flags, bool full_purge)
		{
			const bool full = full_purge && g_full_next;
			const Clock::time_point start = Clock::now();
			const bool ran = TryCollectGarbage_Spread_original(keep_flags, full);
			if (ran)   // false: the object tables were locked; the engine tries again next frame
			{
				g_full_next = false;
				g_log.Add(std::chrono::duration<double, std::milli>(Clock::now() - start).count(), full);
			}
			return ran;
		}
	} // namespace Detail

	// The hook. Make and destroy it on the game thread, outside a collection. Objects still waiting when
	// it goes away are finished by the engine.
	class Spreader
	{
	public:
		Spreader()
			: purge_pending_(reinterpret_cast<bool(__fastcall*)()>(GetAddress(std::string(kPurgePending))))
		{
			Detail::g_log = Perf::CollectionLog{};
			Detail::g_full_next = false;
			hook_ = PluginGuards::HookGuard(kTryCollect, &Detail::Hook_TryCollectGarbage_Spread,
				&Detail::TryCollectGarbage_Spread_original);
		}

		Spreader(const Spreader&) = delete;
		Spreader& operator=(const Spreader&) = delete;

		void KeepNextFull() { Detail::g_full_next = true; }

		std::string Describe() const { return Detail::g_log.Describe(purge_pending_()); }

	private:
		bool(__fastcall* purge_pending_)() = nullptr;
		PluginGuards::HookGuard hook_;
	};
} // namespace SpreadPurge
