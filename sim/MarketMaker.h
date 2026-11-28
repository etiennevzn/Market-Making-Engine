#pragma once

#include <cstdint>
#include <optional>

#include "Exchange.h"
#include "Portfolio.h"
#include "Simulator.h"
#include "AvellanedaStoikov.h"

enum class Strategy{ Naive, AvellanedaStoikov };

struct MarketMakerConfig{
    ParticipantId participantId = 1;
    SimTime quoteInterval = 100 * kMillisecond; // how often the quotes are reviewed
    Price offsetTicks = 0;                      // 0 = first tick on each side of the mid, 1 = one tick further away, ...
    Quantity quoteSize = 10;
    std::int64_t maxPosition = 200;             // hard inventory limit (units, long or short)
    Strategy strategy = Strategy::Naive;
    AvellanedaStoikovParams avellaneda;  
};


class NaiveMarketMaker{
public:
    NaiveMarketMaker(Simulator& simulator, Exchange& exchange, Portfolio& portfolio, MarketMakerConfig config);

    void Start(SimTime firstRefresh); // schedules the first review at this simulated time

private:
    struct Quote{
        OrderId id{0};   // 0 = no live quote
        Price price{0};
    };

    void Refresh();
    bool StillValid(const Quote& quote, std::optional<Price> target, Quantity desired) const;
    void Drop(Quote& quote);
    void Place(Side side, Price price, Quantity quantity, Quote& quote);
    std::optional<Price> BestBidExcludingOwn() const;
    std::optional<Price> BestAskExcludingOwn() const;

    Simulator& simulator_;
    Exchange& exchange_;
    Portfolio& portfolio_;
    MarketMakerConfig config_;
    Quote bid_;
    Quote ask_;
};
