#include "Common.h"
#include "TestServices/UselessService.h"
#include <ichor/Uuid.h>
#include <ichor/event_queues/PriorityQueue.h>
#include <algorithm>
#include <array>
#include <vector>

using namespace Ichor;

static_assert(Uuid{.high = 1, .low = 2} == Uuid{.high = 1, .low = 2});
static_assert(Uuid{.high = 1, .low = 2} != Uuid{.high = 1, .low = 3});
static_assert(Uuid{.high = 1, .low = 9} < Uuid{.high = 2, .low = 0});

TEST_CASE("UuidTests: formats as 8-4-4-4-12 lowercase hexadecimal") {
    REQUIRE(fmt::format("{}", Uuid{.high = 0x0F8F'AD5B'D9CB'469Fu, .low = 0xA165'7086'7728'950Eu}) == "0f8fad5b-d9cb-469f-a165-70867728950e");
    // leading zeroes in every group
    REQUIRE(fmt::format("{}", Uuid{}) == "00000000-0000-0000-0000-000000000000");
    REQUIRE(fmt::format("{}", Uuid{.high = 0x0000'0001'0002'0003u, .low = 0x0004'0000'0000'0005u}) == "00000001-0002-0003-0004-000000000005");
    REQUIRE(fmt::format("{}", Uuid{.high = ~uint64_t{}, .low = ~uint64_t{}}) == "ffffffff-ffff-ffff-ffff-ffffffffffff");
}

TEST_CASE("UuidTests: random uuids are version 4, RFC 9562 variant") {
    for(int i = 0; i < 1'000; i++) {
        auto const id = v1::Detail::generateRandomUuid();
        // the version is the first hexadecimal digit of the third group, the variant the 2 most significant bits of the fourth
        REQUIRE(((id.high >> 12u) & 0xFu) == 4u);
        REQUIRE((id.low >> 62u) == 0b10u);
        auto const text = fmt::format("{}", id);
        REQUIRE(text[14] == '4');
        REQUIRE((text[19] == '8' || text[19] == '9' || text[19] == 'a' || text[19] == 'b'));
    }
}

TEST_CASE("UuidTests: random uuids are unique, also between threads") {
    constexpr size_t threadCount = 4;
    constexpr size_t perThread = 10'000;
    std::array<std::vector<Uuid>, threadCount> ids{};
    std::array<std::thread, threadCount> threads{};
    for(size_t t = 0; t < threadCount; t++) {
        threads[t] = std::thread([&ids, t]() {
            ids[t].reserve(perThread);
            for(size_t i = 0; i < perThread; i++) {
                ids[t].push_back(v1::Detail::generateRandomUuid());
            }
        });
    }
    for(auto &thread : threads) {
        thread.join();
    }

    std::vector<Uuid> all;
    for(auto &threadIds : ids) {
        all.insert(all.end(), threadIds.begin(), threadIds.end());
    }
    std::ranges::sort(all);
    REQUIRE(std::ranges::adjacent_find(all) == all.end());
    REQUIRE(all.size() == threadCount * perThread);
}

TEST_CASE("UuidTests: every service gets its own gid") {
    auto queue = std::make_unique<PriorityQueue>();
    auto &dm = queue->getManager();
    std::vector<Uuid> gids;
    gids.push_back(dm.createServiceManager<CoutFrameworkLogger, IFrameworkLogger>()->getServiceGid());
    gids.push_back(dm.createServiceManager<UselessService, IUselessService>()->getServiceGid());
    gids.push_back(dm.createServiceManager<UselessService, IUselessService>()->getServiceGid());

    std::ranges::sort(gids);
    REQUIRE(std::ranges::adjacent_find(gids) == gids.end());
    REQUIRE(std::ranges::find(gids, Uuid{}) == gids.end());
}
