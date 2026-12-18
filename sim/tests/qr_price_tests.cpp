// Model III of the queue-reactive flow: moves of the reference price (theta) and redraws of the book (thetaReinit).

#include <gtest/gtest.h>

#include <cmath>
#include <unordered_set>
#include <vector>

#include "Exchange.h"
#include "QueueReactiveTraders.h"
#include "Simulator.h"

namespace {

Quantity LevelQuantity(const Orderbook& book, Side side, Price price){
    const auto infos = book.GetOrderInfos();
    for(const auto& level : side == Side::Buy ? infos.GetBids() : infos.GetAsks())
        if(level.price_ == price) return level.quantity_;
    return 0;
}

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

QueueReactiveConfig Config(double theta, double thetaReinit, std::uint64_t seed = 42){
    QueueReactiveConfig config;
    config.seed = seed;
    config.theta = theta;
    config.thetaReinit = thetaReinit;
    return config;
}

struct EventRecord{
    SimTime time;
    int side;
    int level;
    int type;
    OrderId id;
    int size;
    bool operator==(const EventRecord&) const = default;
};

std::vector<EventRecord> RecordEvents(const QueueReactiveConfig& config, double seconds){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveTraders flow{simulator, exchange, config};
    std::vector<EventRecord> events;
    flow.SetEventListener([&](const QrEvent& e){
        events.push_back({e.time, e.side == Side::Buy ? 0 : 1, e.level, static_cast<int>(e.type), e.orderId, e.sizeAfter});
    });
    flow.Start();
    simulator.RunUntil(static_cast<SimTime>(seconds * static_cast<double>(kSecond)));
    return events;
}

// Mean reversion ratio eta = Nc / (2 Na) of the reference price over `hours` of flow alone.
double MeanReversionRatio(double theta, double thetaReinit, double hours){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveTraders flow{simulator, exchange, Config(theta, thetaReinit)};
    std::uint64_t continuations = 0, alternations = 0;
    int last = 0;
    flow.SetPriceMoveListener([&](int direction, bool){
        if(last != 0) (direction == last ? continuations : alternations) += 1;
        last = direction;
    });
    flow.Start();
    simulator.RunUntil(static_cast<SimTime>(hours * 3600.0) * kSecond);
    return static_cast<double>(continuations) / (2.0 * static_cast<double>(alternations));
}

} // namespace

