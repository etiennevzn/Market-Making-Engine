#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <unordered_set>
#include <vector>

#include "Exchange.h"
#include "MarketMaker.h"
#include "Portfolio.h"
#include "QueueReactiveTraders.h"
#include "Simulator.h"

namespace {

std::vector<double> Normalise(std::vector<double> values){
    const double sum = std::accumulate(values.begin(), values.end(), 0.0);
    for(double& v : values) v /= sum;
    return values;
}

double Mean(const std::vector<double>& distribution){
    double mean = 0.0;
    for(std::size_t n = 0; n < distribution.size(); ++n) mean += static_cast<double>(n) * distribution[n];
    return mean;
}

double TotalVariation(const std::vector<double>& p, const std::vector<double>& q){
    double sum = 0.0;
    for(std::size_t n = 0; n < std::max(p.size(), q.size()); ++n){
        const double a = n < p.size() ? p[n] : 0.0;
        const double b = n < q.size() ? q[n] : 0.0;
        sum += std::abs(a - b);
    }
    return 0.5 * sum;
}

// Total resting quantity at a price on one side of the book (0 if the level does not exist).
Quantity LevelQuantity(const Orderbook& book, Side side, Price price){
    const auto infos = book.GetOrderInfos();
    for(const auto& level : side == Side::Buy ? infos.GetBids() : infos.GetAsks())
        if(level.price_ == price) return level.quantity_;
    return 0;
}

// Bids strictly descending, asks strictly ascending, no empty level, book not crossed.
bool IsConsistent(const Orderbook& book){
    const auto infos = book.GetOrderInfos();
    const auto& bids = infos.GetBids();
    const auto& asks = infos.GetAsks();
    for(std::size_t i = 0; i < bids.size(); ++i)
        if(bids[i].quantity_ == 0 || (i > 0 && bids[i].price_ >= bids[i - 1].price_)) return false;
    for(std::size_t i = 0; i < asks.size(); ++i)
        if(asks[i].quantity_ == 0 || (i > 0 && asks[i].price_ <= asks[i - 1].price_)) return false;
    return bids.empty() || asks.empty() || bids.front().price_ < asks.front().price_;
}

// Constant outflow: cancelScale -> 0 makes the saturating part equal to cancelMax for every n >= 1.
QueueIntensityParams ConstantRates(double limit, double cancel){
    QueueIntensityParams params;
    params.limitRate = limit;
    params.limitRateAtZero = -1.0;
    params.limitKnee = 1'000'000;
    params.cancelMax = cancel;
    params.cancelScale = 1e-12;
    params.cancelSlope = 0.0;
    params.marketRate = 0.0;
    return params;
}

bool SameEvent(const QrEvent& a, const QrEvent& b){
    return a.time == b.time && a.side == b.side && a.level == b.level && a.type == b.type
        && a.orderId == b.orderId && a.sizeAfter == b.sizeAfter;
}

std::vector<QrEvent> RecordEvents(std::uint64_t seed, double seconds){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveConfig config;
    config.seed = seed;
    QueueReactiveTraders flow{simulator, exchange, config};

    std::vector<QrEvent> events;
    flow.SetEventListener([&events](const QrEvent& event){ events.push_back(event); });
    flow.Start();
    simulator.RunUntil(static_cast<SimTime>(seconds * static_cast<double>(kSecond)));
    return events;
}

} // namespace

// ---------------------------------------------------------------- stationary distribution

TEST(QueueReactiveStationary, SumsToOne){
    for(const QueueIntensityParams& params : DefaultQueueIntensities()){
        const std::vector<double> pi = StationaryDistribution(params, 500);
        ASSERT_EQ(pi.size(), 501u);
        EXPECT_NEAR(std::accumulate(pi.begin(), pi.end(), 0.0), 1.0, 1e-12);
        for(const double p : pi) EXPECT_GE(p, 0.0);
        EXPECT_LT(pi.back(), 1e-12);   // the truncation at nMax = 500 is harmless
    }
}

