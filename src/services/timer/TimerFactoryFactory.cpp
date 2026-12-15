#include <ichor/services/timer/TimerFactoryFactory.h>
#include <ichor/services/timer/Timer.h>
#include <atomic>

std::atomic<uint64_t> Ichor::v1::_timerIdCounter{1};

Ichor::Task<tl::expected<void, Ichor::StartError>> Ichor::v1::TimerFactoryFactory::start() {
    _tracker.start(this);

    co_return {};
}

Ichor::Task<void> Ichor::v1::TimerFactoryFactory::stop() {
    co_await _tracker.stop(getServiceId());

    co_return;
}

std::vector<Ichor::ServiceIdType> Ichor::v1::TimerFactoryFactory::getCreatedTimerFactoryIds() const noexcept {
    return _tracker.getCreatedTimerFactoryIds(getServiceId());
}
