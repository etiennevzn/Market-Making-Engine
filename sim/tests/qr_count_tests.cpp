#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "Exchange.h"
#include "QueueReactiveTraders.h"
#include "Simulator.h"

// Tests of QueueReactiveConfig::countOtherOrders: the flow sees the orders of the other participants.

namespace {

constexpr ParticipantId kOther = 7;

OrderPointer Limit(OrderId id, Side side, Price price, Quantity quantity){
    return std::make_shared<Order>(OrderType::GoodTillCancel, id, side, price, quantity, kOther);
}

struct EventRecord{
    SimTime time;
    Side side;
    int level;
    QrEventType type;
    int sizeAfter;
    bool operator==(const EventRecord&) const = default;
};

std::vector<EventRecord> RecordEvents(bool countOtherOrders, double seconds){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveConfig config;
    config.seed = 17;
    config.theta = 0.7;
    config.thetaReinit = 0.85;
    config.countOtherOrders = countOtherOrders;
    QueueReactiveTraders flow{simulator, exchange, config};
    std::vector<EventRecord> events;
    flow.SetEventListener([&](const QrEvent& e){ events.push_back({e.time, e.side, e.level, e.type, e.sizeAfter}); });
    flow.Start();
    simulator.RunUntil(static_cast<SimTime>(seconds * kSecond));
    return events;
}

// Stationary distribution of the total size of a level-2 queue (no market orders there) holding `foreign` units of
// another participant: births lambdaL(n), deaths lambdaC(n) * (n - foreign) / n, for n >= foreign.
std::vector<double> StationaryWithForeignUnits(const QueueIntensityParams& params, int foreign, int nMax){
    std::vector<double> pi(static_cast<std::size_t>(nMax + 1), 0.0);
    pi[static_cast<std::size_t>(foreign)] = 1.0;
    for(int n = foreign; n < nMax; ++n){
        const double death = params.Cancel(n + 1) * static_cast<double>(n + 1 - foreign) / static_cast<double>(n + 1);
        pi[static_cast<std::size_t>(n + 1)] = pi[static_cast<std::size_t>(n)] * params.Limit(n) / death;
    }
    double sum = 0.0;
    for(const double p : pi) sum += p;
    for(double& p : pi) p /= sum;
    return pi;
}

struct Comparison{
    double meanSimulated;
    double meanTheory;
    double totalVariation;
};

Comparison CompareWithForeignUnits(std::uint64_t seed, int foreign, double seconds, bool countOtherOrders){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveConfig config;
    config.seed = seed;
    config.countOtherOrders = countOtherOrders;   // Model I: the window never moves
    QueueReactiveTraders flow{simulator, exchange, config};

    const OrderId foreignId = exchange.NextOrderId();
    exchange.Submit(Limit(foreignId, Side::Buy, flow.LevelPrice(Side::Buy, 2), static_cast<Quantity>(foreign) * config.aesVolume));
    flow.Start();
    simulator.RunUntil(static_cast<SimTime>(seconds * kSecond));
    EXPECT_TRUE(exchange.Book().Contains(foreignId)) << "the flow cancelled an order that is not its own";

    std::vector<double> occupancy = flow.OccupancyTime(Side::Buy, 2);
    double total = 0.0;
    for(const double t : occupancy) total += t;
    const std::vector<double> pi = StationaryWithForeignUnits(config.levels[1], foreign, config.nMax);
    occupancy.resize(pi.size(), 0.0);

    Comparison c{0.0, 0.0, 0.0};
    for(std::size_t n = 0; n < pi.size(); ++n){
        const double simulated = occupancy[n] / total;
        c.meanSimulated += static_cast<double>(n) * simulated;
        c.meanTheory += static_cast<double>(n) * pi[n];
        c.totalVariation += 0.5 * std::abs(simulated - pi[n]);
    }
    return c;
}

} // namespace

TEST(QrCountOtherOrders, WithoutOtherParticipantsTheFlowIsUnchanged){
    const std::vector<EventRecord> off = RecordEvents(false, 3000.0);
    const std::vector<EventRecord> on = RecordEvents(true, 3000.0);
    ASSERT_GT(off.size(), 1000u);
    EXPECT_TRUE(off == on);
}

