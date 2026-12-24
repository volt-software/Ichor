#pragma once

#include <ichor/event_queues/IEventQueue.h>
#include <ichor/DependencyManager.h>
#include <ichor/stl/SectionalPriorityQueue.h>
#include <chrono>
#include <memory>
#include <utility>

namespace Ichor {
    namespace v1::Detail {
        /// Things to handle by deadline, those with the same deadline in the order they got their id: ids increase.
        template <typename T>
        class ByDeadline final {
        public:
            void push(std::chrono::steady_clock::time_point at, uint64_t id, T &&value) {
                _heap.push(Entry{at, id, std::move(value)});
            }

            /// Removes the one with the earliest deadline. There has to be one.
            [[nodiscard]] T pop() {
                return std::move(_heap.pop().value);
            }

            /// Whether the first one goes before the first one of other. False if there is none.
            template <typename U>
            [[nodiscard]] bool goesBefore(ByDeadline<U> const &other) const noexcept {
                if(_heap.empty() || other._heap.empty()) {
                    return !_heap.empty();
                }
                return !isLater(_heap.top(), other._heap.top());
            }

            [[nodiscard]] bool hasBefore(std::chrono::steady_clock::time_point at) const noexcept {
                return !_heap.empty() && _heap.top().at < at;
            }

            [[nodiscard]] bool empty() const noexcept {
                return _heap.empty();
            }

            [[nodiscard]] uint64_t size() const noexcept {
                return static_cast<uint64_t>(_heap.size());
            }

            /// Calls fn(at, value) for all of them, which can change at. Takes linear time.
            template <typename Fn>
            void update(Fn &&fn) {
                _heap.update([&fn](Entry &entry) { fn(entry.at, entry.value); });
            }

            void reserve(uint64_t amount) {
                _heap.reserve(amount);
            }

            void clear() noexcept {
                // Destroying an event can push a new one
                while(!_heap.empty()) {
                    auto const values = std::exchange(_heap, {});
                }
            }

        private:
            template <typename U>
            friend class ByDeadline;

            struct Entry final {
                // Copied from the event, comparing would otherwise mostly be waiting for the memory of the events
                std::chrono::steady_clock::time_point at;
                uint64_t id{};
                T value;
            };
            [[nodiscard]] static bool isLater(auto const &lhs, auto const &rhs) noexcept {
                return lhs.at == rhs.at ? lhs.id > rhs.id : lhs.at > rhs.at;
            }
            struct IsLater final {
                [[nodiscard]] bool operator()(Entry const &lhs, Entry const &rhs) const noexcept {
                    return isLater(lhs, rhs);
                }
            };

            v1::SectionalPriorityQueue<Entry, IsLater> _heap{};
        };

        class EventsByDeadline final {
        public:
            void push(std::unique_ptr<Event> &&event) {
                auto const at = event->deadline.at;
                auto const id = event->id;
                _events.push(at, id, std::move(event));
            }

            [[nodiscard]] std::unique_ptr<Event> pop() {
                return _events.pop();
            }

            [[nodiscard]] bool hasBefore(std::chrono::steady_clock::time_point at) const noexcept {
                return _events.hasBefore(at);
            }

            [[nodiscard]] bool empty() const noexcept {
                return _events.empty();
            }

            [[nodiscard]] uint64_t size() const noexcept {
                return _events.size();
            }

            void reserve(uint64_t amount) {
                _events.reserve(amount);
            }

            void clear() noexcept {
                _events.clear();
            }

            [[nodiscard]] ByDeadline<std::unique_ptr<Event>> const &byDeadline() const noexcept {
                return _events;
            }

        private:
            ByDeadline<std::unique_ptr<Event>> _events{};
        };
    }

    /// What all queues have in common: the order in which they handle events, earliest deadline first. The queues themselves only differ in how
    /// they wait for something to happen.
    class BaseEventQueue : public IEventQueue {
    public:
        BaseEventQueue();
        ~BaseEventQueue() override = default;

        DependencyManager& getManager() override;
        [[nodiscard]] Deadline getCurrentDeadline() const noexcept final;
        [[nodiscard]] bool shouldYield() const noexcept final;

        /// Allocates memory for this many events that wait to be handled at the same time. With more than that pushing one can take longer, as all
        /// of those waiting are moved to a larger allocation. Allocating the events themselves is not included.
        /// Call this before start(), when no other thread can push events.
        virtual void reserveEvents(uint64_t amount);

    protected:
        void startDm();
        void processEvent(std::unique_ptr<Event> &evt);
        void stopDm();
        /// Has to be called at least every second or so while running, also without events
        void continueQuit();
        /// Whether there is something to handle that is due before at, or that the event loop has to look at to know. Queues that share _events with
        /// other threads or that have more than _events have to override this.
        [[nodiscard]] virtual bool hasBefore(std::chrono::steady_clock::time_point at) const noexcept;
        void addInternalServiceManager(std::unique_ptr<ILifecycleManager> svc);

        DependencyManager _dm;
        /// The events to handle. Not thread-safe, queues have to synchronize access themselves.
        v1::Detail::EventsByDeadline _events{};
        /// Of what is being handled now, if anything
        tl::optional<Deadline> _currentDeadline{};
    };
}
