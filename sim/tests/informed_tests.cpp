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

// 2. Avec proba 1 : chaque saut est précédé d'un ordre informé, dans la bonne direction
TEST(InformedFlow, EveryJumpIsAnticipatedInTheRightDirection){
    Simulator sim;
    Exchange ex{sim};
    NoiseConfig cfg;
    cfg.limitRatePerSide = 0;     // on isole le flux informé
    cfg.marketRatePerSide = 0;
    cfg.informedProbability = 1.0;
    cfg.jumpRate = 5.0;

    // TODO : poser un gros bid (9999) et un gros ask (10001), par exemple 1'000'000 d'unités chacun,
    //        pour que les ordres informés trouvent toujours de la liquidité

    NoiseTraders noise{sim, ex, cfg};
    noise.Start();
    sim.RunUntil(60 * kSecond);

    // TODO : informedBuys doit valoir jumpsUp ou jumpsUp + 1, et pareil pour les ventes.
    //        Pourquoi le "+ 1" possible ? (indice : l'ordre part AVANT le saut)
}

// 3. Activer le flux informé ne change pas le chemin du prix de référence
TEST(InformedFlow, DoesNotChangeThePricePath){
    // TODO : deux runs avec la même graine, informedProbability = 0 puis 1,
    //        comparer ReferencePrice() à la fin et les compteurs de sauts
}