#pragma once

#include <ichor/Assert.h>
#include <ichor/DependencyManager.h>
#include <ichor/stl/RealtimeMutex.h>
#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace Ichor {
    class CommunicationChannel {
    public:
        void addManager(DependencyManager* manager) {
            std::unique_lock l(_mutex);
            manager->setCommunicationChannel(this);
            auto receiver = std::make_shared<Receiver>();
            for(auto &slot : receiver->slots) {
                slot.manager = manager;
            }
            _receivers.try_emplace(manager->getId(), std::move(receiver));
        }

        /// Events aren't pushed to manager anymore once this returns
        void removeManager(DependencyManager *manager) {
            std::shared_ptr<Receiver> receiver{};
            {
                std::unique_lock l(_mutex);
                manager->clearCommunicationChannel();
                if(auto node = _receivers.extract(manager->getId()); !node.empty()) {
                    receiver = std::move(node.mapped());
                }
            }
            if(receiver) {
                // Another thread can have looked it up before that and still be pushing
                for(auto &slot : receiver->slots) {
                    std::unique_lock l(slot.mutex);
                    slot.manager = nullptr;
                }
            }
        }

        template <typename EventT, typename... Args>
        requires Derived<EventT, Event>
        void broadcastEvent(DependencyManager &originatingManager, Args&&... args) {
            // By id instead of copying all of them, which would allocate memory
            uint64_t id{};
            while(auto const receiver = firstReceiverFrom(id)) {
                id = receiver->first + 1;
                if(receiver->first != originatingManager.getId()) {
                    // Every manager gets its own copy, forwarding would move the arguments into the first one
                    (void)pushTo<EventT>(*receiver->second, args...);
                }
            }
        }

        template <typename EventT, typename... Args>
        requires Derived<EventT, Event>
        void sendEventTo(uint64_t id, Args&&... args) {
            auto const receiver = firstReceiverFrom(id);

            if(!receiver || receiver->first != id || !pushTo<EventT>(*receiver->second, std::forward<Args>(args)...)) {
#if ICHOR_EXCEPTIONS_ENABLED
                throw std::runtime_error("Couldn't find manager");
#else
                ICHOR_ASSERT_ALWAYS(false, "sendEventTo() couldn't find manager {}", id);
#endif
            }
        }
    private:
        /// A manager to push to. A mutex is held while pushing instead of counting the pushes, so that a thread that waits to remove the manager
        /// lends its priority to the one that is pushing. There are a few, so that threads that push at the same time rarely wait for each other.
        struct Receiver final {
            struct alignas(64) Slot final { // not on the same cache line
                v1::RealtimeMutex mutex{}; // guards manager
                DependencyManager *manager{}; // nullptr once removed
            };
            std::array<Slot, 8> slots{};
        };

        /// Threads take turns in getting a slot, the first ones all have their own
        [[nodiscard]] static size_t slotOfThisThread() noexcept {
            static std::atomic<size_t> threads{};
            thread_local size_t const slot = threads.fetch_add(1, std::memory_order_relaxed);
            return slot;
        }

        /// The one with the lowest id that is at least id
        [[nodiscard]] tl::optional<std::pair<uint64_t, std::shared_ptr<Receiver>>> firstReceiverFrom(uint64_t id) {
            std::unique_lock l(_mutex);
            auto const it = _receivers.lower_bound(id);
            if(it == _receivers.end()) {
                return tl::nullopt;
            }
            return std::pair{it->first, it->second};
        }

        /// \return false if it was removed in the meantime
        template <typename EventT, typename... Args>
        [[nodiscard]] static bool pushTo(Receiver &receiver, Args&&... args) {
            auto &slot = receiver.slots[slotOfThisThread() % receiver.slots.size()];
            std::unique_lock l(slot.mutex);
            if(slot.manager == nullptr) {
                return false;
            }
            slot.manager->getEventQueue().template pushEvent<EventT>(std::forward<Args>(args)...);
            return true;
        }

        std::map<uint64_t, std::shared_ptr<Receiver>> _receivers{}; // key = id of the manager
        v1::RealtimeMutex _mutex{}; // guards _receivers
    };
}
