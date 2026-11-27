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
    const double seconds = rng_.Exponential(1.0 / ratePerSecond);
    return std::max<SimTime>(1, static_cast<SimTime>(std::llround(seconds * static_cast<double>(kSecond))));
}

Quantity NoiseTraders::DrawQuantity(){
    const double draw = rng_.Exponential(config_.meanSize);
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

    const SimTime delay = DelayFor(config_.jumpRate);
    const bool up = jumpRng_.Bernoulli(0.5);

    if(config_.informedProbability > 0 && informedRng_.Bernoulli(config_.informedProbability)){
        const double draw = informedRng_.Exponential(config_.informedMeanSize);
        const double rawSize = 1.0 + std::min(draw, static_cast<double>(config_.maxSize));
        const Quantity size = std::min<Quantity>(static_cast<Quantity>(rawSize), config_.maxSize);

        const SimTime tradeDelay = std::max<SimTime>(delay - config_.informedLeadTime, 0);
    
        simulator_.ScheduleAfter(tradeDelay, [this, up, size]{ OnInformedTrade(up, size); });
    }

    simulator_.ScheduleAfter(delay, [this, up]{
        OnJump(up);
        ScheduleJump();
    });
}

//Random draws are kept in separate statements: the evaluation order of function arguments is unspecified in C++,
//and the simulation must give the same result with every compiler.
void NoiseTraders::OnLimitArrival(Side side){
    const double draw = std::min(rng_.Exponential(config_.meanDistanceTicks), 1000.0);
    const Price distance = 1 + static_cast<Price>(draw);
    const Price price = side == Side::Buy ? reference_ - distance : reference_ + distance;
    const Quantity quantity = DrawQuantity();
    const SimTime lifetime = DelayFor(1.0 / config_.meanLifetimeSec);
    const OrderId id = exchange_.NextOrderId();

    exchange_.Submit(std::make_shared<Order>(OrderType::GoodTillCancel, id, side, price, quantity, Constants::NoParticipant));

    //no-op if the order was filled in the meantime
    simulator_.ScheduleAfter(lifetime, [this, id]{ exchange_.Cancel(id); });
}

//Construct a marketable order = FillAndKill limit order priced well beyond the touch: 
//it sweeps the book up to its size, and whatever cannot be filled is cancelled.
void NoiseTraders::SubmitMarketable(Side side, Quantity quantity){
    const auto touch = side == Side::Buy ? exchange_.Book().BestAsk() : exchange_.Book().BestBid();
    if(!touch) return;

    const Price limit = side == Side::Buy ? *touch + config_.marketSlippageTicks : *touch - config_.marketSlippageTicks;
    const OrderId id = exchange_.NextOrderId();
    exchange_.Submit(std::make_shared<Order>(OrderType::FillAndKill, id, side, limit, quantity, Constants::NoParticipant));
}

//Submits an order using a random quantity
void NoiseTraders::OnMarketableArrival(Side side){
    SubmitMarketable(side, DrawQuantity());
}

//Informed trade: submits an order according to the future price move
void NoiseTraders::OnInformedTrade(bool priceWillRise, Quantity quantity){
    const Side side = priceWillRise ? Side::Buy : Side::Sell;
    if(priceWillRise){
        counters_.informedBuys++;
    }else{
        counters_.informedSells++;
    }

    SubmitMarketable(side, quantity);
}

void NoiseTraders::OnJump(bool up){
    reference_ += up ? config_.jumpSizeTicks : -config_.jumpSizeTicks;
    if(up){
        counters_.jumpsUp++;
    }else{
        counters_.jumpsDown++;
    }
}   



