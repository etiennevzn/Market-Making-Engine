#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

#include "Exchange.h"
#include "Simulator.h"

struct FillRecord{
    SimTime time{};
    Side side{};
    Price price{};
    Quantity quantity{};
};

struct PnlSample{
    SimTime time{};
    std::int64_t position{};
    double mid{};
    double totalPnl{};
};

struct PortfolioSummary{
    std::int64_t position{};
    double realizedPnl{};
    double unrealizedPnl{};
    double totalPnl{};               // = cash + position * mid = realized + unrealized
    std::uint64_t fills{};
    std::uint64_t volume{};          // total quantity traded by us
    std::int64_t maxAbsPosition{};
    double avgAbsPosition{};         // over the 1 s samples
    double maxDrawdown{};            // largest peak-to-trough fall of the total PnL (samples)
    double markout1s{};              // average, per unit, of (mid 1 s after the fill - fill price), sign = our side
    double markout5s{};
    std::uint64_t selfTrades{};      // trades between two of our own orders (must stay 0)

    // Decomposition of the total PnL (spreadPnl + inventoryPnl = totalPnl). Each fill is valued at the reference mid,
    // i.e. the mid the market maker priced its quotes from (SetQuoteMid), or the book mid if it never gave one:
    double spreadPnl{};              // sum over fills of q * (reference mid - price), sign = our side: earned by trading
    double inventoryPnl{};           // sum of position * (change of the reference mid): earned or lost by holding
    double hourlyPnlStd{};           // std of the PnL changes over consecutive 1-hour windows (NaN with fewer than 2)
    std::size_t hourlyWindows{};
    double timeAtLimit{};            // share of the time with |position| >= the position limit (0 if no limit set)
    std::array<double, 4> markoutProfile{};   // markouts after kMarkoutProfile[i], same convention as markout1s

    // Picked-off fills: 100 ms after the fill, the mid has moved against us by at least 1 tick from the reference mid
    // (the price ran over the quote). Counted over the fills whose 100 ms check took place.
    double pickedOffShare{};          // share of the volume
    double pickedOffPnl{};            // sum over these fills of q * (mid 100 ms later - price), sign = our side
};

// Our own book-keeping: which orders are ours, how much of each is left, and what our fills did to
// position, cash and PnL. PnL is expressed in price units (ticks) x quantity.
//
// Fills are recognised from the Exchange trade feed, by order id. Orders must therefore be registered
// BEFORE they are submitted (a marketable order can trade during Submit itself).
class Portfolio{
public:
    static constexpr SimTime kShortHorizon = 1 * kSecond;
    static constexpr SimTime kLongHorizon = 5 * kSecond;
    static constexpr std::array<SimTime, 4> kMarkoutProfile{100 * kMillisecond, 1 * kSecond, 10 * kSecond, 60 * kSecond};
    static constexpr SimTime kRiskWindow = 3600 * kSecond;   // window of hourlyPnlStd

    Portfolio(Simulator& simulator, Exchange& exchange);

    void SetPositionLimit(std::int64_t limit) {positionLimit_ = limit;}   // for timeAtLimit; 0 = no limit
    void SetQuoteMid(double mid) {quoteMid_ = mid;}                       // mid the current quotes were priced from

    void RegisterOrder(OrderId orderId, Side side, Quantity quantity);
    void ForgetOrder(OrderId orderId);
    std::optional<Quantity> Remaining(OrderId orderId) const;

    void StartSampling(SimTime interval = kSecond);

    // Average-cost accounting. Public so it can be unit-tested; normally driven by the trade feed.
    void ApplyFill(Side side, Price price, Quantity quantity);

    std::int64_t Position() const {return position_;}
    double RealizedPnl() const {return realized_;}
    double UnrealizedPnl(double mid) const {return static_cast<double>(position_) * (mid - averageCost_);}
    double TotalPnl(double mid) const {return cash_ + static_cast<double>(position_) * mid;}

    // Mid of the book now; if the book is one-sided, the last mid seen (NaN before the first one).
    double CurrentMid() const;

    PortfolioSummary Summary() const;
    const std::vector<FillRecord>& Fills() const {return fills_;}
    const std::vector<PnlSample>& Samples() const {return samples_;}

private:
    void OnTrade(const Trade& trade, SimTime time);
    void OnOwnFill(OrderId orderId, Side side, const Trade& trade, SimTime time);
    void ApplyFillImpl(Side side, Price price, Quantity quantity);
    void TakeSample();
    void ScheduleMarkout(std::size_t horizonIndex, SimTime horizon, Side side, Price price, Quantity quantity,
                         double referenceMid = 0.0);   // referenceMid: only used at 100 ms (picked-off check)
    double TrackPnlSources(Side side, Price price, Quantity quantity);   // before the fill changes the position; returns the reference mid
    void TrackTimeAtLimit();                                           // idem

    Simulator& simulator_;
    Exchange& exchange_;
    std::unordered_map<OrderId, Quantity> remaining_; // own live orders -> quantity left

    std::int64_t position_{0};
    std::int64_t maxAbsPosition_{0};
    double cash_{0};
    double averageCost_{0};
    double realized_{0};

    std::vector<FillRecord> fills_;
    std::vector<PnlSample> samples_;
    SimTime sampleInterval_{kSecond};
    std::uint64_t volume_{0};
    std::uint64_t selfTrades_{0};
    // Markout horizons: 0 = kShortHorizon, 1 = kLongHorizon, then kMarkoutProfile[0], [2], [3] (its [1] is kShortHorizon).
    static constexpr std::size_t kMarkouts = 5;
    double markoutSum_[kMarkouts]{};
    double markoutQty_[kMarkouts]{};
    mutable double lastMid_;

    std::int64_t positionLimit_{0};
    double quoteMid_;
    double spreadPnl_{0};
    double inventoryPnl_{0};          // up to referenceMid_; the rest is added in Summary()
    double referenceMid_;             // reference mid of the last fill
    SimTime measureStart_{-1};        // StartSampling time; -1 = not started
    SimTime lastPositionChange_{0};
    SimTime atLimitTime_{0};
    double checkedQty_{0};            // volume whose 100 ms picked-off check took place
    double pickedOffQty_{0};
    double pickedOffPnl_{0};
};
