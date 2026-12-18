#include "QrCalibration.h"

#include <cmath>
#include <memory>
#include <optional>
#include <stdexcept>

#include "Exchange.h"
#include "QueueReactiveTraders.h"

double RealizedSigma(const std::vector<double>& samples, double step, int lag){
    if(step <= 0.0 || lag <= 0) throw std::invalid_argument("RealizedSigma: step and lag must be positive");
    const auto size = samples.size();
    const auto shift = static_cast<std::size_t>(lag);
    if(size < shift + 2) throw std::invalid_argument("RealizedSigma: fewer than 2 increments");

    const std::size_t count = size - shift;
    double mean = 0.0;
    for(std::size_t i = 0; i < count; ++i) mean += samples[i + shift] - samples[i];
    mean /= static_cast<double>(count);

    double variance = 0.0;
    for(std::size_t i = 0; i < count; ++i){
        const double d = samples[i + shift] - samples[i] - mean;
        variance += d * d;
    }
    variance /= static_cast<double>(count - 1);
    return std::sqrt(variance / (static_cast<double>(lag) * step));
}

ExponentialFit FitExponential(const std::vector<FillPoint>& points, std::uint64_t minFills){
    // Weighted least squares of y = log lambda on x = delta.
    const auto used = [minFills](const FillPoint& p){ return p.fills > 0 && p.fills >= minFills && p.exposure > 0.0; };
    double sw = 0.0, sx = 0.0, sy = 0.0;
    std::size_t count = 0;
    for(const FillPoint& p : points){
        if(!used(p)) continue;
        const double w = static_cast<double>(p.fills);
        sw += w;
        sx += w * p.delta;
        sy += w * std::log(p.Intensity());
        ++count;
    }
    if(count < 2) throw std::invalid_argument("FitExponential: fewer than 2 points with enough fills");
    const double mx = sx / sw, my = sy / sw;

    double sxx = 0.0, sxy = 0.0, syy = 0.0;
    for(const FillPoint& p : points){
        if(!used(p)) continue;
        const double w = static_cast<double>(p.fills);
        const double dx = p.delta - mx, dy = std::log(p.Intensity()) - my;
        sxx += w * dx * dx;
        sxy += w * dx * dy;
        syy += w * dy * dy;
    }
    if(sxx <= 0.0) throw std::invalid_argument("FitExponential: all points at the same delta");

    const double slope = sxy / sxx;
    ExponentialFit fit;
    fit.k = -slope;
    fit.a = std::exp(my - slope * mx);
    fit.r2 = syy > 0.0 ? (sxy * sxy) / (sxx * syy) : 1.0;
    fit.points = count;
    return fit;
}

namespace {

// Virtual probe quotes: one per (side, offset), reviewed periodically like the market maker's quotes, but never sent to
// the exchange. A real order, even of 1 lot, changes the queue-reactive market: when it is filled instead of a noise
// order, that order keeps part of its volume, still counts as one unit, and its queue no longer empties (with 5 real
// probes per side the reference price moved 93 times an hour instead of 134).
//
// The probe's place in the FIFO queue is tracked with the order ids, which the exchange hands out in increasing order:
// when the probe is placed it takes the next id as a marker, so the orders resting ahead of it are exactly those with a
// smaller id. A real order of 1 lot at that price would have been filled when:
//   - a trade happens at its price on a resting order of its side with a larger id: everything ahead of it is gone;
//   - a trade happens on a resting order of its side at a worse price (lower bid, higher ask): the aggressor went past it;
//   - the best price of the other side reaches it (the price moved towards the probe and the flow inserted there).
class Probes{
public:
    Probes(Simulator& simulator, Exchange& exchange, QueueReactiveTraders& flow, const CalibrationConfig& config) :
        simulator_(simulator), exchange_(exchange), flow_(flow), config_(config),
        fills_(static_cast<std::size_t>(2 * (config.probeOffsets + 1)))
    {
        for(std::size_t i = 0; i < fills_.size(); ++i) fills_[i].delta = 0.5 * static_cast<double>(i + 1);
        for(const Side side : {Side::Buy, Side::Sell})
            for(int offset = 0; offset < config.probeOffsets; ++offset) probes_.push_back(Probe{side, offset});

        exchange_.AddTradeListener([this](const Trade& trade, SimTime time){ OnTrade(trade, time); });
        flow_.SetEventListener([this](const QrEvent&){ CheckCrossing(); });
        flow_.SetPriceMoveListener([this](int, bool){ CheckCrossing(); });
    }

