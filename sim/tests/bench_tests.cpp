#include <gtest/gtest.h>

#include <cmath>
#include <stdexcept>
#include <vector>

#include "BenchStats.h"
#include "Exchange.h"
#include "Portfolio.h"
#include "Scenario.h"
#include "Simulator.h"

namespace {

OrderPointer Limit(OrderId id, Side side, Price price, Quantity quantity, ParticipantId participant = 0){
    return std::make_shared<Order>(OrderType::GoodTillCancel, id, side, price, quantity, participant);
}

ScenarioConfig QrScenario(std::uint64_t seed, double hours, Strategy strategy){
    ScenarioConfig config;
    config.market = Market::QueueReactive;
    config.noise.seed = seed;
    config.maker.strategy = strategy;
    config.maker.avellaneda.sigma = 0.164;
    config.maker.avellaneda.k = 2.81;
    config.maker.avellaneda.gamma = 0.3;
    config.warmupSeconds = 600.0;
    config.durationSeconds = hours * 3600.0;
    return config;
}

} // namespace

// ---------------------------------------------------------------- PnL decomposition

TEST(PnlDecomposition, HandCheckedExample){
    Simulator sim; Exchange ex{sim}; Portfolio pf{sim, ex};
    ex.Submit(Limit(100, Side::Buy, 98, 50));
    ex.Submit(Limit(101, Side::Sell, 102, 50));

    // Quotes priced from mid 100: our bid at 99 is hit for 10 -> spread 10 * (100 - 99) = 10.
    pf.SetQuoteMid(100.0);
    pf.RegisterOrder(1, Side::Buy, 10);
    ex.Submit(Limit(1, Side::Buy, 99, 10, 1));
    ex.Submit(Limit(102, Side::Sell, 99, 10));
    ASSERT_EQ(pf.Position(), 10);

    // The market goes up 5 ticks (bid 104 / ask 106). Quotes priced from mid 104: our ask at 105 is lifted for 4
    // -> spread 4 * (105 - 104) = 4, and the 10 units held earned 10 * (104 - 100) = 40.
    ex.Cancel(100);
    ex.Cancel(101);
    ex.Submit(Limit(103, Side::Buy, 104, 50));
    ex.Submit(Limit(104, Side::Sell, 106, 50));
    pf.SetQuoteMid(104.0);
    pf.RegisterOrder(2, Side::Sell, 4);
    ex.Submit(Limit(2, Side::Sell, 105, 4, 1));
    ex.Submit(Limit(105, Side::Buy, 105, 4));
    ASSERT_EQ(pf.Position(), 6);

    // At the end the mid is 105: the 6 units left earned 6 * (105 - 104) = 6 more.
    const PortfolioSummary s = pf.Summary();
    EXPECT_DOUBLE_EQ(s.spreadPnl, 14.0);
    EXPECT_DOUBLE_EQ(s.inventoryPnl, 46.0);
    EXPECT_DOUBLE_EQ(s.totalPnl, 60.0);   // cash -990 + 420, plus 6 * 105
}

TEST(PnlDecomposition, AddsUpToTheTotalPnlOnRealRuns){
    for(const Strategy strategy : {Strategy::Naive, Strategy::AvellanedaStoikov}){
        const PortfolioSummary p = RunScenario(QrScenario(3, 2.0, strategy)).portfolio;
        ASSERT_GT(p.fills, 100u);
        EXPECT_NEAR(p.spreadPnl + p.inventoryPnl, p.totalPnl, 1e-6 * (1.0 + std::abs(p.totalPnl)));
    }
    ScenarioConfig noise;   // also on the noise market
    noise.durationSeconds = 600.0;
    const PortfolioSummary p = RunScenario(noise).portfolio;
    ASSERT_GT(p.fills, 10u);
    EXPECT_NEAR(p.spreadPnl + p.inventoryPnl, p.totalPnl, 1e-6 * (1.0 + std::abs(p.totalPnl)));
}

TEST(PnlDecomposition, QuotesAtTheTouchEarnAboutHalfATickPerUnit){
    // The naive market maker quotes at mid -/+ 0.5 tick (1-tick spread), or mid -/+ 1 tick (2-tick spread, rare).
    const PortfolioSummary p = RunScenario(QrScenario(4, 2.0, Strategy::Naive)).portfolio;
    const double perUnit = p.spreadPnl / static_cast<double>(p.volume);
    EXPECT_GE(perUnit, 0.5);
    EXPECT_LT(perUnit, 0.6);
}

