#include "Common.h"
#include <ichor/CommunicationChannel.h>
#include <ichor/event_queues/BaseEventQueue.h>
#include <array>
#include <latch>
#include <string>
#include <thread>
#include <vector>

namespace {
    struct BroadcastStringEvent final : public Event {
        BroadcastStringEvent(uint64_t _id, ServiceIdType _originatingService, Deadline _deadline, std::string _str) noexcept :
                Event(_id, _originatingService, _deadline), str(std::move(_str)) {}
        ~BroadcastStringEvent() final = default;

        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr std::string_view get_name() const noexcept final {
            return NAME;
        }
        [[nodiscard]] ICHOR_CONST_FUNC_ATTR constexpr NameHashType get_type() const noexcept final {
            return TYPE;
        }

        std::string str;
        static constexpr NameHashType TYPE = typeNameHash<BroadcastStringEvent>();
        static constexpr std::string_view NAME = typeName<BroadcastStringEvent>();
    };

    /// Never runs, only keeps the events pushed into it.
    struct RecordingQueue final : public BaseEventQueue {
        [[nodiscard]] bool empty() const final {
            return events.empty();
        }
        [[nodiscard]] uint64_t size() const final {
            return events.size();
        }
        [[nodiscard]] bool is_running() const noexcept final {
            return false;
        }
        [[nodiscard]] NameHashType get_queue_name_hash() const noexcept final {
            return typeNameHash<RecordingQueue>();
        }
        bool start(bool) final {
            return false;
        }
        [[nodiscard]] bool shouldQuit() final {
            return false;
        }
        void quit() final {
        }
        void pushEventInternal(std::unique_ptr<Event> &&event) final {
            events.push_back(std::move(event));
        }

        std::vector<std::unique_ptr<Event>> events;
    };
}

TEST_CASE("CommunicationChannelTests") {
    SECTION("broadcastEvent gives every other manager the arguments") {
        CommunicationChannel channel{};
        // A thread can have only one manager, which also has to be destroyed on that thread
        std::array<RecordingQueue *, 3> queues{};
        std::latch created{queues.size()};
        std::latch broadcasted{1};
        std::vector<std::thread> threads;
        threads.reserve(queues.size());
        for(RecordingQueue *&queuePtr : queues) {
            threads.emplace_back([&channel, &created, &broadcasted, &queuePtr]() {
                RecordingQueue queue;
                channel.addManager(&queue.getManager());
                queuePtr = &queue;
                created.count_down();
                broadcasted.wait();
            });
        }
        created.wait();

        // Longer than any small string buffer, so that a moved-from copy is empty
        std::string const str(100, 'b');
        channel.broadcastEvent<BroadcastStringEvent>(queues[0]->getManager(), ServiceIdType{1}, std::string{str});

        std::vector<std::vector<std::string>> received;
        for(RecordingQueue *queue : queues) {
            auto &strs = received.emplace_back();
            for(auto const &evt : queue->events) {
                if(evt->get_type() == BroadcastStringEvent::TYPE) {
                    strs.push_back(static_cast<BroadcastStringEvent const &>(*evt).str);
                }
            }
        }
        broadcasted.count_down();
        for(auto &t : threads) {
            t.join();
        }

        REQUIRE(received[0].empty());
        REQUIRE(received[1] == std::vector<std::string>{str});
        REQUIRE(received[2] == std::vector<std::string>{str});
    }

    SECTION("sendEventTo only reaches the given manager") {
        CommunicationChannel channel{};
        RecordingQueue queue;
        channel.addManager(&queue.getManager());
        auto const id = queue.getManager().getId();
        channel.sendEventTo<BroadcastStringEvent>(id, ServiceIdType{1}, "a");
        REQUIRE(queue.events.size() == 1);
        REQUIRE(static_cast<BroadcastStringEvent const &>(*queue.events[0]).str == "a");
#if ICHOR_EXCEPTIONS_ENABLED
        REQUIRE_THROWS(channel.sendEventTo<BroadcastStringEvent>(id + 1, ServiceIdType{1}, "b"));
        REQUIRE_THROWS(channel.sendEventTo<BroadcastStringEvent>(id - 1, ServiceIdType{1}, "b"));
        channel.removeManager(&queue.getManager());
        REQUIRE_THROWS(channel.sendEventTo<BroadcastStringEvent>(id, ServiceIdType{1}, "b"));
#endif
        REQUIRE(queue.events.size() == 1);
    }

    SECTION("a manager doesn't get events anymore once it is removed") {
        CommunicationChannel channel{};
        std::atomic<bool> stop{};
        std::atomic<uint64_t> pushed{};
        std::atomic<bool> pushedAfterRemoval{};
        struct GuardedQueue final : public BaseEventQueue {
            [[nodiscard]] bool empty() const final { return true; }
            [[nodiscard]] uint64_t size() const final { return 0; }
            [[nodiscard]] bool is_running() const noexcept final { return false; }
            [[nodiscard]] NameHashType get_queue_name_hash() const noexcept final { return typeNameHash<GuardedQueue>(); }
            bool start(bool) final { return false; }
            [[nodiscard]] bool shouldQuit() final { return false; }
            void quit() final {}
            void pushEventInternal(std::unique_ptr<Event> &&) final {
                // Long enough for the manager to be removed while pushing
                std::this_thread::sleep_for(200us);
                if(removed.load(std::memory_order_acquire)) {
                    *pushedAfterRemoval = true;
                }
                pushed->fetch_add(1, std::memory_order_relaxed);
            }
            std::atomic<bool> removed{};
            std::atomic<uint64_t> *pushed{};
            std::atomic<bool> *pushedAfterRemoval{};
        };

        // The one that broadcasts
        RecordingQueue origin;
        channel.addManager(&origin.getManager());
        // More than there are slots
        std::vector<std::thread> pushers;
        pushers.reserve(10);
        for(int i = 0; i < 10; i++) {
            pushers.emplace_back([&]() {
                while(!stop) {
                    channel.broadcastEvent<BroadcastStringEvent>(origin.getManager(), ServiceIdType{1}, "a");
                }
            });
        }
        std::thread owner([&]() {
            for(int i = 0; i < 50; i++) {
                GuardedQueue queue;
                queue.pushed = &pushed;
                queue.pushedAfterRemoval = &pushedAfterRemoval;
                auto const before = pushed.load();
                channel.addManager(&queue.getManager());
                auto const start = std::chrono::steady_clock::now();
                while(pushed.load() < before + 10 && std::chrono::steady_clock::now() - start < 10s) {
                    std::this_thread::yield();
                }
                channel.removeManager(&queue.getManager());
                queue.removed.store(true, std::memory_order_release);
                // So that one that is still pushing finds out, instead of using a destroyed queue
                std::this_thread::sleep_for(1ms);
                Ichor::v1::Detail::_local_dm = nullptr;
            }
        });
        owner.join();
        stop = true;
        for(auto &t : pushers) {
            t.join();
        }

        REQUIRE(pushed > 500);
        REQUIRE_FALSE(pushedAfterRemoval);
    }
}
