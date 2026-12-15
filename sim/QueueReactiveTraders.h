#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

#include "Exchange.h"
#include "Rng.h"
#include "Simulator.h"

// Queue-reactive order flow, Model I of Huang, Lehalle & Rosenbaum (2014),
// "Simulating and analyzing order book data: the queue-reactive model".
//
// The reference price is fixed. Each side has 3 queues at fixed prices:
//   Q-1, Q-2, Q-3 at bestBidPrice, bestBidPrice - 1, bestBidPrice - 2   (bids)
//   Q1,  Q2,  Q3  at bestBidPrice + 1, + 2, + 3                       (asks)
// so the reference price is bestBidPrice + 1/2 tick. A queue size n is counted in AES (average event size) units:
// every event adds or removes exactly one unit, and one unit is one real order of `aesVolume`.
// Each queue evolves as a birth-death process whose intensities depend only on its own size n.

// Intensities of one queue, in events per second, as functions of its size n (in AES).
// Qualitative shapes follow Fig. 2 of the paper:
//   - insertion   lambdaL(n): constant up to `limitKnee`, then exponentially decreasing (crowded queues attract
//                 fewer new orders). `limitRateAtZero` (if >= 0) overrides the value at n = 0: at level 1 an empty
//                 best queue means a wider spread, and with a fixed reference price we keep it lower than the
//                 plateau (an empty best limit is refilled, but not instantly).
//   - cancellation lambdaC(n): 0 at n = 0, increasing then saturating at `cancelMax`, plus a linear part
//                 `cancelSlope * n` (used at level 3, where cancellations are roughly proportional to the queue size).
//   - market      lambdaM(n): 0 at n = 0, then decreasing with n. Only used at level 1 (see below).
struct QueueIntensityParams{
    double limitRate = 1.0;          // plateau of the insertion intensity
    double limitRateAtZero = -1.0;   // insertion intensity at n = 0 (negative: use the plateau)
    int limitKnee = 4;               // insertion is constant for n < limitKnee
    double limitDecay = 4.0;         // then decreases as exp(-(n - limitKnee) / limitDecay)

    double cancelMax = 0.8;          // saturation level of the cancellation intensity
    double cancelScale = 2.0;        // n at which the saturating part reaches 63% of cancelMax
    double cancelSlope = 0.0;        // linear part, per AES

    double marketRate = 0.0;         // market order intensity at n = 1 (0 = no market orders on this queue)
    double marketDecay = 3.0;        // then decreases as exp(-(n - 1) / marketDecay)

    double Limit(int n) const;
    double Cancel(int n) const;
    double Market(int n) const;
};

// Default intensities for levels 1, 2, 3 (identical on both sides: bid/ask symmetry).
// Market orders only hit level 1: a market order is a FillAndKill limited to the price of Q+-1, so it never
// sweeps deeper levels. (The paper also has market orders at Q+-2 when Q+-1 is empty; left out to keep Model I simple.)
std::array<QueueIntensityParams, 3> DefaultQueueIntensities();

struct QueueReactiveConfig{
    std::uint64_t seed = 42;
    Price bestBidPrice = 10'000;     // price of Q-1, in ticks; Qi is at bestBidPrice + i, Q-i at bestBidPrice - (i - 1)
    Quantity aesVolume = 10;         // volume of one AES unit, i.e. of every order sent by this flow
    ParticipantId participantId = Constants::NoParticipant;   // must differ from the market maker's id
    int nMax = 500;                  // truncation of the state space (insertions stop at nMax)
    std::array<QueueIntensityParams, 3> levels = DefaultQueueIntensities();   // index 0 = level 1
};

// Stationary distribution of one queue: pi(n+1) = pi(n) * rho(n), rho(n) = lambdaL(n) / (lambdaC(n+1) + lambdaM(n+1)),
// normalised so that sum_{n=0}^{nMax} pi(n) = 1. Returns nMax + 1 values. Throws if a denominator is zero.
std::vector<double> StationaryDistribution(const QueueIntensityParams& params, int nMax);

enum class QrEventType{ Limit, Cancel, Market };

struct QrEvent{
    SimTime time{};
    Side side{};          // side of the queue (Buy = bid queues Q-i, Sell = ask queues Qi)
    int level{};          // 1, 2 or 3
    QrEventType type{};
    OrderId orderId{};    // order inserted, cancelled, or the market (aggressor) order
    int sizeAfter{};      // queue size (AES) right after the event
};

