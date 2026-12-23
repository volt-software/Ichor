#pragma once

#include <ichor/services/logging/Logger.h>
#include <ichor/services/timer/ITimerFactory.h>
#include <ichor/dependency_management/IService.h>
#include <ichor/event_queues/IEventQueue.h>
#include <thread>

using namespace Ichor;
using namespace Ichor::v1;


struct IUsingTimerService {
};

class UsingTimerService final : public IUsingTimerService {
public:
    UsingTimerService(IService *self, IEventQueue *queue, ScopedServiceProxy<ILogger> logger, ScopedServiceProxy<ITimerFactory> timerFactory) : _logger(logger) {
            ICHOR_LOG_INFO(_logger, "UsingTimerService started");
            auto timer = timerFactory->createTimer();
            timer.setChronoInterval(std::chrono::milliseconds(250));
            timer.setCallbackAsync([this, self, queue, timer]() -> AsyncGenerator<IchorBehaviour> {
                ICHOR_LOG_INFO(_logger, "Timer {} starting 'long' task", self->getServiceId());

                _timerTriggerCount++;
                for(uint32_t i = 0; i < 5; i++) {
                    //simulate long task
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    ICHOR_LOG_INFO(_logger, "Timer {} completed 'long' task {} times", timer.getTimerId(), i);
                    // let the event loop handle everything that is more urgent, before going on with the next iteration.
                    co_yield {};
                }

                if(_timerTriggerCount == 2) {
                    queue->pushEvent<QuitEvent>(self->getServiceId());
                }

                ICHOR_LOG_INFO(_logger, "Timer {} completed 'long' task", self->getServiceId());
                co_return {};
            });
            timer.startTimer();

            // Due sooner after expiring than the long task, so it runs in between the iterations of that one.
            auto urgentTimer = timerFactory->createTimer();
            urgentTimer.setChronoInterval(std::chrono::milliseconds(50));
            urgentTimer.setDeadline(std::chrono::milliseconds(5));
            urgentTimer.setCallback([this, urgentTimer]() {
                ICHOR_LOG_INFO(_logger, "Timer {} completed urgent task", urgentTimer.getTimerId());
            });
            urgentTimer.startTimer();
    }
    UsingTimerService(const UsingTimerService&) = delete;
    UsingTimerService(UsingTimerService&&) = delete;
    UsingTimerService& operator=(const UsingTimerService&) = delete;
    UsingTimerService& operator=(UsingTimerService&&) = delete;
    ~UsingTimerService() {
        ICHOR_LOG_INFO(_logger, "UsingTimerService stopped");
    }

private:
    ScopedServiceProxy<ILogger> _logger{};
    uint64_t _timerTriggerCount{0};
};
