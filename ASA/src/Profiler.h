#pragma once

// ASA (AsaApi) side of the game-thread profiler (ServerPerformance.Profile).
//
// While a capture runs, a handful of engine functions are hooked and every call to them on the game
// thread is timed: actor and component ticks (grouped by class), UObject::ProcessEvent (Blueprint
// events and RPCs, grouped by function), replication and its stages, the stages of the engine's own
// frame, garbage collection and purging, the navigation system and tickable objects. Other plugins' tick and timer callbacks are timed too, by replacing
// them with timed wrappers for the length of the capture (PluginCallbacks.h). The counting itself is
// in ProfileLogic.h.
//
// The hooks exist only during a capture: Capture installs them when it is made and its HookGuards
// remove them when it finishes or is destroyed. Between captures this file costs nothing.
//
// None of the hooked functions is on the call stack of AsaApi's one-second timer, which is where
// captures end and where hot reload unloads plugins. That rules out UWorld::Tick, FTimerManager::Tick
// and everything above them. Some are on the stack of an admin command: ProcessEvent and the network
// stage for one typed in the game's console, the game mode's tick for one sent over RCON. A capture
// stopped from there returns through a detour that is no longer hooked; the detours handle that (see
// Scope). What they cannot survive is the plugin being unloaded from inside one of them, so don't
// unload it with a command while a capture is running (the API's file-drop reload and a finished
// capture are fine).

#include "API/ARK/Ark.h"

#include <intrin.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "PerfLogic.h"
#include "PluginCallbacks.h"
#include "PluginGuards.h"
#include "ProfileLogic.h"

namespace Profiler
{
	// --------------------------------------------------------------------------------------------
	// Offsets. Touched in Plugin_Init when the profiler is enabled, so a game update that removes
	// one makes the plugin refuse to load instead of stopping the server when a capture starts.
	// --------------------------------------------------------------------------------------------

	inline constexpr const char* kActorTick = "FActorTickFunction.ExecuteTick(float,ELevelTick,ENamedThreads::Type,TRefCountPtr<FBaseGraphTask>&)";
	inline constexpr const char* kComponentTick = "FActorComponentTickFunction.ExecuteTick(float,ELevelTick,ENamedThreads::Type,TRefCountPtr<FBaseGraphTask>&)";
	inline constexpr const char* kProcessEvent = "UObject.ProcessEvent(UFunction*,void*)";
	inline constexpr const char* kReplicate = "UNetDriver.ServerReplicateActors(float)";
	inline constexpr const char* kCollect = "Global.CollectGarbage(EObjectFlags,bool)";
	inline constexpr const char* kTryCollect = "Global.TryCollectGarbage(EObjectFlags,bool)";
	inline constexpr const char* kPurge = "Global.IncrementalPurgeGarbage(bool,double)";
	inline constexpr const char* kNavigation = "UNavigationSystemV1.Tick(float)";
	inline constexpr const char* kTickables = "FTickableGameObject.TickObjects(UWorld*,ELevelTick,bool,float)";

	inline constexpr const char* kFunctions[] = {
		kActorTick, kComponentTick, kProcessEvent, kReplicate, kCollect, kTryCollect, kPurge, kNavigation, kTickables,
		"UObjectBaseUtility.GetPathName(UObject*,FString&)",
	};
	inline constexpr const char* kData[] = {
		"Global.GFrameCounter",
		"Global.GGameThreadId",
	};
	inline constexpr const char* kFields[] = {
		"FActorTickFunction.Target",
		"FActorComponentTickFunction.Target",
		"UObjectBase.ClassPrivate",
	};

	// The stages of the replication graph ARK replicates through, only needed with
	// Profiler.TimeReplicationStages.
	inline constexpr const char* kRepConnection = "UNetReplicationGraphConnection.PrepareForReplication()";
	inline constexpr const char* kRepGrid = "UReplicationGraphNode_GridSpatialization2D.PrepareForReplication()";
	inline constexpr const char* kRepGatherGrid = "UReplicationGraphNode_GridSpatialization2D.GatherActorListsForConnection(FConnectionGatherActorListParameters&)";
	inline constexpr const char* kRepGatherDormant = "UShooterGraphNode_DormantSpatialGrid.GatherActorListsForConnection(FConnectionGatherActorListParameters&)";
	inline constexpr const char* kRepGatherStaggered = "UShooterGraphNode_StaggeredByDistance.GatherActorListsForConnection(FConnectionGatherActorListParameters&)";
	inline constexpr const char* kRepGatherDefault = "UShooterGraphNode_Default.GatherActorListsForConnection(FConnectionGatherActorListParameters&)";
	inline constexpr const char* kRepGatherTeam = "UShooterGraphNode_TeamAlwaysRelevant.GatherActorListsForConnection(FConnectionGatherActorListParameters&)";
	inline constexpr const char* kRepSort = "UReplicationGraph.ReplicateActorListsForConnections_Default(UNetReplicationGraphConnection*,FGatheredReplicationActorLists&,TArray<FNetViewer,TSizedInlineAllocator<4,32,TSizedDefaultAllocator<32>>>&)";
	inline constexpr const char* kRepSend = "UShooterReplicationGraph.ReplicateActorsForConnection(UNetConnection*,FPerConnectionActorInfoMap&,UNetReplicationGraphConnection*,unsignedint)";
	inline constexpr const char* kRepPreUpdate = "AActor.CallPreReplication(UNetDriver*)";
	inline constexpr const char* kRepActor = "UActorChannel.ReplicateActor()";

	inline constexpr const char* kReplicationFunctions[] = { kRepConnection, kRepGrid, kRepGatherGrid, kRepGatherDormant,
		kRepGatherStaggered, kRepGatherDefault, kRepGatherTeam, kRepSort, kRepSend, kRepPreUpdate, kRepActor };
	inline constexpr const char* kDriverField = "UNetDriver.ReplicationDriver";
	inline constexpr const char* kSortedField = "UReplicationGraph.PrioritizedReplicationList";
	inline constexpr const char* kSortedItemsField = "FPrioritizedRepList.Items";
	inline constexpr const char* kGridActorsField = "UReplicationGraphNode_GridSpatialization2D.DynamicSpatializedActors";
	inline constexpr const char* kGridNextField = "UReplicationGraphNode_GridSpatialization2D.StaticSpatializedActors";
	inline constexpr const char* kChannelActorField = "UActorChannel.Actor";
	inline constexpr const char* kReplicationFields[] = { kDriverField, kSortedField, kSortedItemsField, kGridActorsField, kGridNextField, kChannelActorField };

