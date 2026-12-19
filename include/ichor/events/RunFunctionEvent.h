#pragma once

#include <ichor/events/Event.h>
#include <ichor/ConstevalHash.h>
#include <ichor/coroutines/AsyncGenerator.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

namespace Ichor::v1::Detail {
    /// One run of a callback that can be called again before its previous run has finished, e.g. by a timer. The runs of one callback share a
    /// count of those that are suspended, which is only used on the thread of the event loop.
    class CallbackRun final {
    public:
        explicit CallbackRun(std::shared_ptr<uint64_t> suspendedRuns) noexcept : _suspendedRuns(std::move(suspendedRuns)) {}
        CallbackRun(CallbackRun const &) = delete;
        CallbackRun(CallbackRun &&) = delete;
        CallbackRun &operator=(CallbackRun const &) = delete;
        CallbackRun &operator=(CallbackRun &&) = delete;
        ~CallbackRun() {
            if(_suspended) {
                --*_suspendedRuns;
            }
        }

        /// This run counts until it is destroyed
        void setSuspended() noexcept {
            if(_suspendedRuns && !_suspended) {
                _suspended = true;
                ++*_suspendedRuns;
            }
        }

        [[nodiscard]] bool previousIsSuspended() const noexcept {
            return _suspendedRuns && *_suspendedRuns != 0;
        }

    private:
        std::shared_ptr<uint64_t> _suspendedRuns;
        bool _suspended{};
    };
}

namespace Ichor {
    struct RunFunctionEventAsync final : public Event {
        RunFunctionEventAsync(uint64_t _id, ServiceIdType _originatingService, uint64_t _priority, std::function<AsyncGenerator<IchorBehaviour>()> _fun, std::shared_ptr<uint64_t> _suspendedRuns = {}) noexcept : Event(_id, _originatingService, _priority), fun(std::move(_fun)), run(std::move(_suspendedRuns)) {}
        ~RunFunctionEventAsync() final = default;

        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr std::string_view get_name() const noexcept final {
            return NAME;
        }
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr NameHashType get_type() const noexcept final {
            return TYPE;
        }

        std::function<AsyncGenerator<IchorBehaviour>()> fun;
        v1::Detail::CallbackRun run;
        static constexpr NameHashType TYPE = typeNameHash<RunFunctionEventAsync>();
        static constexpr std::string_view NAME = typeName<RunFunctionEventAsync>();
    };

    struct RunFunctionEvent final : public Event {
        RunFunctionEvent(uint64_t _id, ServiceIdType _originatingService, uint64_t _priority, std::function<void()> _fun) noexcept : Event(_id, _originatingService, _priority), fun(std::move(_fun)) {}
        ~RunFunctionEvent() final = default;

        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr std::string_view get_name() const noexcept final {
            return NAME;
        }
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr NameHashType get_type() const noexcept final {
            return TYPE;
        }

        std::function<void()> fun;
        static constexpr NameHashType TYPE = typeNameHash<RunFunctionEvent>();
        static constexpr std::string_view NAME = typeName<RunFunctionEvent>();
    };
}