// Queue-reactive background flow. Same usage as NoiseTraders: construct, then Start() schedules its events in the Simulator.
//
// Simulation scheme: the intensities depend on the state, so after every change of state the total rate R over all
// queues is recomputed and the next event is drawn at now + Exp(1/R); the queue and the event type are then chosen
// proportionally to their rates. A version counter invalidates the previously scheduled event (it stays in the
// simulator's heap but does nothing when it fires). Rescheduling at any time is exact because the exponential
// distribution is memoryless.
//
// Link with the real book: a queue's size n is the number of this flow's resting orders at its price. Orders of other
// participants (the market maker) at the same price are not counted in n and are never cancelled by this flow, but they
// do sit in the same FIFO queue, so a market order may fill them instead of a noise order.
class QueueReactiveTraders{
public:
    static constexpr int kLevels = 3;

    QueueReactiveTraders(Simulator& simulator, Exchange& exchange, QueueReactiveConfig config);
    QueueReactiveTraders(const QueueReactiveTraders&) = delete;   // the trade listener captures `this`
    QueueReactiveTraders& operator=(const QueueReactiveTraders&) = delete;

    void Start();   // draws the initial book from the stationary distributions and schedules the first event

    double ReferencePrice() const {return static_cast<double>(config_.bestBidPrice) + 0.5;}
    Price LevelPrice(Side side, int level) const;
    int QueueSize(Side side, int level) const;
    const std::vector<OrderId>& QueueOrders(Side side, int level) const;
    const std::vector<double>& Stationary(int level) const {return stationary_[level - 1];}
    std::uint64_t EventCount() const {return eventCount_;}

    // Time (in seconds) spent by the queue at each size n since Start() or the last ResetOccupancy(), index = n.
    std::vector<double> OccupancyTime(Side side, int level) const;
    void ResetOccupancy();

    void SetEventListener(std::function<void(const QrEvent&)> listener) {eventListener_ = std::move(listener);}

    // Hook for the reference-price dynamics of Models II/III (not implemented yet): called when a best queue
    // (Q-1 or Q1) becomes empty, after the event that emptied it has been fully processed.
    void SetBestQueueDepletedHook(std::function<void(Side)> hook) {depletedHook_ = std::move(hook);}

private:
    static constexpr int kQueues = 2 * kLevels;   // 0..2 = bid levels 1..3, 3..5 = ask levels 1..3

    struct Queue{
        Side side{};
        int level{};
        Price price{};
        std::vector<OrderId> orders;   // resting orders of this flow, in no particular order
        std::vector<double> occupancy; // seconds spent at each size
    };

    static int Index(Side side, int level) {return (side == Side::Buy ? 0 : kLevels) + level - 1;}
    const QueueIntensityParams& Params(const Queue& queue) const {return config_.levels[queue.level - 1];}

    double LimitRate(const Queue& queue) const;
    void Reschedule();
    void OnEvent(std::uint64_t version);

    OrderId InsertOrder(Queue& queue);   // returns 0 if the order traded on arrival instead of resting
    OrderId CancelOrder(Queue& queue);
    OrderId SendMarketOrder(Queue& queue);

    void OnTrade(const Trade& trade);
    void ForgetIfGone(OrderId id);
    void RemoveFromQueue(Queue& queue, OrderId id);
    void AccumulateOccupancy();   // charges the time elapsed since the last change of state to the current sizes
    void FlushDepletions();

    Simulator& simulator_;
    Exchange& exchange_;
    QueueReactiveConfig config_;

    // One generator per purpose (see NoiseTraders): the initial book, the event times/choices, the cancelled order.
    Rng initRng_;
    Rng eventRng_;
    Rng cancelRng_;

    std::array<std::vector<double>, kLevels> stationary_;
    std::array<Queue, kQueues> queues_;
    std::unordered_map<OrderId, int> queueOf_;   // resting order of this flow -> queue index

    std::array<std::array<double, 3>, kQueues> rates_{};   // rates of the scheduled event (valid for version_)
    double totalRate_{0.0};
    std::uint64_t version_{0};
    std::uint64_t eventCount_{0};

    bool inEvent_{false};                 // true while one of our own events is being processed
    std::array<bool, 2> depleted_{};      // best queue emptied, hook pending (0 = bid, 1 = ask)
    SimTime lastChange_{0};

    std::function<void(const QrEvent&)> eventListener_;
    std::function<void(Side)> depletedHook_;
};