	// The stages of the engine's frame, only needed with Profiler.TimeEngineStages.
	inline constexpr const char* kStageGather = "FTickTaskManager.StartFrame(UWorld*,float,ELevelTick,TArray<ULevel*,TSizedDefaultAllocator<32>>&)";
	inline constexpr const char* kStageTickEnd = "FTickTaskManager.EndFrame()";
	inline constexpr const char* kStagePhysicsStart = "FStartPhysicsTickFunction.ExecuteTick(float,ELevelTick,ENamedThreads::Type,TRefCountPtr<FBaseGraphTask>&)";
	inline constexpr const char* kStagePhysicsEnd = "FEndPhysicsTickFunction.ExecuteTick(float,ELevelTick,ENamedThreads::Type,TRefCountPtr<FBaseGraphTask>&)";
	inline constexpr const char* kStageComponents = "UWorld.SendAllEndOfFrameUpdatesInternal(UWorld::EEndOfFrameUpdateLocation)";
	inline constexpr const char* kStageStreamingState = "UWorld.InternalUpdateStreamingState()";
	inline constexpr const char* kStageStreaming = "UWorld.UpdateLevelStreaming(TOptional<UE::FTimeout>&)";
	inline constexpr const char* kStageRemoveLevel = "UWorld.RemoveFromWorld(ULevel*,bool,TOptional<UE::FTimeout>&,FNetLevelVisibilityTransactionId,ULevelStreaming*)";
	inline constexpr const char* kStageTracesStart = "UWorld.ResetAsyncTrace()";
	inline constexpr const char* kStageTracesEnd = "UWorld.FinishAsyncTrace()";
	inline constexpr const char* kStageReceive = "UIpNetDriver.TickDispatch(float)";
	inline constexpr const char* kStageSend = "UNetDriver.TickFlush(float)";
	inline constexpr const char* kStageConnection = "UIpConnection.Tick(float)";
	inline constexpr const char* kStageGarbageCheck = "UEngine.ConditionalCollectGarbage()";
	inline constexpr const char* kStageAsyncLoading = "Global.StaticTick(float,bool,float)";
	inline constexpr const char* kStageStructureTrees = "APrimalStructure.ProcessTreeQueue()";
	inline constexpr const char* kStageStructureKills = "APrimalStructure.ProcessBulkCleanUpTreeKills()";
	inline constexpr const char* kStageCoreTicker = "FTSTicker.Tick(float)";
	inline constexpr const char* kTickGroup = "FTickTaskManager.RunTickGroup(ETickingGroup,bool)";
	inline constexpr const char* kFrameWait = "UEngine.UpdateTimeAndHandleMaxTickRate()";
	inline constexpr const char* kDeferredTicks = "APrimalWorldSettings.HandleDeferredTickActors(float)";
	inline constexpr const char* kDinoAITick = "APrimalDinoAIController.Tick(float)";
	inline constexpr const char* kPawnField = "AController.Pawn";

	inline constexpr const char* kEngineFunctions[] = {
		kStageGather, kStageTickEnd, kStagePhysicsStart, kStagePhysicsEnd, kStageComponents,
		kStageStreamingState, kStageStreaming, kStageRemoveLevel, kStageTracesStart, kStageTracesEnd, kStageReceive,
		kStageSend, kStageConnection, kStageGarbageCheck, kStageAsyncLoading, kStageStructureTrees,
		kStageStructureKills, kStageCoreTicker, kTickGroup, kFrameWait, kDeferredTicks, kDinoAITick
	};

	// The names above were checked when the plugin loaded.
	inline bool g_replication_checked = false;
	inline bool g_engine_checked = false;

	inline void RequireSymbols(bool replication_stages, bool engine_stages)
	{
		for (const char* name : kFunctions)
			(void)GetAddress(std::string(name));
		for (const char* name : kData)
			(void)GetDataAddress(std::string(name));
		for (const char* name : kFields)
			(void)GetAddress(static_cast<const void*>(nullptr), std::string(name));
		if (replication_stages)
		{
			for (const char* name : kReplicationFunctions)
				(void)GetAddress(std::string(name));
			for (const char* name : kReplicationFields)
				(void)GetAddress(static_cast<const void*>(nullptr), std::string(name));
			g_replication_checked = true;
		}
		if (engine_stages)
		{
			for (const char* name : kEngineFunctions)
				(void)GetAddress(std::string(name));
			(void)GetAddress(static_cast<const void*>(nullptr), std::string(kPawnField));
			g_engine_checked = true;
		}
	}

	namespace Detail
	{
		// Set by Capture while it records; read and written on the game thread only. The detours
		// check g_recorder and the game-thread ID before touching anything.
		inline Prof::Recorder* g_recorder = nullptr;
		inline std::uint64_t g_generation = 1;   // bumped when a capture stops; 0 means "not recorded"
		inline DWORD g_game_thread = 0;
		inline const std::uint64_t* g_frame_counter = nullptr;
		inline DWORD64 g_actor_target = 0;       // field offsets, looked up once per capture
		inline DWORD64 g_component_target = 0;
		inline DWORD64 g_class = 0;
		inline DWORD64 g_replication_driver = 0; // these are set only when replication stages are timed
		inline DWORD64 g_sorted_items = 0;
		inline DWORD64 g_grid_actors = 0;
		inline DWORD64 g_channel_actor = 0;
		inline DWORD64 g_controller_pawn = 0;    // set only when engine stages are timed
		inline bool g_deferred_ticks = false;    // the world settings actor is ticking creature AI

		inline Prof::Ticks Now() { return __rdtsc(); }

		// Game thread first: other threads never read the profiler's state.
		inline bool Recording() { return GetCurrentThreadId() == g_game_thread && g_recorder != nullptr; }

		inline Prof::Ticks ThreadCycles()
		{
			ULONG64 cycles = 0;
			return QueryThreadCycleTime(GetCurrentThread(), &cycles) ? cycles : 0;
		}

