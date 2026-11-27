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

// 3. Activer le flux informé ne change pas le chemin du prix de référence
TEST(InformedFlow, DoesNotChangeThePricePath){
    // TODO : deux runs avec la même graine, informedProbability = 0 puis 1,
    //        comparer ReferencePrice() à la fin et les compteurs de sauts
}