// lambdaL = 1, lambdaC + lambdaM = 2: rho = 1/2, pi(n) = 2^-(n+1) (up to a 2^-61 truncation error).
TEST(QueueReactiveStationary, GeometricCase){
    const std::vector<double> pi = StationaryDistribution(ConstantRates(1.0, 2.0), 60);
    for(int n = 0; n <= 10; ++n) EXPECT_NEAR(pi[n], std::pow(0.5, n + 1), 1e-15);
}

// Three states, checked by hand:
//   lambdaL(0) = 1, lambdaL(1) = 2, lambdaC(n) = 1 + n  =>  rho(0) = 1/2, rho(1) = 2/3
//   unnormalised (1, 1/2, 1/3), sum 11/6  =>  pi = (6/11, 3/11, 2/11)
TEST(QueueReactiveStationary, HandCheckedThreeStates){
    QueueIntensityParams params = ConstantRates(2.0, 1.0);
    params.limitRateAtZero = 1.0;
    params.cancelSlope = 1.0;

    const std::vector<double> pi = StationaryDistribution(params, 2);
    ASSERT_EQ(pi.size(), 3u);
    EXPECT_NEAR(pi[0], 6.0 / 11.0, 1e-15);
    EXPECT_NEAR(pi[1], 3.0 / 11.0, 1e-15);
    EXPECT_NEAR(pi[2], 2.0 / 11.0, 1e-15);
}

// Market orders also drain the queue: they enter the denominator like cancellations.
TEST(QueueReactiveStationary, MarketOrdersCountInTheOutflow){
    QueueIntensityParams params = ConstantRates(1.0, 1.0);
    params.marketRate = 1.0;
    params.marketDecay = 1e12;   // market rate constant up to ~1e-11

    const std::vector<double> pi = StationaryDistribution(params, 60);
    for(int n = 0; n <= 10; ++n) EXPECT_NEAR(pi[n], std::pow(0.5, n + 1), 1e-9);
}

TEST(QueueReactiveStationary, RejectsZeroOutflow){
    EXPECT_THROW(StationaryDistribution(ConstantRates(1.0, 0.0), 10), std::invalid_argument);
}

// ---------------------------------------------------------------- determinism

TEST(QueueReactiveFlow, SameSeedSameEvents){
    const std::vector<QrEvent> first = RecordEvents(7, 300.0);
    const std::vector<QrEvent> second = RecordEvents(7, 300.0);

    ASSERT_GT(first.size(), 1000u);   // the flow really ran
    ASSERT_EQ(first.size(), second.size());
    for(std::size_t i = 0; i < first.size(); ++i) ASSERT_TRUE(SameEvent(first[i], second[i])) << "event " << i;
}

TEST(QueueReactiveFlow, DifferentSeedDifferentEvents){
    const std::vector<QrEvent> a = RecordEvents(7, 60.0);
    const std::vector<QrEvent> b = RecordEvents(8, 60.0);

    bool differ = a.size() != b.size();
    for(std::size_t i = 0; !differ && i < a.size(); ++i) differ = !SameEvent(a[i], b[i]);
    EXPECT_TRUE(differ);
}

// ---------------------------------------------------------------- statistics