		// Game-thread CPU time so far (kernel + user), in ms. Windows updates it in scheduler ticks, so
		// it is exact over a capture but not per frame; per frame the cycle count above is used,
		// calibrated against this.
		inline double ThreadCpuMs()
		{
			FILETIME created{}, exited{}, kernel{}, user{};
			if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user))
				return -1.0;
			auto hundred_ns = [](const FILETIME& t) { return (static_cast<ULONG64>(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
			return static_cast<double>(hundred_ns(kernel) + hundred_ns(user)) / 10000.0;
		}

		inline UObject* PointerAt(const void* base, DWORD64 offset)
		{
			return base != nullptr ? *reinterpret_cast<UObject* const*>(static_cast<const char*>(base) + offset) : nullptr;
		}

		inline UClass* ClassOf(const UObject* object)
		{
			return object != nullptr ? reinterpret_cast<UClass*>(PointerAt(object, g_class)) : nullptr;
		}

		// "/Game/Mods/.../BP_Thing.BP_Thing_C" for a class, ".../BP_Thing_C:ReceiveTick" for a function.
		inline std::string PathOf(const UObject* object)
		{
			if (object == nullptr)
				return {};
			FString path;
			static_cast<const UObjectBaseUtility*>(object)->GetPathName(nullptr, path);
			return path.ToString();
		}

		// Times one call. Opened at the top of a detour, closed when the detour returns. Never throws;
		// if anything goes wrong the call simply isn't recorded. The detour calls the original
		// function exactly once whatever happens here.
		class Scope
		{
		public:
			// Keyed by a class or function (or anything else), named after `name_source`.
			Scope(Prof::Kind kind, const void* key, const UObject* name_source = nullptr) noexcept
			{
				Open(kind, key, name_source, nullptr);
			}

			// Keyed by a string literal, which is also its name.
			Scope(Prof::Kind kind, const char* label) noexcept
			{
				Open(kind, label, nullptr, label);
			}

			~Scope()
			{
				// A capture that stopped while this call was running bumped the generation: skip.
				if (generation_ == 0 || generation_ != g_generation || g_recorder == nullptr)
					return;
				try
				{
					g_recorder->Pop(Now());
				}
				catch (...)
				{
					// Out of memory for the trace event. The call itself is already counted.
				}
			}

			Scope(const Scope&) = delete;
			Scope& operator=(const Scope&) = delete;

		private:
			void Open(Prof::Kind kind, const void* key, const UObject* name_source, const char* label) noexcept
			{
				if (!Recording())
					return;
				try
				{
					Prof::Recorder& recorder = *g_recorder;
					const Prof::Ticks start = Now();
					const std::uint64_t frame = *g_frame_counter;
					if (!recorder.HasFrame() || recorder.CurrentFrame() != frame)
						recorder.BeginFrame(frame, start, ThreadCycles());

					bool created = false;
					const std::uint32_t index = recorder.Index(kind, key, created);
					Prof::Ticks begin = start;
					if (created && (name_source != nullptr || label != nullptr))
					{
						recorder.SetName(index, label != nullptr ? std::string(label) : PathOf(name_source));
						begin = Now();
						recorder.AddOverhead(begin - start);
					}
					recorder.Push(index, begin);
					generation_ = g_generation;
				}
				catch (...)
				{
					generation_ = 0;
				}
			}

			std::uint64_t generation_ = 0;
		};

		// ----------------------------------------------------------------------------------------
		// Detours. Argument types are the engine's (enums passed as their int-sized values). Like
		// DECLARE_HOOK's own declarations these are ordinary (not inline) functions, so this header
		// is included by Main.cpp only.
		// ----------------------------------------------------------------------------------------

		DECLARE_HOOK(FActorTickFunction_ExecuteTick, void, void*, float, int, int, void*);
		DECLARE_HOOK(FActorComponentTickFunction_ExecuteTick, void, void*, float, int, int, void*);
		DECLARE_HOOK(UObject_ProcessEvent, void, UObject*, UFunction*, void*);
		DECLARE_HOOK(UNetDriver_ServerReplicateActors, int, void*, float);
		DECLARE_HOOK(Global_CollectGarbage, void, unsigned int, bool);
		DECLARE_HOOK(Global_TryCollectGarbage, bool, unsigned int, bool);
		DECLARE_HOOK(Global_IncrementalPurgeGarbage, void, bool, double);
		DECLARE_HOOK(UNavigationSystemV1_Tick, void, void*, float);
		DECLARE_HOOK(FTickableGameObject_TickObjects, void, UWorld*, int, bool, float);

		void __fastcall Hook_FActorTickFunction_ExecuteTick(void* tick, float delta, int tick_type, int thread, void* completion)
		{
			const UClass* owner = Recording() ? ClassOf(PointerAt(tick, g_actor_target)) : nullptr;
			const Scope scope(Prof::Kind::ActorTick, owner, owner);
			FActorTickFunction_ExecuteTick_original(tick, delta, tick_type, thread, completion);
		}

		void __fastcall Hook_FActorComponentTickFunction_ExecuteTick(void* tick, float delta, int tick_type, int thread, void* completion)
		{
			const UClass* owner = Recording() ? ClassOf(PointerAt(tick, g_component_target)) : nullptr;
			const Scope scope(Prof::Kind::ComponentTick, owner, owner);
			FActorComponentTickFunction_ExecuteTick_original(tick, delta, tick_type, thread, completion);
		}

		void __fastcall Hook_UObject_ProcessEvent(UObject* object, UFunction* function, void* parameters)
		{
			const Scope scope(Prof::Kind::Event, function, function);
			UObject_ProcessEvent_original(object, function, parameters);
		}

		int __fastcall Hook_UNetDriver_ServerReplicateActors(void* driver, float delta)
		{
			const Scope scope(Prof::Kind::Replication, nullptr, nullptr);
			if (g_replication_driver != 0 && Recording())
				g_recorder->Replication().has_driver = PointerAt(driver, g_replication_driver) != nullptr;
			return UNetDriver_ServerReplicateActors_original(driver, delta);
		}

		void __fastcall Hook_Global_CollectGarbage(unsigned int keep_flags, bool full_purge)
		{
			const Scope scope(Prof::Kind::GarbageCollect, nullptr, nullptr);
			Global_CollectGarbage_original(keep_flags, full_purge);
		}

		// The engine's own regular collections go through this one, not through CollectGarbage.
		bool __fastcall Hook_Global_TryCollectGarbage(unsigned int keep_flags, bool full_purge)
		{
			const Scope scope(Prof::Kind::GarbageCollect, nullptr, nullptr);
			return Global_TryCollectGarbage_original(keep_flags, full_purge);
		}

		void __fastcall Hook_Global_IncrementalPurgeGarbage(bool use_time_limit, double time_limit)
		{
			const Scope scope(Prof::Kind::GarbagePurge, nullptr, nullptr);
			Global_IncrementalPurgeGarbage_original(use_time_limit, time_limit);
		}

		void __fastcall Hook_UNavigationSystemV1_Tick(void* system, float delta)
		{
			const Scope scope(Prof::Kind::Navigation, nullptr, nullptr);
			UNavigationSystemV1_Tick_original(system, delta);
		}

		void __fastcall Hook_FTickableGameObject_TickObjects(UWorld* world, int tick_type, bool paused, float delta)
		{
			const Scope scope(Prof::Kind::Tickables, nullptr, nullptr);
			FTickableGameObject_TickObjects_original(world, tick_type, paused, delta);
		}

		// ----------------------------------------------------------------------------------------
		// Replication stages. All run inside UNetDriver::ServerReplicateActors: the grids once per
		// frame, the rest once per player.
		// ----------------------------------------------------------------------------------------

		DECLARE_HOOK(UNetReplicationGraphConnection_Prepare, bool, void*);
		DECLARE_HOOK(GridSpatialization2D_Prepare, void, UObject*);
		DECLARE_HOOK(GridSpatialization2D_Gather, void, UObject*, void*);
		DECLARE_HOOK(DormantSpatialGrid_Gather, void, UObject*, void*);
		DECLARE_HOOK(StaggeredByDistance_Gather, void, UObject*, void*);
		DECLARE_HOOK(DefaultNode_Gather, void, UObject*, void*);
		DECLARE_HOOK(TeamAlwaysRelevant_Gather, void, UObject*, void*);
		DECLARE_HOOK(UReplicationGraph_ReplicateLists, void, void*, void*, void*, void*);
		DECLARE_HOOK(UShooterReplicationGraph_ReplicateActors, void, void*, void*, void*, void*, unsigned int);
		DECLARE_HOOK(AActor_CallPreReplication, void, UObject*, void*);
		DECLARE_HOOK(UActorChannel_ReplicateActor, long long, void*);

		// One element of a grid's map of actors: TTuple<AActor*, FCachedDynamicActorInfo> and the set's
		// two hash fields. Only the actor is read.
		struct GridElement
		{
			UObject* actor;
			char info[56];
		};
		static_assert(sizeof(GridElement) == 64);
		using GridActors = TSparseArray<GridElement>;   // a TMap is its set's sparse array, then the hash

		// Counts what a grid just walked. The time it takes is reported as overhead, not as
		// replication. Never throws.
		inline void CountGrid(const UObject* grid) noexcept
		{
			if (!Recording() || grid == nullptr || g_grid_actors == 0)
				return;
			const Prof::Ticks start = Now();
			Prof::Recorder& recorder = *g_recorder;
			try
			{
				Prof::ReplicationCounts& counts = recorder.Replication();
				Prof::ReplicationCounts::Grid& totals = counts.grids[ClassOf(grid)];
				const auto& actors = *reinterpret_cast<const GridActors*>(reinterpret_cast<const char*>(grid) + g_grid_actors);
				totals.walked += static_cast<std::uint64_t>((std::max)(actors.Num(), 0));
				if (!std::exchange(totals.classes_counted, true))
				{
					for (int i = 0; i < actors.GetMaxIndex(); ++i)
					{
						const UClass* type = actors.IsAllocated(i) ? ClassOf(actors[i].actor) : nullptr;
						if (type == nullptr)
							continue;
						Prof::ReplicationCounts::ClassCount& entry = counts.classes[type];
						if (entry.actors++ == 0)
							entry.name = PathOf(type);
					}
				}
			}
			catch (...)
			{
				// Counting is extra: the engine carries on whatever happens here.
			}
			recorder.AddOverhead(Now() - start);
		}

		// The class of a graph node, which is what its time is grouped by.
		inline const UClass* NodeClass(const UObject* node) { return Recording() ? ClassOf(node) : nullptr; }

		bool __fastcall Hook_UNetReplicationGraphConnection_Prepare(void* connection)
		{
			const Scope scope(Prof::Kind::RepConnection, nullptr, nullptr);
			return UNetReplicationGraphConnection_Prepare_original(connection);
		}

		void __fastcall Hook_GridSpatialization2D_Prepare(UObject* node)
		{
			{
				const UClass* type = NodeClass(node);
				const Scope scope(Prof::Kind::RepGrid, type, type);
				GridSpatialization2D_Prepare_original(node);
			}
			CountGrid(node);   // after the walk, which drops the actors that are gone
		}

		void __fastcall Hook_GridSpatialization2D_Gather(UObject* node, void* parameters)
		{
			const UClass* type = NodeClass(node);
			const Scope scope(Prof::Kind::RepGather, type, type);
			GridSpatialization2D_Gather_original(node, parameters);
		}

		void __fastcall Hook_DormantSpatialGrid_Gather(UObject* node, void* parameters)
		{
			const UClass* type = NodeClass(node);
			const Scope scope(Prof::Kind::RepGather, type, type);
			DormantSpatialGrid_Gather_original(node, parameters);
		}

		void __fastcall Hook_StaggeredByDistance_Gather(UObject* node, void* parameters)
		{
			const UClass* type = NodeClass(node);
			const Scope scope(Prof::Kind::RepGather, type, type);
			StaggeredByDistance_Gather_original(node, parameters);
		}

		void __fastcall Hook_DefaultNode_Gather(UObject* node, void* parameters)
		{
			const UClass* type = NodeClass(node);
			const Scope scope(Prof::Kind::RepGather, type, type);
			DefaultNode_Gather_original(node, parameters);
		}

		void __fastcall Hook_TeamAlwaysRelevant_Gather(UObject* node, void* parameters)
		{
			const UClass* type = NodeClass(node);
			const Scope scope(Prof::Kind::RepGather, type, type);
			TeamAlwaysRelevant_Gather_original(node, parameters);
		}

		void __fastcall Hook_UReplicationGraph_ReplicateLists(void* graph, void* connection, void* gathered, void* viewers)
		{
			const Scope scope(Prof::Kind::RepSort, nullptr, nullptr);
			UReplicationGraph_ReplicateLists_original(graph, connection, gathered, viewers);
		}

		void __fastcall Hook_UShooterReplicationGraph_ReplicateActors(void* graph, void* connection, void* actor_infos, void* manager, unsigned int frame)
		{
			const Scope scope(Prof::Kind::RepSend, nullptr, nullptr);
			if (g_sorted_items != 0 && Recording())
			{
				const auto& sorted = *reinterpret_cast<const TArray<void*>*>(static_cast<const char*>(graph) + g_sorted_items);
				g_recorder->Replication().sorted += static_cast<std::uint64_t>((std::max)(sorted.Num(), 0));
			}
			UShooterReplicationGraph_ReplicateActors_original(graph, connection, actor_infos, manager, frame);
		}

		void __fastcall Hook_AActor_CallPreReplication(UObject* actor, void* driver)
		{
			const UClass* owner = Recording() ? ClassOf(actor) : nullptr;
			const Scope scope(Prof::Kind::RepPreUpdate, owner, owner);
			AActor_CallPreReplication_original(actor, driver);
		}

		long long __fastcall Hook_UActorChannel_ReplicateActor(void* channel)
		{
			const UClass* owner = Recording() ? ClassOf(PointerAt(channel, g_channel_actor)) : nullptr;
			const Scope scope(Prof::Kind::RepActor, owner, owner);
			return UActorChannel_ReplicateActor_original(channel);
		}

		// ----------------------------------------------------------------------------------------
		// Stages of the engine's frame. The world's timers run between the tick groups and the tickable
		// objects, but FTimerManager::Tick isn't hooked: captures end and plugins are unloaded inside
		// it (see the top of this file). They show up as the untimed time between those two.
		// ----------------------------------------------------------------------------------------

		DECLARE_HOOK(FTickTaskManager_StartFrame, void, void*, UWorld*, float, int, void*);
		DECLARE_HOOK(FTickTaskManager_EndFrame, void, void*);
		DECLARE_HOOK(FStartPhysicsTickFunction_ExecuteTick, void, void*, float, int, int, void*);
		DECLARE_HOOK(FEndPhysicsTickFunction_ExecuteTick, void, void*, float, int, int, void*);
		DECLARE_HOOK(UWorld_SendAllEndOfFrameUpdatesInternal, void, UWorld*, int);
		DECLARE_HOOK(UWorld_InternalUpdateStreamingState, void, UWorld*);
		DECLARE_HOOK(UWorld_UpdateLevelStreaming, void, UWorld*, void*);
		DECLARE_HOOK(UWorld_RemoveFromWorld, void, UWorld*, void*, bool, void*, unsigned int, void*);
		DECLARE_HOOK(UWorld_ResetAsyncTrace, void, UWorld*);
		DECLARE_HOOK(UWorld_FinishAsyncTrace, void, UWorld*);
		DECLARE_HOOK(UIpNetDriver_TickDispatch, void, void*, float);
		DECLARE_HOOK(UNetDriver_TickFlush, void, void*, float);
		DECLARE_HOOK(UIpConnection_Tick, void, void*, float);
		DECLARE_HOOK(UEngine_ConditionalCollectGarbage, void, void*);
		DECLARE_HOOK(Global_StaticTick, void, float, bool, float);
		DECLARE_HOOK(APrimalStructure_ProcessTreeQueue, void);
		DECLARE_HOOK(APrimalStructure_ProcessBulkCleanUpTreeKills, void);
		DECLARE_HOOK(FTSTicker_Tick, void, void*, float);
		DECLARE_HOOK(FTickTaskManager_RunTickGroup, void, void*, int, bool);
		DECLARE_HOOK(UEngine_UpdateTimeAndHandleMaxTickRate, void, void*);
		DECLARE_HOOK(APrimalWorldSettings_HandleDeferredTickActors, void, void*, float);
		DECLARE_HOOK(APrimalDinoAIController_Tick, void, UObject*, float);

		void __fastcall Hook_FTickTaskManager_StartFrame(void* manager, UWorld* world, float delta, int tick_type, void* levels)
		{
			const Scope scope(Prof::Kind::EngineStage, "ticks: gather and schedule");
			FTickTaskManager_StartFrame_original(manager, world, delta, tick_type, levels);
		}

		void __fastcall Hook_FTickTaskManager_EndFrame(void* manager)
		{
			const Scope scope(Prof::Kind::EngineStage, "ticks: end of the frame");
			FTickTaskManager_EndFrame_original(manager);
		}

		void __fastcall Hook_FStartPhysicsTickFunction_ExecuteTick(void* tick, float delta, int tick_type, int thread, void* completion)
		{
			const Scope scope(Prof::Kind::EngineStage, "physics: start");
			FStartPhysicsTickFunction_ExecuteTick_original(tick, delta, tick_type, thread, completion);
		}

		void __fastcall Hook_FEndPhysicsTickFunction_ExecuteTick(void* tick, float delta, int tick_type, int thread, void* completion)
		{
			const Scope scope(Prof::Kind::EngineStage, "physics: end");
			FEndPhysicsTickFunction_ExecuteTick_original(tick, delta, tick_type, thread, completion);
		}

		void __fastcall Hook_UWorld_SendAllEndOfFrameUpdatesInternal(UWorld* world, int location)
		{
			const Scope scope(Prof::Kind::EngineStage, "end-of-frame component updates");
			UWorld_SendAllEndOfFrameUpdatesInternal_original(world, location);
		}

		void __fastcall Hook_UWorld_InternalUpdateStreamingState(UWorld* world)
		{
			const Scope scope(Prof::Kind::EngineStage, "level streaming: what should be loaded");
			UWorld_InternalUpdateStreamingState_original(world);
		}

		void __fastcall Hook_UWorld_UpdateLevelStreaming(UWorld* world, void* timeout)
		{
			const Scope scope(Prof::Kind::EngineStage, "level streaming: load and unload");
			UWorld_UpdateLevelStreaming_original(world, timeout);
		}

		// Inside "load and unload". The transaction is a 4-byte struct passed by value.
		void __fastcall Hook_UWorld_RemoveFromWorld(UWorld* world, void* level, bool incremental, void* timeout, unsigned int transaction, void* streaming)
		{
			const Scope scope(Prof::Kind::EngineStage, "level streaming: take an area out of the world");
			UWorld_RemoveFromWorld_original(world, level, incremental, timeout, transaction, streaming);
		}

		void __fastcall Hook_UWorld_ResetAsyncTrace(UWorld* world)
		{
			const Scope scope(Prof::Kind::EngineStage, "async traces: collect");
			UWorld_ResetAsyncTrace_original(world);
		}

		void __fastcall Hook_UWorld_FinishAsyncTrace(UWorld* world)
		{
			const Scope scope(Prof::Kind::EngineStage, "async traces: start");
			UWorld_FinishAsyncTrace_original(world);
		}

		void __fastcall Hook_UIpNetDriver_TickDispatch(void* driver, float delta)
		{
			const Scope scope(Prof::Kind::EngineStage, "network: receive");
			UIpNetDriver_TickDispatch_original(driver, delta);
		}

		void __fastcall Hook_UNetDriver_TickFlush(void* driver, float delta)
		{
			const Scope scope(Prof::Kind::EngineStage, "network: replicate and send");
			UNetDriver_TickFlush_original(driver, delta);
		}

		void __fastcall Hook_UIpConnection_Tick(void* connection, float delta)
		{
			const Scope scope(Prof::Kind::EngineStage, "network: each player's connection");
			UIpConnection_Tick_original(connection, delta);
		}

		void __fastcall Hook_UEngine_ConditionalCollectGarbage(void* engine)
		{
			const Scope scope(Prof::Kind::EngineStage, "garbage collection: check");
			UEngine_ConditionalCollectGarbage_original(engine);
		}

		void __fastcall Hook_Global_StaticTick(float delta, bool full_time, float time_limit)
		{
			const Scope scope(Prof::Kind::EngineStage, "async loading");
			Global_StaticTick_original(delta, full_time, time_limit);
		}

		void __fastcall Hook_APrimalStructure_ProcessTreeQueue()
		{
			const Scope scope(Prof::Kind::EngineStage, "structures: work out what is still supported");
			APrimalStructure_ProcessTreeQueue_original();
		}

		void __fastcall Hook_APrimalStructure_ProcessBulkCleanUpTreeKills()
		{
			const Scope scope(Prof::Kind::EngineStage, "structures: destroy unsupported ones");
			APrimalStructure_ProcessBulkCleanUpTreeKills_original();
		}

		void __fastcall Hook_FTSTicker_Tick(void* ticker, float delta)
		{
			const Scope scope(Prof::Kind::EngineStage, "engine modules' own tickers");
			FTSTicker_Tick_original(ticker, delta);
		}

		// ETickingGroup, in order.
		inline constexpr const char* kTickGroupNames[] = {
			"tick group: before physics", "tick group: start physics", "tick group: during physics", "tick group: end physics",
			"tick group: after physics", "tick group: after everything else", "tick group: last", "tick group: newly spawned",
		};

		void __fastcall Hook_FTickTaskManager_RunTickGroup(void* manager, int group, bool block)
		{
			const Scope scope(Prof::Kind::TickGroup, group >= 0 && group < static_cast<int>(std::size(kTickGroupNames)) ? kTickGroupNames[group] : "tick group: other");
			FTickTaskManager_RunTickGroup_original(manager, group, block);
		}

		// Mostly sleeping, but the engine spends the last of the wait spinning: that part is counted as
		// the wait's CPU time.
		void __fastcall Hook_UEngine_UpdateTimeAndHandleMaxTickRate(void* engine)
		{
			const Scope scope(Prof::Kind::FrameWait, "waiting for the next frame");
			const Prof::Ticks before = Recording() ? ThreadCycles() : 0;
			UEngine_UpdateTimeAndHandleMaxTickRate_original(engine);
			const Prof::Ticks after = Recording() ? ThreadCycles() : 0;
			if (before != 0 && after > before)
				g_recorder->AddWaitCycles(after - before);
		}

		// The world settings actor ticks the AI of many creatures itself instead of leaving it to the
		// engine, so those ticks don't pass through FActorTickFunction. While it does, they are timed by
		// creature.
		void __fastcall Hook_APrimalWorldSettings_HandleDeferredTickActors(void* settings, float delta)
		{
			const Scope scope(Prof::Kind::EngineStage, "creature AI ticked by the world settings");
			const bool before = std::exchange(g_deferred_ticks, Recording());
			APrimalWorldSettings_HandleDeferredTickActors_original(settings, delta);
			g_deferred_ticks = before;
		}

		void __fastcall Hook_APrimalDinoAIController_Tick(UObject* controller, float delta)
		{
			if (!Recording() || !g_deferred_ticks)
			{
				APrimalDinoAIController_Tick_original(controller, delta);
				return;
			}
			const UObject* pawn = PointerAt(controller, g_controller_pawn);
			const UClass* type = ClassOf(pawn != nullptr ? pawn : controller);
			const Scope scope(Prof::Kind::DeferredTick, type, type);
			APrimalDinoAIController_Tick_original(controller, delta);
		}

		inline std::string UtcStamp()
		{
			const std::time_t now = std::time(nullptr);
			std::tm utc{};
			gmtime_s(&utc, &now);
			char buffer[32];
			std::strftime(buffer, sizeof(buffer), "%Y%m%d_%H%M%S", &utc);
			return buffer;
		}

		inline double QpcSeconds()
		{
			LARGE_INTEGER frequency{};
			LARGE_INTEGER counter{};
			QueryPerformanceFrequency(&frequency);
			QueryPerformanceCounter(&counter);
			return frequency.QuadPart > 0 ? static_cast<double>(counter.QuadPart) / static_cast<double>(frequency.QuadPart) : 0.0;
		}
	} // namespace Detail

	struct WriteResult
	{
		std::vector<std::string> files;   // written, full paths
		std::vector<std::string> problems;
	};

	// A finished capture, ready to be written. It holds no engine objects, only counts and names, so
	// Write() can run on any thread: a trace of many calls can take half a second to build.
	class Reports
	{
	public:
		Reports(std::unique_ptr<Prof::Recorder> recorder, const Prof::Report& report, std::string summary, std::string folder)
			: recorder_(std::move(recorder)), report_(report), summary_(std::move(summary)), folder_(std::move(folder)),
			  base_(folder_ + "/Profile_" + Detail::UtcStamp() + "_UTC")
		{
		}

		const std::string& Summary() const { return summary_; }

		WriteResult Write() const
		{
			WriteResult result;
			try
			{
				std::filesystem::create_directories(std::filesystem::u8path(folder_));
				WriteFile(base_ + ".txt", summary_, result);
				WriteFile(base_ + ".csv", Prof::FormatCsv(*recorder_, report_), result);
				if (!recorder_->WorstFrames().empty())
					WriteFile(base_ + "_slowest_frames.json", Prof::ChromeTrace(*recorder_, report_).dump(), result);
			}
			catch (const std::exception& error)
			{
				result.problems.push_back(std::string("writing the reports: ") + error.what());
			}
			return result;
		}

	private:
		static void WriteFile(const std::string& path, const std::string& text, WriteResult& result)
		{
			std::ofstream file(std::filesystem::u8path(path), std::ios::binary | std::ios::trunc);
			if (!file)
			{
				result.problems.push_back("cannot write " + path);
				return;
			}
			file << text;
			file.flush();
			if (!file)
				result.problems.push_back("error writing " + path);
			else
				result.files.push_back(path);
		}

		std::unique_ptr<Prof::Recorder> recorder_;
		Prof::Report report_;
		std::string summary_;
		std::string folder_;
		std::string base_;
	};

	// One capture. Making it installs the hooks (and throws, with nothing left installed, if one
	// can't be); Finish() or destroying it removes them. Make and destroy it on the game thread, and
	// make it from the plugin's own timer callback (PluginCallbacks.h explains why).
	class Capture
	{
	public:
		Capture(const Perf::Settings& settings, int seconds)
			: seconds_(seconds), summary_rows_(settings.profiler_summary_top)
		{
			Detail::g_game_thread = static_cast<DWORD>(*reinterpret_cast<const unsigned int*>(GetDataAddress("Global.GGameThreadId")));
			if (Detail::g_game_thread != GetCurrentThreadId())
				throw std::runtime_error("captures can only be started on the game thread");
			Detail::g_frame_counter = reinterpret_cast<const std::uint64_t*>(GetDataAddress("Global.GFrameCounter"));
			Detail::g_actor_target = GetAddress(static_cast<const void*>(nullptr), "FActorTickFunction.Target");
			Detail::g_component_target = GetAddress(static_cast<const void*>(nullptr), "FActorComponentTickFunction.Target");
			Detail::g_class = GetAddress(static_cast<const void*>(nullptr), "UObjectBase.ClassPrivate");

			start_qpc_ = Detail::QpcSeconds();
			start_ticks_ = Detail::Now();
			start_cycles_ = Detail::ThreadCycles();
			start_cpu_ms_ = Detail::ThreadCpuMs();
			started_ = std::chrono::steady_clock::now();

			Prof::Options options;
			options.worst_frames = settings.profiler_worst_frames;
			const double ticks_per_us = EstimateTicksPerMicrosecond();
			options.min_trace_event_ticks = static_cast<Prof::Ticks>(ticks_per_us * settings.profiler_trace_min_us);
			recorder_ = std::make_unique<Prof::Recorder>(options, start_ticks_);

			if (settings.profiler_plugins)
			{
				plugins_ = std::make_unique<PluginCallbacks<Detail::Scope>>(*recorder_);
				if (!plugins_->Problem().empty())
					plugin_note_ = "Plugin callbacks were not timed: " + plugins_->Problem() + "\n";
			}

			const bool stages = settings.profiler_replication && g_replication_checked;
			if (settings.profiler_replication && !stages)
				replication_note_ = "Replication stages were not timed: TimeReplicationStages was turned on after the plugin loaded; reload the plugin itself (not only its config)\n";
			auto stage_field = [stages](const char* name) { return stages ? GetAddress(static_cast<const void*>(nullptr), name) : DWORD64{ 0 }; };
			Detail::g_replication_driver = stage_field(kDriverField);
			Detail::g_sorted_items = stages ? stage_field(kSortedField) + stage_field(kSortedItemsField) : 0;
			Detail::g_grid_actors = stage_field(kGridActorsField);
			Detail::g_channel_actor = stage_field(kChannelActorField);
			// The actors are read only while the map still has the size this was written for.
			if (stages && stage_field(kGridNextField) - Detail::g_grid_actors != sizeof(TSet<int>))
			{
				Detail::g_grid_actors = 0;
				replication_note_ = "Actors in the replication grids were not counted: their layout changed with a game update\n";
			}
			recorder_->Replication().stages_timed = stages;

			const bool engine = settings.profiler_engine && g_engine_checked;
			if (settings.profiler_engine && !engine)
				engine_note_ = "Engine stages were not timed: TimeEngineStages was turned on after the plugin loaded; reload the plugin itself (not only its config)\n";
			Detail::g_controller_pawn = engine ? GetAddress(static_cast<const void*>(nullptr), kPawnField) : DWORD64{ 0 };
			Detail::g_deferred_ticks = false;

			using namespace Detail;
			hooks_.reserve(9 + std::size(kReplicationFunctions) + std::size(kEngineFunctions));
			hooks_.emplace_back(kActorTick, &Hook_FActorTickFunction_ExecuteTick, &FActorTickFunction_ExecuteTick_original);
			hooks_.emplace_back(kComponentTick, &Hook_FActorComponentTickFunction_ExecuteTick, &FActorComponentTickFunction_ExecuteTick_original);
			if (settings.profiler_events)
				hooks_.emplace_back(kProcessEvent, &Hook_UObject_ProcessEvent, &UObject_ProcessEvent_original);
			hooks_.emplace_back(kReplicate, &Hook_UNetDriver_ServerReplicateActors, &UNetDriver_ServerReplicateActors_original);
			hooks_.emplace_back(kCollect, &Hook_Global_CollectGarbage, &Global_CollectGarbage_original);
			hooks_.emplace_back(kTryCollect, &Hook_Global_TryCollectGarbage, &Global_TryCollectGarbage_original);
			hooks_.emplace_back(kPurge, &Hook_Global_IncrementalPurgeGarbage, &Global_IncrementalPurgeGarbage_original);
			hooks_.emplace_back(kNavigation, &Hook_UNavigationSystemV1_Tick, &UNavigationSystemV1_Tick_original);
			hooks_.emplace_back(kTickables, &Hook_FTickableGameObject_TickObjects, &FTickableGameObject_TickObjects_original);

			if (stages)
			{
				hooks_.emplace_back(kRepConnection, &Hook_UNetReplicationGraphConnection_Prepare, &UNetReplicationGraphConnection_Prepare_original);
				hooks_.emplace_back(kRepGrid, &Hook_GridSpatialization2D_Prepare, &GridSpatialization2D_Prepare_original);
				hooks_.emplace_back(kRepGatherGrid, &Hook_GridSpatialization2D_Gather, &GridSpatialization2D_Gather_original);
				hooks_.emplace_back(kRepGatherDormant, &Hook_DormantSpatialGrid_Gather, &DormantSpatialGrid_Gather_original);
				hooks_.emplace_back(kRepGatherStaggered, &Hook_StaggeredByDistance_Gather, &StaggeredByDistance_Gather_original);
				hooks_.emplace_back(kRepGatherDefault, &Hook_DefaultNode_Gather, &DefaultNode_Gather_original);
				hooks_.emplace_back(kRepGatherTeam, &Hook_TeamAlwaysRelevant_Gather, &TeamAlwaysRelevant_Gather_original);
				hooks_.emplace_back(kRepSort, &Hook_UReplicationGraph_ReplicateLists, &UReplicationGraph_ReplicateLists_original);
				hooks_.emplace_back(kRepSend, &Hook_UShooterReplicationGraph_ReplicateActors, &UShooterReplicationGraph_ReplicateActors_original);
				hooks_.emplace_back(kRepPreUpdate, &Hook_AActor_CallPreReplication, &AActor_CallPreReplication_original);
				hooks_.emplace_back(kRepActor, &Hook_UActorChannel_ReplicateActor, &UActorChannel_ReplicateActor_original);
			}

			if (engine)
			{
				hooks_.emplace_back(kStageGather, &Hook_FTickTaskManager_StartFrame, &FTickTaskManager_StartFrame_original);
				hooks_.emplace_back(kStageTickEnd, &Hook_FTickTaskManager_EndFrame, &FTickTaskManager_EndFrame_original);
				hooks_.emplace_back(kStagePhysicsStart, &Hook_FStartPhysicsTickFunction_ExecuteTick, &FStartPhysicsTickFunction_ExecuteTick_original);
				hooks_.emplace_back(kStagePhysicsEnd, &Hook_FEndPhysicsTickFunction_ExecuteTick, &FEndPhysicsTickFunction_ExecuteTick_original);
				hooks_.emplace_back(kStageComponents, &Hook_UWorld_SendAllEndOfFrameUpdatesInternal, &UWorld_SendAllEndOfFrameUpdatesInternal_original);
				hooks_.emplace_back(kStageStreamingState, &Hook_UWorld_InternalUpdateStreamingState, &UWorld_InternalUpdateStreamingState_original);
				hooks_.emplace_back(kStageStreaming, &Hook_UWorld_UpdateLevelStreaming, &UWorld_UpdateLevelStreaming_original);
				hooks_.emplace_back(kStageRemoveLevel, &Hook_UWorld_RemoveFromWorld, &UWorld_RemoveFromWorld_original);
				hooks_.emplace_back(kStageTracesStart, &Hook_UWorld_ResetAsyncTrace, &UWorld_ResetAsyncTrace_original);
				hooks_.emplace_back(kStageTracesEnd, &Hook_UWorld_FinishAsyncTrace, &UWorld_FinishAsyncTrace_original);
				hooks_.emplace_back(kStageReceive, &Hook_UIpNetDriver_TickDispatch, &UIpNetDriver_TickDispatch_original);
				hooks_.emplace_back(kStageSend, &Hook_UNetDriver_TickFlush, &UNetDriver_TickFlush_original);
				hooks_.emplace_back(kStageConnection, &Hook_UIpConnection_Tick, &UIpConnection_Tick_original);
				hooks_.emplace_back(kStageGarbageCheck, &Hook_UEngine_ConditionalCollectGarbage, &UEngine_ConditionalCollectGarbage_original);
				hooks_.emplace_back(kStageAsyncLoading, &Hook_Global_StaticTick, &Global_StaticTick_original);
				hooks_.emplace_back(kStageStructureTrees, &Hook_APrimalStructure_ProcessTreeQueue, &APrimalStructure_ProcessTreeQueue_original);
				hooks_.emplace_back(kStageStructureKills, &Hook_APrimalStructure_ProcessBulkCleanUpTreeKills, &APrimalStructure_ProcessBulkCleanUpTreeKills_original);
				hooks_.emplace_back(kStageCoreTicker, &Hook_FTSTicker_Tick, &FTSTicker_Tick_original);
				hooks_.emplace_back(kTickGroup, &Hook_FTickTaskManager_RunTickGroup, &FTickTaskManager_RunTickGroup_original);
				hooks_.emplace_back(kFrameWait, &Hook_UEngine_UpdateTimeAndHandleMaxTickRate, &UEngine_UpdateTimeAndHandleMaxTickRate_original);
				hooks_.emplace_back(kDeferredTicks, &Hook_APrimalWorldSettings_HandleDeferredTickActors, &APrimalWorldSettings_HandleDeferredTickActors_original);
				hooks_.emplace_back(kDinoAITick, &Hook_APrimalDinoAIController_Tick, &APrimalDinoAIController_Tick_original);
			}

			// Everything is installed: start recording. Nothing after this line throws.
			Detail::g_recorder = recorder_.get();
		}

		~Capture()
		{
			Stop();
			// hooks_ and plugins_ are declared last, so they are gone before the recorder.
		}

		Capture(const Capture&) = delete;
		Capture& operator=(const Capture&) = delete;

		int Seconds() const { return seconds_; }
		double Elapsed() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started_).count(); }
		bool Due() const { return Elapsed() >= static_cast<double>(seconds_); }
		std::uint64_t FramesSoFar() const { return recorder_ ? recorder_->FramesFinished() : 0; }