// theta = 0 is Model I: the price never moves, and thetaReinit, which only acts on moves, changes nothing at all.
TEST(QueueReactivePrice, ThetaZeroIsModelI){
    const std::vector<EventRecord> modelI = RecordEvents(Config(0.0, 0.0), 300.0);
    const std::vector<EventRecord> withReinit = RecordEvents(Config(0.0, 0.9), 300.0);
    ASSERT_GT(modelI.size(), 1000u);
    EXPECT_EQ(modelI, withReinit);

    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveTraders flow{simulator, exchange, Config(0.0, 0.9)};
    flow.Start();
    simulator.RunUntil(1'000 * kSecond);
    EXPECT_EQ(flow.PriceCounters().moves, 0u);
    EXPECT_DOUBLE_EQ(flow.ReferencePrice(), 10'000.5);
}

TEST(QueueReactivePrice, InvalidThetaIsRejected){
    Simulator simulator;
    Exchange exchange{simulator};
    EXPECT_THROW((QueueReactiveTraders{simulator, exchange, Config(1.5, 0.0)}), std::invalid_argument);
    EXPECT_THROW((QueueReactiveTraders{simulator, exchange, Config(0.5, -0.1)}), std::invalid_argument);
}

// theta = 1: every time a best queue empties, the price moves one tick towards it (Q1 empty -> up, Q-1 empty -> down).
TEST(QueueReactivePrice, ThetaOneMovesOnEveryDepletion){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveTraders flow{simulator, exchange, Config(1.0, 0.0)};

    std::uint64_t askDepletions = 0, bidDepletions = 0;
    flow.SetBestQueueDepletedHook([&](Side side){ (side == Side::Sell ? askDepletions : bidDepletions) += 1; });

    bool consistentDirection = true;
    double lastReference = flow.ReferencePrice();
    flow.SetPriceMoveListener([&](int direction, bool reinit){
        if(reinit || flow.ReferencePrice() != lastReference + direction) consistentDirection = false;
        lastReference = flow.ReferencePrice();
    });

    flow.Start();
    simulator.RunUntil(1'000 * kSecond);

    const QrPriceCounters& counters = flow.PriceCounters();
    EXPECT_GT(counters.moves, 30u);
    EXPECT_EQ(counters.up, askDepletions);
    EXPECT_EQ(counters.down, bidDepletions);
    EXPECT_EQ(counters.reinits, 0u);
    EXPECT_TRUE(consistentDirection);
    EXPECT_DOUBLE_EQ(flow.ReferencePrice(), 10'000.5 + static_cast<double>(counters.up) - static_cast<double>(counters.down));
}

// After every event and every move: each queue sits at its price around the reference price, its size matches the
// book, and the flow has no resting order outside its 6 queues (the queue leaving the window was cancelled).
TEST(QueueReactivePrice, WindowStaysConsistentWithTheBook){
    Simulator simulator;
    Exchange exchange{simulator};
    const QueueReactiveConfig config = Config(0.7, 0.5);
    QueueReactiveTraders flow{simulator, exchange, config};

    std::size_t checks = 0, failures = 0;
    auto check = [&]{
        ++checks;
        const Price bestBid = static_cast<Price>(std::floor(flow.ReferencePrice()));
        std::size_t total = 0;
        for(const Side side : {Side::Buy, Side::Sell}){
            for(int level = 1; level <= QueueReactiveTraders::kLevels; ++level){
                const Price expected = side == Side::Buy ? bestBid - (level - 1) : bestBid + level;
                const int size = flow.QueueSize(side, level);
                total += static_cast<std::size_t>(size);
                if(flow.LevelPrice(side, level) != expected) ++failures;
                if(LevelQuantity(exchange.Book(), side, expected) != static_cast<Quantity>(size) * config.aesVolume) ++failures;
            }
        }
        if(exchange.Book().Size() != total) ++failures;   // no untracked order of the flow left in the book
        if(!IsConsistent(exchange.Book())) ++failures;
    };
    flow.SetEventListener([&](const QrEvent&){ check(); });
    flow.SetPriceMoveListener([&](int, bool){ check(); });

    flow.Start();
    simulator.RunUntil(2'000 * kSecond);

    EXPECT_GT(flow.PriceCounters().moves, 30u);
    EXPECT_GT(flow.PriceCounters().reinits, 10u);
    EXPECT_GT(checks, 10'000u);
    EXPECT_EQ(failures, 0u);
}

TEST(QueueReactivePrice, ThetaReinitOneRedrawsOnEveryMove){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveTraders flow{simulator, exchange, Config(1.0, 1.0)};
    flow.Start();
    simulator.RunUntil(1'000 * kSecond);

    EXPECT_GT(flow.PriceCounters().moves, 30u);
    EXPECT_EQ(flow.PriceCounters().reinits, flow.PriceCounters().moves);
}

// Bid/ask symmetry: no drift. About 1 300 moves over 10 hours with the paper's calibration (qr_price: ~129 moves per
// hour); a fair +-1 walk would give a standard deviation of sqrt(1300) ~ 36 on up - down, and the positive
// autocorrelation of the moves (eta ~ 0.4) widens it a little. The bound (|up - down| < 15% of the moves, ~195) leaves
// a margin of several standard deviations.
TEST(QueueReactivePrice, MovesAreBalanced){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveTraders flow{simulator, exchange, Config(0.7, 0.85, 7)};
    flow.Start();
    simulator.RunUntil(36'000 * kSecond);

    const QrPriceCounters& counters = flow.PriceCounters();
    ASSERT_GT(counters.moves, 500u);
    const double imbalance = std::abs(static_cast<double>(counters.up) - static_cast<double>(counters.down));
    EXPECT_LT(imbalance, 0.15 * static_cast<double>(counters.moves));
}

// Orders of another participant are never cancelled by the flow, even when the window slides over them and the book is
// redrawn at every move. Two large "walls" (a bid below and an ask above the initial window) are reached by the random
// walk of the price; their quantity is large enough to survive the trades they receive meanwhile. A wall inside the
// window stops the price (every order of the flow on the other side at that price trades against it): that is the
// expected behaviour of a real book, so the walls start outside the window.
TEST(QueueReactivePrice, OtherParticipantsSurviveWindowMoves){
    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveTraders flow{simulator, exchange, Config(1.0, 1.0)};

    const ParticipantId maker = 1;
    const Price bidWall = flow.LevelPrice(Side::Buy, 3) - 2;   // 2 ticks below the window
    const Price askWall = flow.LevelPrice(Side::Sell, 3) + 2;  // 2 ticks above it
    const OrderId bidId = exchange.NextOrderId();
    const OrderId askId = exchange.NextOrderId();
    exchange.Submit(std::make_shared<Order>(OrderType::GoodTillCancel, bidId, Side::Buy, bidWall, 1'000'000, maker));
    exchange.Submit(std::make_shared<Order>(OrderType::GoodTillCancel, askId, Side::Sell, askWall, 1'000'000, maker));

    bool cancelledTheMaker = false;
    flow.SetEventListener([&](const QrEvent& e){
        if(e.type == QrEventType::Cancel && (e.orderId == bidId || e.orderId == askId)) cancelledTheMaker = true;
    });

    // The window covers a wall when the wall's price is between Q-3 and Q3.
    bool coveredBidWall = false, coveredAskWall = false;
    flow.SetPriceMoveListener([&](int, bool){
        const Price low = flow.LevelPrice(Side::Buy, 3);
        const Price high = flow.LevelPrice(Side::Sell, 3);
        if(low <= bidWall && bidWall <= high) coveredBidWall = true;
        if(low <= askWall && askWall <= high) coveredAskWall = true;
    });

    flow.Start();
    simulator.RunUntil(5'000 * kSecond);

    EXPECT_TRUE(coveredBidWall || coveredAskWall);   // otherwise the test proves nothing
    EXPECT_FALSE(cancelledTheMaker);
    EXPECT_TRUE(exchange.Book().Contains(bidId));
    EXPECT_TRUE(exchange.Book().Contains(askId));
    for(const Side side : {Side::Buy, Side::Sell})
        for(int level = 1; level <= QueueReactiveTraders::kLevels; ++level)
            for(const OrderId id : flow.QueueOrders(side, level)) EXPECT_TRUE(id != bidId && id != askId);
}

// Section 3.1.2 of the paper: with theta = 1 and no redraw, the price is driven by the book alone and strongly mean
// reverting, eta = 0.08 (France Telecom); redraws make it trend more (the empirical value is 0.39).
// Over 10 hours (~2 400 moves at theta = 1) the standard error of eta is about 0.01, far below the margins used here.
TEST(QueueReactivePrice, MeanReversionMatchesThePaper){
    const double bookOnly = MeanReversionRatio(1.0, 0.0, 10.0);
    const double withNews = MeanReversionRatio(1.0, 1.0, 10.0);
    EXPECT_NEAR(bookOnly, 0.08, 0.04);
    EXPECT_GT(withNews, 0.3);
}
