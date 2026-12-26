#pragma once

// Times the tick and timer callbacks other plugins registered with AsaApi, for the profiler.
//
// AsaApi keeps every callback in a list with its ID and the DLL that registered it, but offers no way
// to read that list. PluginCallbacks finds it in the object behind AsaApi::GetCommands() and, for the
// length of a capture, puts a timed wrapper in place of each callback. Destroying it (or Stop()) puts
// the originals back.
//
// The list's layout is AsaApi's own business and may change, so nothing is taken on trust: before
// anything is replaced, a callback of our own is registered through the public API and has to turn up
// at the expected place with its ID and our DLL's handle. If it doesn't, no callback is touched and
// Problem() says so; the rest of the profiler works without this. Only the fields every AsaApi since
// 2026-07-28 starts its records with are used (later versions added more behind them).
//
// Rules this relies on:
//   - Make it on the game thread from ServerPerformance's own timer callback. AsaApi runs callbacks one
//     after the other, so no other plugin's callback is running then, and none is replaced while it runs.
//   - The wrapper owns the original. When a plugin removes its callback or is unloaded during a
//     capture, AsaApi destroys the wrapper and the original goes with it, while its DLL is still loaded.
//     This side keeps weak references only.
//   - Stopping is safe at any time on the game thread, also from inside a wrapped callback: the
//     original is copied back, and the running wrapper keeps its own until it returns.

#include <ICommands.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "PluginGuards.h"
#include "ProfileLogic.h"

namespace Profiler
{
	// ScopeType times one call: constructed with (kind, key) before it, destroyed after it.
	template <class ScopeType>
	class PluginCallbacks
	{
	public:
		// Adds an entry to `recorder` for every callback found and wraps it. Never throws for a layout
		// it doesn't know (see Problem()); out of memory can throw, with everything already put back.
		explicit PluginCallbacks(Prof::Recorder& recorder)
		{
			try
			{
				Lists lists;
				if (!Find(lists))
				{
					problem_ = "this AsaApi version keeps its callbacks somewhere else";
					return;
				}
				WrapAll(*lists.ticks, Prof::Kind::PluginTick, recorder, ticks_);
				WrapAll(*lists.timers, Prof::Kind::PluginTimer, recorder, timers_);
			}
			catch (...)
			{
				Stop();   // the destructor doesn't run when a constructor throws
				throw;
			}
		}

		~PluginCallbacks() { Stop(); }

		PluginCallbacks(const PluginCallbacks&) = delete;
		PluginCallbacks& operator=(const PluginCallbacks&) = delete;

		// Puts every original back that is still registered. Safe to call twice.
		void Stop() noexcept
		{
			Restore(ticks_);
			Restore(timers_);
		}

		std::size_t Count() const { return ticks_.size() + timers_.size(); }
		const std::string& Problem() const { return problem_; }

	private:
		// The start of AsaApi's Commands::Command<T>.
		template <class Signature>
		struct Record
		{
			FString id;
			std::function<Signature> callback;
			HMODULE module;
		};
		template <class Signature>
		using List = std::vector<std::shared_ptr<Record<Signature>>>;

		using TickSignature = void(float);
		using TimerSignature = void();

		// AsaApi's Commands object: the vtable, then one list per type of registration.
		struct CommandsLayout
		{
			void* vtable;
			List<void()> chat, console, rcon;   // element types don't matter here, they are never used
			List<TickSignature> ticks;
			List<TimerSignature> timers;
		};

		struct Lists
		{
			List<TickSignature>* ticks = nullptr;
			List<TimerSignature>* timers = nullptr;
		};

		template <class Signature>
		struct Original
		{
			std::function<Signature> call;
			Prof::Kind kind = Prof::Kind::Count;
			const void* key = nullptr;
		};

		template <class Signature>
		struct Wrapped
		{
			std::weak_ptr<Record<Signature>> record;
			std::weak_ptr<Original<Signature>> original;
		};

