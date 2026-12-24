#pragma once

#ifndef ICHOR_USE_LIBURING
#error "Ichor has not been compiled with io_uring support"
#endif

#include <ichor/event_queues/IIOUringQueue.h>
#include <ichor/ichor_liburing.h>
#include <ichor/ConstevalHash.h>
#include <ichor/stl/RealtimeMutex.h>
#include <array>
#include <memory>
#include <vector>
#include <atomic>
#include <span>
#include <thread>
#include <chrono>

namespace Ichor {
    namespace v1::Detail {
        /// What user_data of the entries made with IIOUringQueue::getSqeFor() points to. Instances are pooled by TemplateIOUringQueue,
        /// when the pool is exhausted the queue allocates more, which are then re-used through the same free list.
        struct UringRequest final {
            ServiceIdType serviceId{0};
            tl::optional<CompletionDeadline> completionDeadline{}; // none: call fun immediately
            UringCallback fun{};
            UringRequest *nextFree{};
        };

        template <uint32_t RingSize>
        struct UringRequestStorage {
            std::array<UringRequest, RingSize> _requests{};
        };

        /// Non-templated implementation of TemplateIOUringQueue, use TemplateIOUringQueue or IOUringQueue instead.
        class IOUringQueueBase : public IIOUringQueue {
        public:
            ~IOUringQueueBase() override;

            void pushEventInternal(std::unique_ptr<Event> &&event) final;
            void reserveEvents(uint64_t amount) final;

            [[nodiscard]] bool empty() const final;
            [[nodiscard]] uint64_t size() const final;
            [[nodiscard]] bool is_running() const noexcept final;
            [[nodiscard]] ICHOR_CONST_FUNC_ATTR NameHashType get_queue_name_hash() const noexcept final;

            /// Creates an io_uring event loop with a standard flagset and the ring size given as template parameter.
            /// \return
            [[nodiscard]] tl::optional<v1::NeverNull<io_uring*>> createEventLoop();
            /// Use given ring.
            /// \param loop ring, has to be created with the ring size given as template parameter
            /// \return false if ring doesn't support features required by Ichor, true otherwise
            bool useEventLoop(v1::NeverNull<io_uring*> loop);

            bool start(bool captureSigInt) final;
            [[nodiscard]] bool shouldQuit() final;
            void quit() final;

            [[nodiscard]] v1::NeverNull<io_uring*> getRing() noexcept final;
            [[nodiscard]] unsigned int getMaxEntriesCount() const noexcept final;

            [[nodiscard]] uint32_t sqeSpaceLeft() const noexcept final;
            [[nodiscard]] io_uring_sqe *getSqe() noexcept final;
            io_uring_sqe *getSqeFor(ServiceIdType serviceId, tl::optional<CompletionDeadline> deadline, UringCallback &&fun) noexcept final;

            void setRequestDeadline(uint64_t userData, RelativeDeadline deadline) noexcept final;

            void submitIfNeeded() final;
            void forceSubmit() final;
            void submitAndWait(uint32_t waitNr) final;

            [[nodiscard]] v1::Version getKernelVersion() const noexcept final;
            [[nodiscard]] tl::expected<IOUringBuf, v1::IOError> createProvidedBuffer(unsigned short entries, unsigned int entryBufferSize) noexcept final;

        protected:
            IOUringQueueBase(std::span<UringRequest> requests, uint64_t quitTimeoutMs, long long pollTimeoutNs, tl::optional<v1::Version> emulateKernelVersion);

        private:
            bool checkRingFlags(io_uring* ring);
            void shouldAddQuitEvent();
            [[nodiscard]] UringRequest *acquireRequest(ServiceIdType serviceId, tl::optional<CompletionDeadline> deadline, UringCallback &&fun) noexcept;
            /// Adds the events pushed from other threads to the events to handle
            void takeCrossThreadEvents();
            /// Whether the kernel has completions for us that it only makes available once asked, or has more than fit in the completion queue.
            /// Doesn't do a syscall. Only works for the former if the ring has IORING_SETUP_TASKRUN_FLAG.
            [[nodiscard]] bool kernelHasCompletions() const noexcept;
            /// Whether requests have waited long enough to be submitted, or there are completions to get. Doesn't do a syscall.
            [[nodiscard]] bool shouldEnterKernel() const noexcept;
            [[nodiscard]] bool hasBefore(std::chrono::steady_clock::time_point at) const noexcept final;
            /// Submits requests and gets completions. Waits for a completion if wait is true.
            void enterKernel(bool wait);
            /// A copy of a completion, to give its place in the completion queue back to the kernel before handling it
            struct Completion final {
                UringRequest *request{};
                int32_t res{};
                uint32_t flags{};
                Deadline deadline{}; // empty if it is handled immediately
            };
            /// Takes the completions there are from the ring and adds them to _completions, or calls their callback if that is immediate
            void takeCompletions();
            void handleCompletion(Completion const &completion);
            void releaseRequest(UringRequest *request) noexcept;
            /// Releases request if a completion with these flags is its last one. Returns whether it was.
            bool releaseIfLast(UringRequest *request, uint32_t completionFlags) noexcept;

#ifdef ICHOR_ENABLE_INTERNAL_URING_DEBUGGING
            void beforeSubmitDebug(unsigned int space);
            void afterSubmitDebug(int ret, unsigned int space);
#endif

