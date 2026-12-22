#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <utility>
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

// The paper gives no formula for the intensities: it estimates them point by point from market data (one value per
// queue size n, Fig. 2). We therefore describe each intensity as a curve through (n, value) points, joined by straight
// lines: the defaults are values read on Fig. 2, so every number can be checked against the figure.
// Before the first point the curve keeps its first value, after the last point it keeps its last value.
struct IntensityCurve{
    std::vector<std::pair<int, double>> points;   // (queue size in AES, events per second), n strictly increasing

    double operator()(int n) const;   // 0 if there is no point
};

// Intensities of one queue, in events per second, as functions of its size n (in AES).
// Cancellations and market orders are 0 at n = 0 whatever the curve says (there is nothing to remove).
struct QueueIntensityParams{
    IntensityCurve limit;    // lambdaL(n)
    IntensityCurve cancel;   // lambdaC(n)
    IntensityCurve market;   // lambdaM(n), empty = no market orders on this queue

    double Limit(int n) const {return n < 0 ? 0.0 : limit(n);}
    double Cancel(int n) const {return n <= 0 ? 0.0 : cancel(n);}
    double Market(int n) const {return n <= 0 ? 0.0 : market(n);}
};

// Default intensities for levels 1, 2, 3 (identical on both sides: bid/ask symmetry), read on Fig. 2 of the paper
// (France Telecom). See the .cpp for the points and the two departures from the figure:
//   - market orders only hit level 1 (the paper measures at most 0.02 /s at Q+-2 and Q+-3): a market order is a
//     FillAndKill limited to the price of Q+-1, so it never sweeps deeper levels;
//   - beyond n = 50 (the end of the figure) the cancellation at level 3 keeps growing linearly, as the paper describes
//     it; a flat extension would give lambdaC ~ lambdaL there and an almost infinite queue.
std::array<QueueIntensityParams, 3> DefaultQueueIntensities();

struct QueueReactiveConfig{
    std::uint64_t seed = 42;
    Price bestBidPrice = 10'000;     // initial price of Q-1, in ticks; Qi is at bestBidPrice + i, Q-i at bestBidPrice - (i - 1)
    Quantity aesVolume = 10;         // volume of one AES unit, i.e. of every order sent by this flow
    ParticipantId participantId = Constants::NoParticipant;   // must differ from the market maker's id
    int nMax = 500;                  // truncation of the state space (insertions stop at nMax)
    std::array<QueueIntensityParams, 3> levels = DefaultQueueIntensities();   // index 0 = level 1

    // Model III (section 3.1 of the paper). With both at 0 the reference price never moves: Model I.
    double theta = 0.0;              // probability that the reference price moves when a best queue becomes empty
    double thetaReinit = 0.0;        // probability, when it moves, that the whole book is redrawn from pi (exogenous news)

    // false: a queue's size n counts this flow's orders only; the orders of other participants (the market maker) sit
    // in the same FIFO queue but the flow does not see them.
    // true: n is the size of the whole queue, as in the paper (whose intensities were measured on the whole book):
    // n = this flow's orders + ceil(volume of the others / aesVolume). Then
    //   - the limit and market order intensities use this n;
    //   - the cancellation intensity is lambdaC(n) * (own orders / n): the others cancel their orders themselves, this
    //     flow only cancels its own share (assumption 4 of the paper, section 2.5);
    //   - a best queue is empty when nobody is left in it, the others included;
    //   - when a queue is drawn from pi (entering the window, redraw), the n drawn is the whole queue: the flow only
    //     posts what is missing;
    //   - any change of the book by someone else (an order posted, cancelled or traded) updates the intensities.
    // Without other participants both settings give exactly the same flow.
    bool countOtherOrders = false;
};

struct QrPriceCounters{
    std::uint64_t moves{};           // reference price moves (up + down)
    std::uint64_t up{};
    std::uint64_t down{};
    std::uint64_t reinits{};         // moves followed by a full redraw of the book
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
// Link with the real book: by default a queue's size n is the number of this flow's resting orders at its price. Orders
// of other participants (the market maker) at the same price are not counted in n, but they do sit in the same FIFO
// queue, so a market order may fill them instead of a noise order. With countOtherOrders they are counted (see the
// config). In both cases this flow never cancels them.
//
// Reference price (Model III, section 3.1 of the paper). When a best queue becomes empty (its last order cancelled or
// consumed by a market order, by this flow or by someone else), the mid-price moves: with probability theta the reference
// price follows it by one tick, towards the emptied side (Q1 empty -> up, Q-1 empty -> down). The window of 6 queues then
// slides by one tick and the queues take the size of their neighbour: going up, the new Q-1 is the old (empty) Q1, the new
// Q1 the old Q2, ..., and the new Q3 is drawn from its stationary distribution. The real orders do not move, only their
// label: the orders of the queue that leaves the window (old Q-3 going up) are cancelled, so that the flow keeps no
// untracked order. With probability thetaReinit (given a move) the whole book is instead redrawn from pi around the new
// price, as if traders had reacted at once to external information.
// The paper's third trigger, "a limit order inserted inside the spread while a best queue is empty", has no equivalent
// in Model I (an insertion at an empty Q1 is an ask that refills it), so it is not modelled: when the price does not
// move (probability 1 - theta) the spread stays 2 ticks wide until the empty queue refills.
class QueueReactiveTraders{
public:
    static constexpr int kLevels = 3;