		// Stops recording, removes the hooks and hands over the reports for `folder`. Call it once.
		std::shared_ptr<const Reports> Finish(const std::string& folder)
		{
			const Prof::Ticks end_ticks = Detail::Now();
			const double end_qpc = Detail::QpcSeconds();
			const Prof::Ticks end_cycles = Detail::ThreadCycles();
			const double end_cpu_ms = Detail::ThreadCpuMs();
			Stop();

			Prof::Report report;
			report.seconds = end_qpc - start_qpc_;
			report.ticks_per_ms = report.seconds > 0.0 ? static_cast<double>(end_ticks - start_ticks_) / (report.seconds * 1000.0) : 0.0;
			const double cpu_ms = (start_cpu_ms_ >= 0.0 && end_cpu_ms >= start_cpu_ms_) ? end_cpu_ms - start_cpu_ms_ : -1.0;
			if (cpu_ms >= 0.0 && report.seconds > 0.0)
				report.thread_cpu_percent = 100.0 * cpu_ms / (report.seconds * 1000.0);
			// Thread cycles aren't guaranteed to tick at the clock's rate, so convert them with the CPU
			// time over the whole capture (needs enough of it to be accurate).
			if (cpu_ms >= 200.0 && start_cycles_ != 0 && end_cycles > start_cycles_)
				report.cycles_per_ms = static_cast<double>(end_cycles - start_cycles_) / cpu_ms;

			std::string summary = Prof::FormatSummary(*recorder_, report, summary_rows_) + plugin_note_ + replication_note_ + engine_note_;
			return std::make_shared<const Reports>(std::move(recorder_), report, std::move(summary), folder);
		}

