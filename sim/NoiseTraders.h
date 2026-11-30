#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "Exchange.h"
#include "Rng.h"
#include "Simulator.h"

struct NoiseConfig{
    std::uint64_t seed = 42;
    Price initialFair = 10'000;       // reference price, in ticks
    double limitRatePerSide = 40.0;   // limit orders per second, per side
    double marketRatePerSide = 4.0;   // marketable orders per second, per side
    double jumpRate = 1.0;            // jumps of the reference price per second (+/- 1 tick)
    Price jumpSizeTicks = 1;          // size of each jump of the reference price 
    double meanLifetimeSec = 5.0;     // a limit order is cancelled after Exp(mean) seconds if still resting
    double meanDistanceTicks = 3.0;   // limit orders are placed at 1 + Exp(mean) ticks from the reference price
    double meanSize = 10.0;           // size = 1 + Exp(mean), capped at maxSize
    Quantity maxSize = 100;
    Price marketSlippageTicks = 50;   // marketable orders: FillAndKill limit this far beyond the touch

    // Informed traders simulation, they know about price moves before it happens
    double informedProbability = 0.0;                    // probability of a jump anticipation (0 = informed traders disabled)
    SimTime informedLeadTime = 200 * kMillisecond;       // how early informed traders are on the price move
    double informedMeanSize = 20.0;

    // Requoting (disabled by default). After each jump, every resting noise order is requoted with probability
    // repriceProbability: after an Exp(repriceDelaySec) reaction delay it is cancelled and replaced by a new order on
    // the same side, placed around the new reference price. Without it, orders stay where they are until they expire.
    double repriceProbability = 0.0;
    double repriceDelaySec = 0.1;     // mean reaction delay, in seconds
};

struct FlowCounters{
    std::uint64_t jumpsUp{};
    std::uint64_t jumpsDown{};
    std::uint64_t informedBuys{};
    std::uint64_t informedSells{};
    std::uint64_t requotedOrders{};   // orders cancelled and replaced after a jump
};

// Anonymous background flow (ParticipantId 0) that gives the market maker something to trade against:
//  - limit orders on both sides, around a reference price that jumps up or down,
//  - marketable (FillAndKill) orders,
//  - cancellations of limit orders after a random lifetime,
//  - optionally, informed orders just before a jump and requoting of resting orders just after it.
// Each process is an independent Poisson process (exponential inter-arrival times).
class NoiseTraders{
public:
    NoiseTraders(Simulator& simulator, Exchange& exchange, NoiseConfig config);

    void Start(); // schedules the first event of every process
    Price ReferencePrice() const {return reference_;}
    const FlowCounters& Counters() const {return counters_;}

private:
    SimTime DelayFor(double ratePerSecond);
    SimTime DelayFor(double ratePerSecond, Rng& rng);
    Quantity DrawQuantity();
    Quantity DrawQuantity(Rng& rng);

    void ScheduleLimit(Side side);
    void ScheduleMarketable(Side side);
    void ScheduleJump();

    void OnLimitArrival(Side side);
    void OnMarketableArrival(Side side);
    void OnInformedTrade(bool priceWillRise, Quantity quantity);
    void OnJump(bool up);

    OrderId PlaceLimit(Side side, Rng& rng);
    void SubmitMarketable(Side side, Quantity quantity);
    void Reprice();

    Simulator& simulator_;
    Exchange& exchange_;
    NoiseConfig config_;

    // One generator per feature: switching the informed flow or the requoting on or off must not change
    // the random draws of the rest of the market, so that runs with and without the feature are comparable.
    Rng rng_;           // noise flow
    Rng jumpRng_;       // direction of the jumps
    Rng informedRng_;   // informed flow
    Rng repriceRng_;    // requoting

    Price reference_;
    FlowCounters counters_;
    std::vector<std::pair<OrderId, Side>> liveOrders_;   // resting noise orders that may be requoted
};