    QueueReactiveTraders(Simulator& simulator, Exchange& exchange, QueueReactiveConfig config);
    QueueReactiveTraders(const QueueReactiveTraders&) = delete;   // the trade listener captures `this`
    QueueReactiveTraders& operator=(const QueueReactiveTraders&) = delete;

    void Start();   // draws the initial book from the stationary distributions and schedules the first event

    double ReferencePrice() const {return static_cast<double>(bestBid_) + 0.5;}   // half a tick above Q-1
    Price LevelPrice(Side side, int level) const;
    int QueueSize(Side side, int level) const;        // this flow's orders
    int TotalQueueSize(Side side, int level) const;   // the n the intensities use: QueueSize, plus the others if countOtherOrders
    const std::vector<OrderId>& QueueOrders(Side side, int level) const;
    const std::vector<double>& Stationary(int level) const {return stationary_[level - 1];}
    std::uint64_t EventCount() const {return eventCount_;}
    const QrPriceCounters& PriceCounters() const {return priceCounters_;}

    // Time (in seconds) spent by the queue at each size n (TotalQueueSize) since Start() or the last ResetOccupancy(), index = n.
    std::vector<double> OccupancyTime(Side side, int level) const;
    void ResetOccupancy();

    void SetEventListener(std::function<void(const QrEvent&)> listener) {eventListener_ = std::move(listener);}

    // Called when a best queue (Q-1 or Q1) becomes empty, after the event that emptied it has been fully processed
    // and before the reference price possibly moves.
    void SetBestQueueDepletedHook(std::function<void(Side)> hook) {depletedHook_ = std::move(hook);}

    // Called after each move of the reference price: direction +1 (up) or -1 (down), and whether the book was redrawn.
    void SetPriceMoveListener(std::function<void(int direction, bool reinit)> listener) {priceListener_ = std::move(listener);}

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

    // Queue indices sorted by price, lowest first: Q-3, Q-2, Q-1, Q1, Q2, Q3.
    static constexpr std::array<int, kQueues> kByPrice{2, 1, 0, 3, 4, 5};

    int DrawSize(int level, Rng& rng) const;   // a queue size drawn from pi of that level
    void Fill(Queue& queue, Rng& rng);         // a queue without own orders: brings its size to a size drawn from pi

    int OtherUnits(const Queue& queue) const;  // ceil(volume of the others / aesVolume); 0 unless countOtherOrders
    int TotalSize(const Queue& queue) const;
    void OnBookChange();                       // countOtherOrders: the book was changed by someone else
    void DetectDepletions();                   // countOtherOrders: a best queue whose total size just became 0
    void SnapshotSizes();                      // sizes in force from now on (occupancy, change detection)
    void SetPrices();                          // queue prices from bestBid_
    void OnBestQueueDepleted(Side side);       // Model III: maybe move the reference price
    void MoveReferencePrice(int direction, bool reinit);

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

    // One generator per purpose (see NoiseTraders): the initial book, the event times/choices, the cancelled order,
    // the Model III decisions (move? redraw?) and the queue sizes drawn after a move.
    Rng initRng_;
    Rng eventRng_;
    Rng cancelRng_;
    Rng priceRng_;
    Rng redrawRng_;

    Price bestBid_;   // current price of Q-1
    QrPriceCounters priceCounters_;

    std::array<std::vector<double>, kLevels> stationary_;
    std::array<Queue, kQueues> queues_;
    std::unordered_map<OrderId, int> queueOf_;   // resting order of this flow -> queue index

    std::array<std::array<double, 3>, kQueues> rates_{};   // rates of the scheduled event (valid for version_)
    double totalRate_{0.0};
    std::uint64_t version_{0};
    std::uint64_t eventCount_{0};

    bool inEvent_{false};                 // true while one of our own events is being processed
    bool started_{false};
    std::array<bool, 2> depleted_{};      // best queue emptied, hook pending (0 = bid, 1 = ask)
    std::array<bool, 2> bestEmpty_{};     // countOtherOrders: was the best queue empty at the last check
    std::array<int, kQueues> sizes_{};    // TotalSize of each queue since the last change of state
    SimTime lastChange_{0};

    std::function<void(const QrEvent&)> eventListener_;
    std::function<void(Side)> depletedHook_;
    std::function<void(int, bool)> priceListener_;
};