// Without any other participant, each queue is an ergodic birth-death process: the share of time it spends at size n
// converges to pi(n). Tolerances: over 1e5 simulated seconds (about 8.6e5 events), 8 seeds of the qr_hist tool gave,
// for the best queues, a mean within 0.08 AES of pi's (standard deviation across seeds ~0.035) and a total variation
// distance of 0.004 to 0.012. The bounds below (0.2 AES, 0.03) leave a margin of ~5 standard deviations / 2.5x the
// worst observed distance, while a wrong pi or a biased simulation (e.g. stale rates after a change of state) would
// move the distribution by much more than that.
TEST(QueueReactiveFlow, BestQueuesFollowTheStationaryDistribution){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveConfig config;
    config.seed = 2024;
    QueueReactiveTraders flow{simulator, exchange, config};

    flow.Start();
    simulator.RunUntil(100 * kSecond);   // the book is drawn from pi already; the warm-up is only a safety margin
    flow.ResetOccupancy();
    simulator.RunUntil(100 * kSecond + 100'000 * kSecond);

    const std::vector<double>& pi = flow.Stationary(1);
    for(const Side side : {Side::Buy, Side::Sell}){
        const std::vector<double> empirical = Normalise(flow.OccupancyTime(side, 1));
        EXPECT_NEAR(Mean(empirical), Mean(pi), 0.2) << (side == Side::Buy ? "Q-1" : "Q1");
        EXPECT_LT(TotalVariation(empirical, pi), 0.03) << (side == Side::Buy ? "Q-1" : "Q1");
    }
}

// The flow's queue sizes must always match its resting orders in the real book.
TEST(QueueReactiveFlow, QueueSizesMatchTheBook){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveConfig config;
    QueueReactiveTraders flow{simulator, exchange, config};

    bool consistent = true;
    flow.SetEventListener([&](const QrEvent&){
        for(const Side side : {Side::Buy, Side::Sell}){
            for(int level = 1; level <= QueueReactiveTraders::kLevels; ++level){
                const Quantity expected = static_cast<Quantity>(flow.QueueSize(side, level)) * config.aesVolume;
                if(LevelQuantity(exchange.Book(), side, flow.LevelPrice(side, level)) != expected) consistent = false;
            }
        }
    });

    flow.Start();
    simulator.RunUntil(500 * kSecond);
    EXPECT_TRUE(consistent);
    EXPECT_TRUE(IsConsistent(exchange.Book()));
}

// The hook for the future reference-price dynamics fires each time a best queue becomes empty, once the event is done.
TEST(QueueReactiveFlow, DepletionHookFiresWhenABestQueueEmpties){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveConfig config;
    QueueReactiveTraders flow{simulator, exchange, config};

    std::size_t bidDepletions = 0, askDepletions = 0, transitions = 0;
    bool emptyWhenCalled = true;
    flow.SetBestQueueDepletedHook([&](Side side){
        (side == Side::Buy ? bidDepletions : askDepletions) += 1;
        if(flow.QueueSize(side, 1) != 0) emptyWhenCalled = false;
    });
    flow.SetEventListener([&](const QrEvent& event){
        if(event.level == 1 && event.type != QrEventType::Limit && event.sizeAfter == 0) ++transitions;
    });

    flow.Start();
    simulator.RunUntil(1'000 * kSecond);

    EXPECT_GT(bidDepletions, 10u);
    EXPECT_GT(askDepletions, 10u);
    EXPECT_EQ(bidDepletions + askDepletions, transitions);
    EXPECT_TRUE(emptyWhenCalled);
}

// ---------------------------------------------------------------- other participants in the queues

// A "market maker" (participant 1) rests at the FRONT of Q-1, with a quantity large enough to absorb every market
// sell of the run, and inside Q-2. Its orders must never be cancelled by the flow and never be counted in n.
TEST(QueueReactiveFlow, OtherParticipantsAreNotCountedNorCancelled){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveConfig config;
    QueueReactiveTraders flow{simulator, exchange, config};

    const ParticipantId maker = 1;
    const Quantity frontQuantity = 1'000'000;
    const Quantity level2Quantity = 777;
    const OrderId frontId = exchange.NextOrderId();
    const OrderId level2Id = exchange.NextOrderId();

    // Submitted before Start(): the front order is first in the FIFO queue of Q-1.
    exchange.Submit(std::make_shared<Order>(OrderType::GoodTillCancel, frontId, Side::Buy, flow.LevelPrice(Side::Buy, 1), frontQuantity, maker));
    exchange.Submit(std::make_shared<Order>(OrderType::GoodTillCancel, level2Id, Side::Buy, flow.LevelPrice(Side::Buy, 2), level2Quantity, maker));

    Quantity frontFilled = 0;
    exchange.AddTradeListener([&](const Trade& trade, SimTime){
        if(trade.GetBidTrade().orderId_ == frontId) frontFilled += trade.GetQuantity();
    });

    std::unordered_set<OrderId> inserted;   // every order the flow posted
    std::size_t cancels = 0, markets = 0;
    bool onlyOwnOrdersCancelled = true;
    bool countsExcludeTheMaker = true;

    flow.SetEventListener([&](const QrEvent& event){
        if(event.type == QrEventType::Limit) inserted.insert(event.orderId);
        if(event.type == QrEventType::Market && event.side == Side::Buy) ++markets;
        if(event.type == QrEventType::Cancel){
            ++cancels;
            if(event.orderId == frontId || event.orderId == level2Id || !inserted.contains(event.orderId)) onlyOwnOrdersCancelled = false;
        }

        // n counts only the flow's orders: book volume = maker's remaining quantity + n * AES.
        const Quantity aes = config.aesVolume;
        const Quantity level1 = LevelQuantity(exchange.Book(), Side::Buy, flow.LevelPrice(Side::Buy, 1));
        const Quantity level2 = LevelQuantity(exchange.Book(), Side::Buy, flow.LevelPrice(Side::Buy, 2));
        if(level1 != frontQuantity - frontFilled + static_cast<Quantity>(flow.QueueSize(Side::Buy, 1)) * aes) countsExcludeTheMaker = false;
        if(level2 != level2Quantity + static_cast<Quantity>(flow.QueueSize(Side::Buy, 2)) * aes) countsExcludeTheMaker = false;
    });

    flow.Start();
    // The initial book is posted by Start() without events: register those orders too.
    for(const Side side : {Side::Buy, Side::Sell})
        for(int level = 1; level <= QueueReactiveTraders::kLevels; ++level)
            for(const OrderId id : flow.QueueOrders(side, level)) inserted.insert(id);

    simulator.RunUntil(2'000 * kSecond);

    EXPECT_GT(cancels, 1000u);    // plenty of cancellations happened...
    EXPECT_GT(markets, 100u);     // ...and market sells on Q-1,
    EXPECT_EQ(frontFilled, markets * config.aesVolume);   // all absorbed by the maker at the front of the queue
    EXPECT_TRUE(onlyOwnOrdersCancelled);
    EXPECT_TRUE(countsExcludeTheMaker);
    EXPECT_TRUE(exchange.Book().Contains(frontId));
    EXPECT_TRUE(exchange.Book().Contains(level2Id));
    for(const Side side : {Side::Buy, Side::Sell})
        for(int level = 1; level <= QueueReactiveTraders::kLevels; ++level){
            const auto& ids = flow.QueueOrders(side, level);
            EXPECT_EQ(std::count(ids.begin(), ids.end(), frontId) + std::count(ids.begin(), ids.end(), level2Id), 0);
        }
}

// End-to-end with the real market maker: it trades against the flow, the book stays consistent,
// every cancellation of the flow targets one of its own orders, and every order the flow counts is really resting.
TEST(QueueReactiveFlow, RunsWithTheMarketMaker){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveConfig config;
    QueueReactiveTraders flow{simulator, exchange, config};
    Portfolio portfolio{simulator, exchange};
    MarketMakerConfig mmConfig;
    NaiveMarketMaker maker{simulator, exchange, portfolio, mmConfig};

    std::unordered_set<OrderId> inserted;
    bool onlyOwnOrdersCancelled = true;
    flow.SetEventListener([&](const QrEvent& event){
        if(event.type == QrEventType::Limit) inserted.insert(event.orderId);
        if(event.type == QrEventType::Cancel && !inserted.contains(event.orderId)) onlyOwnOrdersCancelled = false;
    });

    flow.Start();
    for(const Side side : {Side::Buy, Side::Sell})
        for(int level = 1; level <= QueueReactiveTraders::kLevels; ++level)
            for(const OrderId id : flow.QueueOrders(side, level)) inserted.insert(id);
    maker.Start(10 * kSecond);
    simulator.RunUntil(600 * kSecond);

    EXPECT_GT(portfolio.Summary().fills, 10u);
    EXPECT_EQ(portfolio.Summary().selfTrades, 0u);
    EXPECT_TRUE(onlyOwnOrdersCancelled);
    EXPECT_TRUE(IsConsistent(exchange.Book()));

    // Every order the flow believes resting is really in the book.
    for(const Side side : {Side::Buy, Side::Sell})
        for(int level = 1; level <= QueueReactiveTraders::kLevels; ++level)
            for(const OrderId id : flow.QueueOrders(side, level)) EXPECT_TRUE(exchange.Book().Contains(id));
}
