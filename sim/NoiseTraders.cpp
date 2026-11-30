#include "NoiseTraders.h"

#include <algorithm>
#include <cmath>

NoiseTraders::NoiseTraders(Simulator& simulator, Exchange& exchange, NoiseConfig config) :
    simulator_(simulator),
    exchange_(exchange),
    config_(config),
    rng_(config.seed),
    jumpRng_(config.seed ^ 0x9E3779B97F4A7C15ULL),
    informedRng_(config.seed ^ 0xC2B2AE3D27D4EB4FULL),
    repriceRng_(config.seed ^ 0x165667B19E3779F9ULL),
    reference_(config.initialFair)
{}

void NoiseTraders::Start(){
    ScheduleLimit(Side::Buy);
    ScheduleLimit(Side::Sell);
    ScheduleMarketable(Side::Buy);
    ScheduleMarketable(Side::Sell);
    ScheduleJump();
}

SimTime NoiseTraders::DelayFor(double ratePerSecond){
    return DelayFor(ratePerSecond, rng_);
}

SimTime NoiseTraders::DelayFor(double ratePerSecond, Rng& rng){
    const double seconds = rng.Exponential(1.0 / ratePerSecond);
    return std::max<SimTime>(1, static_cast<SimTime>(std::llround(seconds * static_cast<double>(kSecond))));
}

Quantity NoiseTraders::DrawQuantity(){
    return DrawQuantity(rng_);
}

Quantity NoiseTraders::DrawQuantity(Rng& rng){
    const double draw = rng.Exponential(config_.meanSize);
    const double size = 1.0 + std::min(draw, static_cast<double>(config_.maxSize));
    return std::min<Quantity>(static_cast<Quantity>(size), config_.maxSize);
}

void NoiseTraders::ScheduleLimit(Side side){
    if(config_.limitRatePerSide <= 0) return;
    simulator_.ScheduleAfter(DelayFor(config_.limitRatePerSide), [this, side]{
        OnLimitArrival(side);
        ScheduleLimit(side);
    });
}

void NoiseTraders::ScheduleMarketable(Side side){
    if(config_.marketRatePerSide <= 0) return;
    simulator_.ScheduleAfter(DelayFor(config_.marketRatePerSide), [this, side]{
        OnMarketableArrival(side);
        ScheduleMarketable(side);
    });
}

void NoiseTraders::ScheduleJump(){
    if(config_.jumpRate <= 0) return;

    // The direction is drawn now, so that an informed trader can act on it before the jump happens.
    const SimTime delay = DelayFor(config_.jumpRate);
    const bool up = jumpRng_.Bernoulli(0.5);

    if(config_.informedProbability > 0 && informedRng_.Bernoulli(config_.informedProbability)){
        const double draw = informedRng_.Exponential(config_.informedMeanSize);
        const double size = 1.0 + std::min(draw, static_cast<double>(config_.maxSize));
        const Quantity quantity = std::min<Quantity>(static_cast<Quantity>(size), config_.maxSize);
        const SimTime tradeDelay = std::max<SimTime>(0, delay - config_.informedLeadTime);
        simulator_.ScheduleAfter(tradeDelay, [this, up, quantity]{ OnInformedTrade(up, quantity); });
    }

    simulator_.ScheduleAfter(delay, [this, up]{
        OnJump(up);
        ScheduleJump();
    });
}

void NoiseTraders::OnLimitArrival(Side side){
    PlaceLimit(side, rng_);
}

// Places one resting limit order around the current reference price and schedules its expiry.
// Random draws are kept in separate statements: the evaluation order of function arguments is unspecified in C++,
// and the simulation must give the same result with every compiler.
OrderId NoiseTraders::PlaceLimit(Side side, Rng& rng){
    const double draw = std::min(rng.Exponential(config_.meanDistanceTicks), 1000.0);
    const Price distance = 1 + static_cast<Price>(draw);
    const Price price = side == Side::Buy ? reference_ - distance : reference_ + distance;
    const Quantity quantity = DrawQuantity(rng);
    const SimTime lifetime = DelayFor(1.0 / config_.meanLifetimeSec, rng);
    const OrderId id = exchange_.NextOrderId();

    exchange_.Submit(std::make_shared<Order>(OrderType::GoodTillCancel, id, side, price, quantity, Constants::NoParticipant));

    // No-op if the order has been filled, or requoted, in the meantime.
    simulator_.ScheduleAfter(lifetime, [this, id]{ exchange_.Cancel(id); });

    if(config_.repriceProbability > 0) liveOrders_.push_back({id, side});
    return id;
}

// Called right after a jump: each resting noise order is requoted with probability repriceProbability,
// after a random reaction delay.
void NoiseTraders::Reprice(){
    std::vector<std::pair<OrderId, Side>> stillLive;

    for(const auto& entry : liveOrders_){
        const OrderId id = entry.first;
        const Side side = entry.second;

        if(!exchange_.Book().Contains(id)) continue;   // filled or expired: forget it
        stillLive.push_back(entry);

        if(!repriceRng_.Bernoulli(config_.repriceProbability)) continue;

        const SimTime delay = DelayFor(1.0 / config_.repriceDelaySec, repriceRng_);
        simulator_.ScheduleAfter(delay, [this, id, side]{
            if(!exchange_.Book().Contains(id)) return;   // filled or expired while the trader was reacting

            exchange_.Cancel(id);
            PlaceLimit(side, repriceRng_);   // new order, around the reference price as it is now
            ++counters_.requotedOrders;
        });
    }

    liveOrders_ = std::move(stillLive);
}

// Marketable order = FillAndKill limit order priced well beyond the touch: it sweeps the book up to its size,
// and whatever cannot be filled is cancelled (the engine's own Market type would leave the remainder resting at the worst price).
void NoiseTraders::SubmitMarketable(Side side, Quantity quantity){
    const auto touch = side == Side::Buy ? exchange_.Book().BestAsk() : exchange_.Book().BestBid();
    if(!touch) return;

    const Price limit = side == Side::Buy ? *touch + config_.marketSlippageTicks : *touch - config_.marketSlippageTicks;
    const OrderId id = exchange_.NextOrderId();

    exchange_.Submit(std::make_shared<Order>(OrderType::FillAndKill, id, side, limit, quantity, Constants::NoParticipant));
}

void NoiseTraders::OnMarketableArrival(Side side){
    SubmitMarketable(side, DrawQuantity());
}

// The informed trader buys just before a rise and sells just before a fall:
// whoever quotes the other side is on the wrong side of the move.
void NoiseTraders::OnInformedTrade(bool priceWillRise, Quantity quantity){
    if(priceWillRise) ++counters_.informedBuys; else ++counters_.informedSells;
    SubmitMarketable(priceWillRise ? Side::Buy : Side::Sell, quantity);
}

void NoiseTraders::OnJump(bool up){
    if(up) ++counters_.jumpsUp; else ++counters_.jumpsDown;
    reference_ += up ? config_.jumpSizeTicks : -config_.jumpSizeTicks;

    if(config_.repriceProbability > 0) Reprice();
}