// ---------------------------------------------------------------- risk measures

TEST(RiskMeasures, TimeAtTheInventoryLimit){
    Simulator sim; Exchange ex{sim}; Portfolio pf{sim, ex};
    pf.SetPositionLimit(10);
    ex.Submit(Limit(100, Side::Buy, 98, 100));
    ex.Submit(Limit(101, Side::Sell, 102, 100));
    pf.StartSampling(kSecond);   // the measure starts at t = 0

    // Buys 10 at t = 10 s (at the limit), sells 5 at t = 40 s (below it), measured until t = 100 s: 30 % of the time.
    sim.Schedule(10 * kSecond, [&]{
        pf.RegisterOrder(1, Side::Buy, 10);
        ex.Submit(Limit(1, Side::Buy, 99, 10, 1));
        ex.Submit(Limit(102, Side::Sell, 99, 10));
    });
    sim.Schedule(40 * kSecond, [&]{
        pf.RegisterOrder(2, Side::Sell, 5);
        ex.Submit(Limit(2, Side::Sell, 101, 5, 1));
        ex.Submit(Limit(103, Side::Buy, 101, 5));
    });
    sim.RunUntil(100 * kSecond);
    EXPECT_EQ(pf.Position(), 5);
    EXPECT_NEAR(pf.Summary().timeAtLimit, 0.3, 1e-12);

    // Still at the limit at the end: the time up to now counts.
    sim.Schedule(150 * kSecond, [&]{
        pf.RegisterOrder(3, Side::Buy, 5);
        ex.Submit(Limit(3, Side::Buy, 99, 5, 1));
        ex.Submit(Limit(104, Side::Sell, 99, 5));
    });
    sim.RunUntil(200 * kSecond);
    EXPECT_NEAR(pf.Summary().timeAtLimit, (30.0 + 50.0) / 200.0, 1e-12);
}

TEST(RiskMeasures, PickedOffFills){
    Simulator sim; Exchange ex{sim}; Portfolio pf{sim, ex};
    ex.Submit(Limit(100, Side::Buy, 98, 50));
    ex.Submit(Limit(101, Side::Sell, 102, 50));
    pf.SetQuoteMid(100.0);

    // t = 0: our bid at 99 is hit for 10, then 50 ms later the market drops to bid 96 / ask 98 (mid 97): 100 ms after
    // the fill the mid is 3 ticks below the reference mid -> picked off, PnL 10 * (97 - 99) = -20.
    pf.RegisterOrder(1, Side::Buy, 10);
    ex.Submit(Limit(1, Side::Buy, 99, 10, 1));
    ex.Submit(Limit(102, Side::Sell, 99, 10));
    sim.Schedule(50 * kMillisecond, [&]{
        ex.Cancel(100);
        ex.Cancel(101);
        ex.Submit(Limit(103, Side::Buy, 96, 50));
        ex.Submit(Limit(104, Side::Sell, 98, 50));
    });
    // t = 1 s: quotes priced from mid 97, our ask at 97 (inside the 96 / 98 spread) is lifted for 4 and the mid
    // stays at 97 -> not picked off. Share = 10 / 14.
    sim.Schedule(1 * kSecond, [&]{
        pf.SetQuoteMid(97.0);
        pf.RegisterOrder(2, Side::Sell, 4);
        ex.Submit(Limit(2, Side::Sell, 97, 4, 1));
        ex.Submit(Limit(105, Side::Buy, 97, 4));
    });
    sim.RunUntil(2 * kSecond);

    const PortfolioSummary s = pf.Summary();
    EXPECT_EQ(s.fills, 2u);
    EXPECT_NEAR(s.pickedOffShare, 10.0 / 14.0, 1e-12);
    EXPECT_DOUBLE_EQ(s.pickedOffPnl, -20.0);
}