    void Start(SimTime first){ simulator_.Schedule(first, [this]{ Refresh(); }); }

    // From now on, time and fills are counted (the warm-up is over).
    void StartMeasuring(){
        measuring_ = true;
        for(Probe& probe : probes_) probe.since = simulator_.Now();
    }

    const std::vector<FillPoint>& Fills() const {return fills_;}

private:
    struct Probe{
        Side side{};
        int offset{};
        bool live{false};
        Price price{0};
        OrderId marker{0};   // orders with a smaller id are ahead of the probe in its queue
        int bin{-1};         // index of its distance to the mid in fills_
        SimTime since{0};    // start of the exposure not yet counted
    };

    // Best price of the flow on one side, i.e. the best price of the book (the probes are not in it).
    std::optional<Price> BestPrice(Side side) const{
        for(int level = 1; level <= QueueReactiveTraders::kLevels; ++level)
            if(flow_.QueueSize(side, level) > 0) return flow_.LevelPrice(side, level);
        return std::nullopt;
    }

    void Charge(Probe& probe, SimTime until){
        if(measuring_ && probe.live && probe.bin >= 0)
            fills_[static_cast<std::size_t>(probe.bin)].exposure += static_cast<double>(until - probe.since) / kSecond;
        probe.since = until;
    }

    void Fill(Probe& probe, SimTime time){
        Charge(probe, time);
        if(measuring_ && probe.bin >= 0) ++fills_[static_cast<std::size_t>(probe.bin)].fills;
        probe.live = false;
    }

    void OnTrade(const Trade& trade, SimTime time){
        // The resting order is the older one, i.e. the one with the smaller id.
        const OrderId bidId = trade.GetBidTrade().orderId_;
        const OrderId askId = trade.GetAskTrade().orderId_;
        const Side restingSide = bidId < askId ? Side::Buy : Side::Sell;
        const OrderId restingId = std::min(bidId, askId);
        const Price price = trade.GetPrice();

        for(Probe& probe : probes_){
            if(!probe.live || probe.side != restingSide) continue;
            const bool worse = restingSide == Side::Buy ? price < probe.price : price > probe.price;
            if(worse || (price == probe.price && restingId > probe.marker)) Fill(probe, time);
        }
    }

    // Called after every event of the flow and after every move of its reference price (a redraw of the book sends no
    // event): a probe that the best price of the other side has reached would have traded with the incoming order.
    void CheckCrossing(){
        const auto bestBid = BestPrice(Side::Buy);
        const auto bestAsk = BestPrice(Side::Sell);
        for(Probe& probe : probes_){
            if(!probe.live) continue;
            const bool crossed = probe.side == Side::Buy ? (bestAsk && *bestAsk <= probe.price)
                                                         : (bestBid && *bestBid >= probe.price);
            if(crossed) Fill(probe, simulator_.Now());
        }
    }