	private:
		void Stop() noexcept
		{
			if (Detail::g_recorder == recorder_.get())
				Detail::g_recorder = nullptr;
			++Detail::g_generation;
			plugins_.reset(); // the plugins get their own callbacks back
			hooks_.clear();   // each guard disables its hook (and logs, never throws, if it can't)
		}

		// A rough tick rate for the trace threshold only; the reports use the real calibration.
		static double EstimateTicksPerMicrosecond()
		{
			const double q0 = Detail::QpcSeconds();
			const Prof::Ticks t0 = Detail::Now();
			double q1 = q0;
			while (q1 - q0 < 0.002)
				q1 = Detail::QpcSeconds();
			const Prof::Ticks t1 = Detail::Now();
			return static_cast<double>(t1 - t0) / ((q1 - q0) * 1e6);
		}

		int seconds_ = 60;
		int summary_rows_ = 15;
		double start_qpc_ = 0.0;
		Prof::Ticks start_ticks_ = 0;
		Prof::Ticks start_cycles_ = 0;
		double start_cpu_ms_ = -1.0;
		std::chrono::steady_clock::time_point started_;
		std::unique_ptr<Prof::Recorder> recorder_;
		std::string plugin_note_;
		std::string replication_note_;
		std::string engine_note_;
		std::unique_ptr<PluginCallbacks<Detail::Scope>> plugins_;
		std::vector<PluginGuards::HookGuard> hooks_;   // last: removed first
	};
} // namespace Profiler
