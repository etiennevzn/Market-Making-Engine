#include <gtest/gtest.h>
#include "Simulator.h"
#include "Exchange.h"
#include "NoiseTraders.h"

//1. No informed orders
TEST(InformedFlow, DisabledByDefault){
    NoiseConfig config;
    Simulator simulator;
    Exchange exchange{simulator};
    NoiseTraders noise{simulator, exchange, config};
    
    noise.Start();
    simulator.RunUntil(30 * kSecond);

    //After a standard run, we should have a couple jumps but no informed trades
    EXPECT_EQ(noise.Counters().informedBuys, 0u);
    EXPECT_EQ(noise.Counters().informedSells, 0u);
    EXPECT_GT(noise.Counters().jumpsUp + noise.Counters().jumpsDown, 5u);
}

//2. Every jump is preceded by an informed trade
TEST(InformedFlow, EveryJumpIsAnticipatedInTheRightDirection){
    NoiseConfig config;
    Simulator simulator;
    Exchange exchange{simulator};
    config.limitRatePerSide = 0;     //Only informed orders 
    config.marketRatePerSide = 0;
    config.informedProbability = 1.0;
    config.jumpRate = 5.0;
    NoiseTraders noise{simulator, exchange, config};

    //We add a big bid and ask order in the book so that the informed orders will always
    //find liquidity 
    const OrderId idBuy = exchange.NextOrderId();
    exchange.Submit(std::make_shared<Order>(OrderType::GoodTillCancel, idBuy, Side::Buy, 9999, 1000000, Constants::NoParticipant));
    const OrderId idSell = exchange.NextOrderId();
    exchange.Submit(std::make_shared<Order>(OrderType::GoodTillCancel, idSell, Side::Sell, 10001, 1000000, Constants::NoParticipant));

    noise.Start();
    simulator.RunUntil(60 * kSecond);

    //The number of informed orders must be equal to the number of corresponding jumps 
    //or jumps + 1 (an order can be placed and the jump never happen because the simulation
    //runs out of time).
    const std::uint64_t informedTotal = noise.Counters().informedBuys + noise.Counters().informedSells;
    const std::uint64_t jumpsTotal = noise.Counters().jumpsUp + noise.Counters().jumpsDown;
    EXPECT_TRUE(informedTotal == jumpsTotal || informedTotal == jumpsTotal + 1);
}


namespace {

struct PathResult{
    Price reference{};
    std::uint64_t jumpsUp{};
    std::uint64_t jumpsDown{};
    std::uint64_t informedOrders{};
};

PathResult RunPath(double informedProbability){
    NoiseConfig config;
    config.seed = 42;
    config.informedProbability = informedProbability;

    Simulator simulator;
    Exchange exchange{simulator};
    NoiseTraders noise{simulator, exchange, config};

    noise.Start();
    simulator.RunUntil(60 * kSecond);

    const FlowCounters& counters = noise.Counters();
    return PathResult{noise.ReferencePrice(), counters.jumpsUp, counters.jumpsDown,
                      counters.informedBuys + counters.informedSells};
}

} // namespace

// 3. Activating informed orders should not change the market itself (number of jumps, reference price...)
TEST(InformedFlow, DoesNotChangeThePricePath){
    const PathResult without = RunPath(0.0);
    const PathResult with = RunPath(1.0);

    EXPECT_EQ(without.informedOrders, 0u);
    EXPECT_GT(with.informedOrders, 20u);   // We check the informed run went well, otherwise the test proves nothing

    // We compare the number of jumps and final reference price with and without informed orders:
    // they should be the same
    EXPECT_EQ(without.jumpsUp, with.jumpsUp);
    EXPECT_EQ(without.jumpsDown, with.jumpsDown);
    EXPECT_EQ(without.reference, with.reference);
}