            std::unique_ptr<io_uring> _eventQueue{};
            io_uring *_eventQueuePtr{};
            std::atomic<bool> _quit{false};
            std::atomic<bool> _initializedQueue{false};
            std::thread::id _threadId{};
            uint64_t _quitTimeoutMs{};
            unsigned int _entriesCount{};
            std::atomic<uint64_t> _pendingEvents{0};
            int _uringBufIdCounter{1};
            long long _pollTimeoutNs{};
            std::chrono::steady_clock::time_point _whenQuitEventWasSent{};
            std::atomic<bool> _quitEventSent{false};
            v1::Version _kernelVersion{};
            long int _pageSize{};
            // FIFO free list of requests, to make re-use of the same user_data for different requests as unlikely as possible
            UringRequest *_freeRequestsHead{};
            UringRequest *_freeRequestsTail{};
            // Requests allocated when the pool ran out. Owned here and put on the free list when released, instead of being freed,
            // so that their address (the user_data of a request) isn't handed out again right away, see _freeRequestsHead.
            std::vector<std::unique_ptr<UringRequest>> _overflowRequests;
            // Events pushed from other threads, in push order. IORING_OP_MSG_RING only wakes up the queue's thread instead of carrying
            // the event itself: with an IORING_SETUP_DEFER_TASKRUN target, messages are delivered through task_work, which runs
            // newest-first on kernels 6.2 - 6.10, so events sent as separate messages could be processed out of order.
            v1::RealtimeMutex _crossThreadEventsMutex{};
            std::vector<std::unique_ptr<Event>> _crossThreadEvents;
            std::vector<std::unique_ptr<Event>> _crossThreadEventsTaken; // empty, keeps its memory for the next time
            // Set by the first push after the queue's thread took the pending events, so that only that push sends a wake-up message.
            std::atomic<bool> _crossThreadWakeupPending{false};
            // The completions to handle, by deadline just like _events
            ByDeadline<Completion> _completions{};
            unsigned int _eventsSinceSubmit{};
            std::chrono::steady_clock::time_point _lastSubmit{};
            // Something is waiting to be submitted that shouldn't wait for a few more events
            bool _submitSoon{};
#ifdef ICHOR_ENABLE_INTERNAL_URING_DEBUGGING
            std::vector<std::pair<io_uring_op, uint64_t>> _debugOpcodes; // and user_data
#endif
        };
    }

    /// Provides an io_uring based queue, expects the running OS to have at least kernel 5.4, but multithreading support is only available from 5.18 and later.
    /// \tparam RingSize amount of entries in the submission queue of the ring. Also the amount of in-flight requests that are pre-allocated, more in-flight requests allocate additional ones.
    template <uint32_t RingSize>
    class TemplateIOUringQueue final : private v1::Detail::UringRequestStorage<RingSize>, public v1::Detail::IOUringQueueBase {
        static_assert(RingSize > 0, "RingSize cannot be 0");
        static_assert(RingSize <= 32768, "RingSize cannot be larger than 32768");
        static_assert((RingSize & (RingSize - 1)) == 0, "RingSize has to be a power of two");
    public:
        explicit TemplateIOUringQueue(uint64_t quitTimeoutMs = 5'000, long long pollTimeoutNs = 100'000'000, tl::optional<v1::Version> emulatedKernelVersion = {}) :
                IOUringQueueBase(this->_requests, quitTimeoutMs, pollTimeoutNs, emulatedKernelVersion) {}
        ~TemplateIOUringQueue() final = default;
    };

    using IOUringQueue = TemplateIOUringQueue<2048>;
}
