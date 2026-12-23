#pragma once

#include <ichor/event_queues/IEventQueue.h>
#include <ichor/DependencyManager.h>
#include <ichor/stl/SectionalPriorityQueue.h>
#include <chrono>
#include <memory>
#include <utility>

namespace Ichor {
    namespace v1::Detail {
        /// Events by deadline, those with the same deadline in the order they were pushed: event ids increase.
        class EventsByDeadline final {
        public:
            void push(std::unique_ptr<Event> &&event) {
                auto const at = event->deadline.at;
                auto const id = event->id;
                _heap.push(Entry{at, id, std::move(event)});
            }

            /// Removes the event with the earliest deadline. There has to be one.
            [[nodiscard]] std::unique_ptr<Event> pop() {
                return std::move(_heap.pop().event);
            }

            [[nodiscard]] bool empty() const noexcept {
                return _heap.empty();
            }

            [[nodiscard]] uint64_t size() const noexcept {
                return static_cast<uint64_t>(_heap.size());
            }

            void clear() noexcept {
                // Destroying an event can push a new one
                while(!_heap.empty()) {
                    auto const events = std::exchange(_heap, {});
                }
            }

        private:
            struct Entry final {
                // Copied from the event, comparing would otherwise mostly be waiting for the memory of the events
                std::chrono::steady_clock::time_point at;
                uint64_t id;
                std::unique_ptr<Event> event;
            };
            struct IsLater final {
                [[nodiscard]] bool operator()(Entry const &lhs, Entry const &rhs) const noexcept {
                    return lhs.at == rhs.at ? lhs.id > rhs.id : lhs.at > rhs.at;
                }
            };

            v1::SectionalPriorityQueue<Entry, IsLater> _heap{};
        };
    }

    /// What all queues have in common: the order in which they handle events, earliest deadline first. The queues themselves only differ in how
    /// they wait for something to happen.
    class BaseEventQueue : public IEventQueue {
    public:
        BaseEventQueue();
        ~BaseEventQueue() override = default;

        DependencyManager& getManager() override;

    protected:
        void startDm();
        void processEvent(std::unique_ptr<Event> &evt);
        void stopDm();
        void addInternalServiceManager(std::unique_ptr<ILifecycleManager> svc);

        DependencyManager _dm;
        /// The events to handle. Not thread-safe, queues have to synchronize access themselves.
        v1::Detail::EventsByDeadline _events{};
    };
}