		static bool Readable(const void* address, std::size_t size)
		{
			auto at = reinterpret_cast<std::uintptr_t>(address);
			if (at == 0 || at % alignof(void*) != 0)
				return false;
			const std::uintptr_t end = at + size;
			while (at < end)
			{
				MEMORY_BASIC_INFORMATION info{};
				if (VirtualQuery(reinterpret_cast<const void*>(at), &info, sizeof(info)) == 0 || info.State != MEM_COMMIT
					|| (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
					return false;
				at = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
			}
			return true;
		}

		static HMODULE ThisModule()
		{
			static const int inside = 0;
			HMODULE module = nullptr;
			GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(&inside), &module);
			return module;
		}

		// True if `list` really is the list the probe was just added to: its last record has the probe's ID
		// and was registered by this DLL. Reads raw words first, so a wrong guess can't crash.
		template <class Signature>
		static bool EndsWithProbe(const List<Signature>& list, const FString& probe)
		{
			constexpr std::size_t kMaxCallbacks = 10000;
			struct Pointers { std::uintptr_t first, last, end; };
			static_assert(sizeof(List<Signature>) == sizeof(Pointers), "std::vector is expected to be three pointers");
			using Item = std::shared_ptr<Record<Signature>>;
			static_assert(sizeof(Item) == 2 * sizeof(void*), "std::shared_ptr is expected to be two pointers");

			const auto& p = reinterpret_cast<const Pointers&>(list);
			if (p.first == 0 || p.last <= p.first || p.end < p.last || (p.last - p.first) % sizeof(Item) != 0
				|| (p.last - p.first) / sizeof(Item) > kMaxCallbacks
				|| !Readable(reinterpret_cast<const void*>(p.first), p.last - p.first))
				return false;

			const void* const last = *reinterpret_cast<const void* const*>(p.last - sizeof(Item));
			if (!Readable(last, sizeof(Record<Signature>)))
				return false;
			// The ID is a TArray: pointer, length, capacity. Compare it by hand before using it as an FString.
			struct Text { const TCHAR* data; std::int32_t length, capacity; };
			static_assert(sizeof(FString) == sizeof(Text), "FString is expected to be a pointer and two integers");
			const auto& found = *static_cast<const Text*>(last);
			const auto& wanted = reinterpret_cast<const Text&>(probe);
			if (found.length != wanted.length || found.length <= 0 || found.capacity < found.length
				|| !Readable(found.data, static_cast<std::size_t>(found.length) * sizeof(TCHAR)))
				return false;
			for (std::int32_t i = 0; i < found.length; ++i)
				if (found.data[i] != wanted.data[i])
					return false;
			return static_cast<const Record<Signature>*>(last)->module == ThisModule();
		}

		static bool Find(Lists& lists)
		{
			auto* const commands = reinterpret_cast<CommandsLayout*>(&AsaApi::GetCommands());
			if (!Readable(commands, sizeof(CommandsLayout)))
				return false;

			// Registered through the public API and gone again when this function returns.
			const FString probe(PROJECT_NAME ".ProfilerProbe");
			const auto tick = PluginGuards::TickCallback(probe, [](float) {});
			const auto timer = PluginGuards::TimerCallback(probe, [] {});
			if (!EndsWithProbe(commands->ticks, probe) || !EndsWithProbe(commands->timers, probe))
				return false;
			lists.ticks = &commands->ticks;
			lists.timers = &commands->timers;
			return true;
		}

		static std::string ModuleName(HMODULE module)
		{
			char path[MAX_PATH]{};
			const DWORD length = module != nullptr ? GetModuleFileNameA(module, path, MAX_PATH) : 0;
			return Prof::ModuleLabel(std::string(path, length));
		}

		template <class Signature>
		void WrapAll(List<Signature>& list, Prof::Kind kind, Prof::Recorder& recorder, std::vector<Wrapped<Signature>>& wrapped)
		{
			const HMODULE self = ThisModule();
			wrapped.reserve(list.size());
			for (const std::shared_ptr<Record<Signature>>& record : list)
			{
				// Our own timer callback is the one running right now, so it is left alone.
				if (!record || !record->callback || record->module == self)
					continue;

				const std::string plugin = ModuleName(record->module);
				bool created = false;
				const std::uint32_t entry = recorder.Index(kind, record.get(), created);
				recorder.SetName(entry, plugin + ": " + record->id.ToString());
				recorder.SetPlugin(entry, plugin);

				auto original = std::make_shared<Original<Signature>>();
				original->call = record->callback;
				original->kind = kind;
				original->key = record.get();
				std::function<Signature> wrapper = MakeWrapper(original);
				wrapped.push_back({ record, original });   // capacity is reserved
				record->callback = std::move(wrapper);
			}
		}

		// The wrapper may be destroyed while it runs (its plugin removes the callback, or the capture is
		// stopped, from inside it), so it works from a copy of its pointer and doesn't touch itself after.
		static std::function<TickSignature> MakeWrapper(const std::shared_ptr<Original<TickSignature>>& original)
		{
			return [original](float delta)
			{
				const std::shared_ptr<Original<TickSignature>> keep = original;
				const ScopeType scope(keep->kind, keep->key);
				keep->call(delta);
			};
		}

		static std::function<TimerSignature> MakeWrapper(const std::shared_ptr<Original<TimerSignature>>& original)
		{
			return [original]
			{
				const std::shared_ptr<Original<TimerSignature>> keep = original;
				const ScopeType scope(keep->kind, keep->key);
				keep->call();
			};
		}

		template <class Signature>
		static void Restore(std::vector<Wrapped<Signature>>& wrapped) noexcept
		{
			for (const Wrapped<Signature>& item : wrapped)
			{
				const std::shared_ptr<Record<Signature>> record = item.record.lock();
				const std::shared_ptr<Original<Signature>> original = item.original.lock();
				// Either gone, or an empty callback: the plugin removed it during the capture.
				if (!record || !original || !record->callback)
					continue;
				try
				{
					std::function<Signature> copy = original->call;
					record->callback = std::move(copy);
				}
				catch (...)
				{
					// Out of memory. The wrapper stays and still calls the original, but it can't outlive this DLL.
					PluginGuards::Detail::LogError("{}: could not put a plugin callback back", PROJECT_NAME);
				}
			}
			wrapped.clear();
		}

		std::string problem_;
		std::vector<Wrapped<TickSignature>> ticks_;
		std::vector<Wrapped<TimerSignature>> timers_;
	};
} // namespace Profiler