    void Refresh(){
        const SimTime now = simulator_.Now();
        const auto bestBid = BestPrice(Side::Buy);
        const auto bestAsk = BestPrice(Side::Sell);

        for(Probe& probe : probes_){
            Charge(probe, now);
            if(!bestBid || !bestAsk){   // like the market maker: no mid, no quote
                probe.live = false;
                probe.bin = -1;
                continue;
            }
            const double mid = 0.5 * (static_cast<double>(*bestBid) + static_cast<double>(*bestAsk));
            // Same prices as the naive market maker with offsetTicks = offset.
            const Price target = probe.side == Side::Buy ? static_cast<Price>(std::ceil(mid)) - 1 - probe.offset
                                                         : static_cast<Price>(std::floor(mid)) + 1 + probe.offset;
            probe.bin = static_cast<int>(std::lround(2.0 * std::abs(mid - static_cast<double>(target)))) - 1;
            if(probe.bin < 0 || probe.bin >= static_cast<int>(fills_.size())) throw std::logic_error("probe distance out of range");

            if(!probe.live || probe.price != target){   // keep the place in the queue if the price is unchanged
                probe.live = true;
                probe.price = target;
                probe.marker = exchange_.NextOrderId();
            }
        }
        simulator_.ScheduleAfter(config_.refreshInterval, [this]{ Refresh(); });
    }

    Simulator& simulator_;
    Exchange& exchange_;
    QueueReactiveTraders& flow_;
    const CalibrationConfig& config_;
    std::vector<Probe> probes_;
    std::vector<FillPoint> fills_;
    bool measuring_ = false;
};

} // namespace

CalibrationResult Calibrate(const CalibrationConfig& config){
    if(config.hours <= 0.0 || config.warmupSeconds < 0.0 || config.sampleStep <= 0.0)
        throw std::invalid_argument("Calibrate: hours and sampleStep must be positive, warmupSeconds non-negative");
    if(config.probes && (config.probeOffsets <= 0 || config.refreshInterval <= 0))
        throw std::invalid_argument("Calibrate: probeOffsets and refreshInterval must be positive");

    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveConfig flowConfig;
    flowConfig.seed = config.seed;
    flowConfig.theta = config.theta;
    flowConfig.thetaReinit = config.thetaReinit;
    QueueReactiveTraders flow{simulator, exchange, flowConfig};

    std::unique_ptr<Probes> probes;
    if(config.probes) probes = std::make_unique<Probes>(simulator, exchange, flow, config);

    flow.Start();
    if(probes) probes->Start(0);

    const auto warmup = static_cast<SimTime>(std::llround(config.warmupSeconds * kSecond));
    const auto step = static_cast<SimTime>(std::llround(config.sampleStep * kSecond));
    simulator.RunUntil(warmup);
    if(probes) probes->StartMeasuring();
    const QrPriceCounters before = flow.PriceCounters();

    // The reference price is sampled on a regular grid: it is the price of the model, without the jumps of the
    // mid-price when a best queue is empty.
    const auto count = static_cast<std::size_t>(std::llround(config.hours * 3600.0 / config.sampleStep));
    std::vector<double> samples;
    samples.reserve(count + 1);
    samples.push_back(flow.ReferencePrice());
    for(std::size_t i = 1; i <= count; ++i){
        simulator.RunUntil(warmup + static_cast<SimTime>(i) * step);
        samples.push_back(flow.ReferencePrice());
    }

    CalibrationResult result;
    for(const int horizon : config.horizons){
        const double lag = horizon / config.sampleStep;
        const auto lagSamples = static_cast<int>(std::lround(lag));
        if(lagSamples <= 0 || std::abs(lag - lagSamples) > 1e-9)
            throw std::invalid_argument("Calibrate: horizons must be positive multiples of sampleStep");
        if(samples.size() < static_cast<std::size_t>(lagSamples) + 2) continue;   // run too short for this horizon
        result.sigma.push_back(SigmaPoint{static_cast<double>(horizon), RealizedSigma(samples, config.sampleStep, lagSamples),
                                          samples.size() - static_cast<std::size_t>(lagSamples)});
    }

    result.movesPerHour = static_cast<double>(flow.PriceCounters().moves - before.moves) / config.hours;
    if(probes){
        result.fills = probes->Fills();
        try{
            result.fit = FitExponential(result.fills, config.minFills);
            result.fitted = true;
        }catch(const std::invalid_argument&){
            result.fitted = false;
        }
    }
    return result;
}