TEST(QrCountOtherOrders, WholeQueueFollowsTheStationaryDistributionWithForeignUnits){
    // 5 foreign units at Q-2: the whole queue is a birth-death process with deaths lambdaC(n) * (n - 5) / n. Its mean is
    // about 44 units (vs ~12 without foreign units): the flow cancels its share only, so the queue builds up.
    // Over 8 seeds of 200 000 s: |mean - theory| <= 3.8 and TV 0.03 to 0.10 (the queue is long and moves slowly).
    const Comparison on = CompareWithForeignUnits(1, 5, 200'000.0, true);
    EXPECT_NEAR(on.meanSimulated, on.meanTheory, 5.0);
    EXPECT_LT(on.totalVariation, 0.12);

    // The test can tell: with a cancellation not reduced to the flow's share, the theory would be far from it.
    const QueueIntensityParams params = DefaultQueueIntensities()[1];
    const std::vector<double> reduced = StationaryWithForeignUnits(params, 5, 500);
    std::vector<double> full(reduced.size(), 0.0);   // deaths lambdaC(n), n >= 5
    full[5] = 1.0;
    for(std::size_t n = 5; n + 1 < full.size(); ++n)
        full[n + 1] = full[n] * params.Limit(static_cast<int>(n)) / params.Cancel(static_cast<int>(n + 1));
    double sum = 0.0;
    for(const double p : full) sum += p;
    double distance = 0.0;
    for(std::size_t n = 0; n < full.size(); ++n) distance += 0.5 * std::abs(full[n] / sum - reduced[n]);
    EXPECT_GT(distance, 0.5);
}

TEST(QrCountOtherOrders, AWallAtTheBestAskStopsThePriceGoingUp){
    // A huge order of another participant at Q1: with countOtherOrders the queue never empties, so the price never goes
    // above it; without, the flow ignores it and the price goes through.
    for(const bool countOtherOrders : {true, false}){
        Simulator simulator;
        Exchange exchange{simulator};
        QueueReactiveConfig config;
        config.seed = 3;
        config.theta = 1.0;
        config.countOtherOrders = countOtherOrders;
        QueueReactiveTraders flow{simulator, exchange, config};
        flow.Start();

        const Price wall = flow.LevelPrice(Side::Sell, 1);
        exchange.Submit(Limit(exchange.NextOrderId(), Side::Sell, wall, 1'000'000));
        Price highestAsk = wall;
        flow.SetPriceMoveListener([&](int, bool){ highestAsk = std::max(highestAsk, flow.LevelPrice(Side::Sell, 1)); });
        simulator.RunUntil(3600 * kSecond);

        EXPECT_GT(flow.PriceCounters().moves, 10u) << "countOtherOrders " << countOtherOrders;   // the price does move
        if(countOtherOrders) EXPECT_EQ(highestAsk, wall);
        else EXPECT_GT(highestAsk, wall);
    }
}

TEST(QrCountOtherOrders, RemovingTheLastOrderOfABestQueueMovesThePrice){
    // No flow event at all (no insertions: pi is a mass at 0, the book starts empty), so the only change is ours.
    QueueReactiveConfig config;
    config.theta = 1.0;
    for(auto& level : config.levels){
        level.limit = IntensityCurve{{{0, 0.0}}};
        level.cancel = IntensityCurve{{{1, 1.0}}};
        level.market = IntensityCurve{};
    }
    for(const bool countOtherOrders : {true, false}){
        config.countOtherOrders = countOtherOrders;
        Simulator simulator;
        Exchange exchange{simulator};
        QueueReactiveTraders flow{simulator, exchange, config};
        flow.Start();

        const OrderId id = exchange.NextOrderId();
        exchange.Submit(Limit(id, Side::Sell, flow.LevelPrice(Side::Sell, 1), 5));
        EXPECT_EQ(flow.TotalQueueSize(Side::Sell, 1), countOtherOrders ? 1 : 0);   // 5 lots: one started unit
        exchange.Cancel(id);   // the best ask is empty again: with theta = 1 the price goes up

        EXPECT_EQ(flow.PriceCounters().up, countOtherOrders ? 1u : 0u);
        EXPECT_EQ(flow.PriceCounters().down, 0u);
    }
}