TEST(RiskMeasures, HourlyWindowsAndMarkoutProfile){
    const PortfolioSummary threeHours = RunScenario(QrScenario(5, 3.0, Strategy::Naive)).portfolio;
    EXPECT_EQ(threeHours.hourlyWindows, 3u);
    EXPECT_TRUE(std::isfinite(threeHours.hourlyPnlStd));
    EXPECT_GT(threeHours.hourlyPnlStd, 0.0);
    EXPECT_EQ(threeHours.markoutProfile[1], threeHours.markout1s);   // same horizon, same measure

    const PortfolioSummary shortRun = RunScenario(QrScenario(5, 1.5, Strategy::Naive)).portfolio;
    EXPECT_EQ(shortRun.hourlyWindows, 1u);
    EXPECT_TRUE(std::isnan(shortRun.hourlyPnlStd));
}

TEST(Scenario, NoiseMarketUnchangedByTheRefactoring){
    // Output of mm_run (default options: noise market, naive, seed 42, 300 s) before RunScenario and the new measures.
    const ScenarioResult r = RunScenario(ScenarioConfig{});
    EXPECT_EQ(r.market.trades, 7054u);
    EXPECT_EQ(r.market.volume, 38468u);
    EXPECT_EQ(r.portfolio.fills, 594u);
    EXPECT_EQ(r.portfolio.volume, 3305u);
    EXPECT_EQ(r.portfolio.position, 75);
    EXPECT_EQ(r.portfolio.maxAbsPosition, 200);
    EXPECT_DOUBLE_EQ(r.portfolio.totalPnl, -1281.5);
    EXPECT_DOUBLE_EQ(r.portfolio.maxDrawdown, 2493.0);
    EXPECT_NEAR(r.portfolio.markout1s, 0.343703, 1e-6);
    EXPECT_NEAR(r.portfolio.markout5s, 0.344031, 1e-6);
}

TEST(Scenario, SameConfigSameResult){
    const ScenarioResult a = RunScenario(QrScenario(9, 0.5, Strategy::AvellanedaStoikov));
    const ScenarioResult b = RunScenario(QrScenario(9, 0.5, Strategy::AvellanedaStoikov));
    EXPECT_EQ(a.portfolio.totalPnl, b.portfolio.totalPnl);
    EXPECT_EQ(a.portfolio.fills, b.portfolio.fills);
    EXPECT_EQ(a.portfolio.spreadPnl, b.portfolio.spreadPnl);
    EXPECT_EQ(a.priceMovesPerHour, b.priceMovesPerHour);
    EXPECT_GT(a.priceMovesPerHour, 0.0);
}

// ---------------------------------------------------------------- statistics over seeds

TEST(BenchStats, SummarizeKnownSample){
    const SampleStats s = Summarize({1.0, 2.0, 3.0, 4.0});
    EXPECT_EQ(s.n, 4u);
    EXPECT_DOUBLE_EQ(s.mean, 2.5);
    EXPECT_NEAR(s.sd, std::sqrt(5.0 / 3.0), 1e-12);
    EXPECT_NEAR(s.stdError, std::sqrt(5.0 / 3.0) / 2.0, 1e-12);

    const SampleStats withNan = Summarize({1.0, std::nan(""), 3.0});
    EXPECT_EQ(withNan.n, 2u);
    EXPECT_DOUBLE_EQ(withNan.mean, 2.0);

    const SampleStats one = Summarize({7.0});
    EXPECT_DOUBLE_EQ(one.mean, 7.0);
    EXPECT_DOUBLE_EQ(one.stdError, 0.0);
}

TEST(BenchStats, PairingRemovesTheCommonNoise){
    // b = a + 1 + small noise: the means are hard to tell apart, the paired difference is not.
    const std::vector<double> a{100.0, -250.0, 400.0, 30.0, -80.0, 220.0};
    const std::vector<double> noise{0.1, -0.2, 0.0, 0.2, -0.1, 0.0};
    std::vector<double> b;
    for(std::size_t i = 0; i < a.size(); ++i) b.push_back(a[i] + 1.0 + noise[i]);

    const SampleStats difference = PairedDifference(b, a);
    EXPECT_NEAR(difference.mean, 1.0, 1e-12);
    EXPECT_LT(difference.stdError, 0.1);
    EXPECT_GT(Summarize(a).stdError, 50.0);

    EXPECT_THROW(PairedDifference({1.0, 2.0}, {1.0}), std::invalid_argument);
    EXPECT_EQ(PairedDifference({1.0, std::nan(""), 3.0}, {0.0, 0.0, 0.0}).n, 2u);
}
