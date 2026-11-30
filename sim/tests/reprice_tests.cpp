#include <gtest/gtest.h>

#include "Exchange.h"
#include "NoiseTraders.h"
#include "Simulator.h"
#include "StatsCollector.h"

namespace {

struct RunResult{
    Price reference{};
    FlowCounters counters;
    double avgAbsMidError{};   // mean |mid - reference price|, in ticks
    std::size_t restingOrders{};
    bool bookIsConsistent{};
};

// Bids strictly descending, asks strictly ascending, no empty level, book not crossed.
bool IsConsistent(const Orderbook& book){
    const auto infos = book.GetOrderInfos();
    const auto& bids = infos.GetBids();
    const auto& asks = infos.GetAsks();

    for(std::size_t i = 0; i < bids.size(); ++i){
        if(bids[i].quantity_ == 0) return false;
        if(i > 0 && bids[i].price_ >= bids[i - 1].price_) return false;
    }
    for(std::size_t i = 0; i < asks.size(); ++i){
        if(asks[i].quantity_ == 0) return false;
        if(i > 0 && asks[i].price_ <= asks[i - 1].price_) return false;
    }
    return bids.empty() || asks.empty() || bids.front().price_ < asks.front().price_;
}

// 10 s of warm-up, then statistics until `seconds`.
RunResult RunNoise(const NoiseConfig& config, double seconds = 60.0){
    Simulator simulator;
    Exchange exchange{simulator};
    NoiseTraders noise{simulator, exchange, config};
    StatsCollector stats{simulator, exchange, 10 * kSecond, 100 * kMillisecond, [&noise]{ return noise.ReferencePrice(); }};

    noise.Start();
    stats.Start();

    const SimTime end = static_cast<SimTime>(seconds * static_cast<double>(kSecond));
    simulator.RunUntil(end);

    RunResult result;
    result.reference = noise.ReferencePrice();
    result.counters = noise.Counters();
    result.avgAbsMidError = stats.Summary(end).avgAbsMidError;
    result.restingOrders = exchange.Book().Size();
    result.bookIsConsistent = IsConsistent(exchange.Book());
    return result;
}

} // namespace

TEST(Requoting, DisabledByDefault){
    const RunResult result = RunNoise(NoiseConfig{});
    EXPECT_EQ(result.counters.requotedOrders, 0u);
}

// Switching the requoting on must not change the market itself (same jumps, same reference price),
// otherwise a comparison with and without requoting would compare two different markets.
TEST(Requoting, DoesNotChangeThePricePath){
    NoiseConfig config;
    config.seed = 42;

    const RunResult without = RunNoise(config);

    config.repriceProbability = 1.0;
    config.repriceDelaySec = 0.05;
    const RunResult with = RunNoise(config);

    EXPECT_GT(with.counters.requotedOrders, 100u);   // the requoting really ran, otherwise the test proves nothing
    EXPECT_EQ(without.counters.jumpsUp, with.counters.jumpsUp);
    EXPECT_EQ(without.counters.jumpsDown, with.counters.jumpsDown);
    EXPECT_EQ(without.reference, with.reference);
}

TEST(Requoting, ProbabilityControlsTheNumberOfRequotedOrders){
    NoiseConfig config;
    config.repriceDelaySec = 0.05;

    config.repriceProbability = 1.0;
    const std::uint64_t all = RunNoise(config).counters.requotedOrders;

    config.repriceProbability = 0.5;
    const std::uint64_t half = RunNoise(config).counters.requotedOrders;

    EXPECT_GT(half, 0u);
    EXPECT_LT(half, all);
}

TEST(Requoting, BookTracksTheTruePriceMuchBetter){
    NoiseConfig config;
    config.jumpSizeTicks = 3;
    config.meanLifetimeSec = 5.0;   // explicit: the test must not depend on the default value

    const double slowBook = RunNoise(config).avgAbsMidError;   // orders stay where they were posted

    config.repriceProbability = 1.0;
    config.repriceDelaySec = 0.05;
    const double reactiveBook = RunNoise(config).avgAbsMidError;

    EXPECT_LT(reactiveBook, 0.5 * slowBook);
}

TEST(Requoting, BookStaysConsistentAndBounded){
    NoiseConfig config;
    config.jumpSizeTicks = 3;
    config.repriceProbability = 1.0;
    config.repriceDelaySec = 0.05;
    config.informedProbability = 0.5;   // together with the informed flow

    const RunResult result = RunNoise(config, 120.0);

    EXPECT_TRUE(result.bookIsConsistent);
    EXPECT_LT(result.restingOrders, 5000u);   // requoted orders are replaced, not accumulated
}