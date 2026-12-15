#include "QueueReactiveTraders.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>

namespace {

enum RateType{ kLimit = 0, kCancel = 1, kMarket = 2 };

} // namespace

double QueueIntensityParams::Limit(int n) const{
    if(n < 0) return 0.0;
    if(n == 0 && limitRateAtZero >= 0.0) return limitRateAtZero;
    if(n < limitKnee) return limitRate;
    return limitRate * std::exp(-static_cast<double>(n - limitKnee) / limitDecay);
}

double QueueIntensityParams::Cancel(int n) const{
    if(n <= 0) return 0.0;
    const double x = static_cast<double>(n);
    return cancelMax * (1.0 - std::exp(-x / cancelScale)) + cancelSlope * x;
}

double QueueIntensityParams::Market(int n) const{
    if(n <= 0 || marketRate <= 0.0) return 0.0;
    return marketRate * std::exp(-static_cast<double>(n - 1) / marketDecay);
}

std::array<QueueIntensityParams, 3> DefaultQueueIntensities(){
    std::array<QueueIntensityParams, 3> levels;

    // Level 1: the busiest queue, the only one hit by market orders; lower insertion rate when empty.
    levels[0].limitRate = 1.0;
    levels[0].limitRateAtZero = 0.6;
    levels[0].limitKnee = 4;
    levels[0].limitDecay = 4.0;
    levels[0].cancelMax = 0.8;
    levels[0].cancelScale = 2.0;
    levels[0].cancelSlope = 0.0;
    levels[0].marketRate = 0.5;
    levels[0].marketDecay = 3.0;

    // Level 2: no market orders, so cancellations alone balance insertions: larger queues.
    levels[1].limitRate = 0.9;
    levels[1].limitKnee = 6;
    levels[1].limitDecay = 5.0;
    levels[1].cancelMax = 0.6;
    levels[1].cancelScale = 3.0;
    levels[1].cancelSlope = 0.02;

    // Level 3: cancellations roughly linear in the queue size.
    levels[2].limitRate = 0.8;
    levels[2].limitKnee = 8;
    levels[2].limitDecay = 6.0;
    levels[2].cancelMax = 0.3;
    levels[2].cancelScale = 3.0;
    levels[2].cancelSlope = 0.06;

    return levels;
}

std::vector<double> StationaryDistribution(const QueueIntensityParams& params, int nMax){
    if(nMax < 0) throw std::invalid_argument("StationaryDistribution: nMax must be non-negative");

    std::vector<double> pi(static_cast<std::size_t>(nMax) + 1, 0.0);
    pi[0] = 1.0;   // unnormalised: pi(n) = prod_{j<n} rho(j)

    for(int n = 0; n < nMax; ++n){
        const double outflow = params.Cancel(n + 1) + params.Market(n + 1);
        if(outflow <= 0.0) throw std::invalid_argument("StationaryDistribution: lambdaC(n) + lambdaM(n) must be positive for n >= 1");
        pi[n + 1] = pi[n] * params.Limit(n) / outflow;
    }

    double sum = 0.0;
    for(const double p : pi) sum += p;
    for(double& p : pi) p /= sum;   // pi(0) = 1 / (1 + sum_k prod_{j<k} rho(j))
    return pi;
}

QueueReactiveTraders::QueueReactiveTraders(Simulator& simulator, Exchange& exchange, QueueReactiveConfig config) :
    simulator_(simulator),
    exchange_(exchange),
    config_(config),
    initRng_(config.seed ^ 0x51ED270B27A43E1DULL),
    eventRng_(config.seed ^ 0x2545F4914F6CDD1DULL),
    cancelRng_(config.seed ^ 0x94D049BB133111EBULL)
{
    if(config_.aesVolume == 0) throw std::invalid_argument("QueueReactiveConfig: aesVolume must be positive");
    if(config_.nMax < 1) throw std::invalid_argument("QueueReactiveConfig: nMax must be at least 1");

    for(int level = 1; level <= kLevels; ++level){
        stationary_[level - 1] = StationaryDistribution(config_.levels[level - 1], config_.nMax);

        Queue& bid = queues_[Index(Side::Buy, level)];
        bid.side = Side::Buy;
        bid.level = level;
        bid.price = config_.bestBidPrice - (level - 1);

        Queue& ask = queues_[Index(Side::Sell, level)];
        ask.side = Side::Sell;
        ask.level = level;
        ask.price = config_.bestBidPrice + level;
    }

    // Our orders can also disappear because someone else traded with them (the market maker crossing the spread,
    // or a market order that first filled the market maker and then one of ours): the sizes must follow.
    exchange_.AddTradeListener([this](const Trade& trade, SimTime){ OnTrade(trade); });
}

Price QueueReactiveTraders::LevelPrice(Side side, int level) const{
    return queues_[Index(side, level)].price;
}

int QueueReactiveTraders::QueueSize(Side side, int level) const{
    return static_cast<int>(queues_[Index(side, level)].orders.size());
}

const std::vector<OrderId>& QueueReactiveTraders::QueueOrders(Side side, int level) const{
    return queues_[Index(side, level)].orders;
}

void QueueReactiveTraders::Start(){
    // Initial book: each queue drawn independently from its stationary distribution (queues are independent in Model I).
    for(Queue& queue : queues_){
        const std::vector<double>& pi = stationary_[queue.level - 1];
        const double u = initRng_.Uniform();

        int size = static_cast<int>(pi.size()) - 1;
        double cumulative = 0.0;
        for(std::size_t n = 0; n < pi.size(); ++n){
            cumulative += pi[n];
            if(u < cumulative){
                size = static_cast<int>(n);
                break;
            }
        }

        for(int k = 0; k < size; ++k) InsertOrder(queue);
    }

    lastChange_ = simulator_.Now();
    Reschedule();
}

double QueueReactiveTraders::LimitRate(const Queue& queue) const{
    const int size = static_cast<int>(queue.orders.size());
    return size >= config_.nMax ? 0.0 : Params(queue).Limit(size);
}

void QueueReactiveTraders::Reschedule(){
    ++version_;   // any event scheduled before is now stale

    totalRate_ = 0.0;
    for(int q = 0; q < kQueues; ++q){
        const Queue& queue = queues_[q];
        const int size = static_cast<int>(queue.orders.size());

        rates_[q][kLimit] = LimitRate(queue);
        rates_[q][kCancel] = Params(queue).Cancel(size);
        rates_[q][kMarket] = queue.level == 1 ? Params(queue).Market(size) : 0.0;   // market orders only at level 1

        totalRate_ += rates_[q][kLimit] + rates_[q][kCancel] + rates_[q][kMarket];
    }

    if(totalRate_ <= 0.0) return;   // absorbing state: nothing can happen any more

    const double seconds = eventRng_.Exponential(1.0 / totalRate_);
    const SimTime delay = std::max<SimTime>(1, static_cast<SimTime>(std::llround(seconds * static_cast<double>(kSecond))));
    const std::uint64_t version = version_;
    simulator_.ScheduleAfter(delay, [this, version]{ OnEvent(version); });
}

void QueueReactiveTraders::OnEvent(std::uint64_t version){
    if(version != version_) return;   // the state changed after this event was drawn

    AccumulateOccupancy();

    // Choose (queue, type) with probability rate / totalRate. The state has not changed since Reschedule(),
    // otherwise the version would differ, so rates_ is still the right table.
    double target = eventRng_.Uniform() * totalRate_;
    int chosenQueue = -1;
    int chosenType = -1;
    bool found = false;
    for(int q = 0; q < kQueues && !found; ++q){
        for(int type = 0; type < 3 && !found; ++type){
            const double rate = rates_[q][type];
            if(rate <= 0.0) continue;
            chosenQueue = q;   // if rounding pushes target past the end, the last positive rate is kept
            chosenType = type;
            if(target < rate) found = true;
            else target -= rate;
        }
    }

    Queue& queue = queues_[chosenQueue];
    OrderId id = 0;

    inEvent_ = true;
    switch(chosenType){
        case kLimit:  id = InsertOrder(queue); break;
        case kCancel: id = CancelOrder(queue); break;
        default:      id = SendMarketOrder(queue); break;
    }
    inEvent_ = false;

    ++eventCount_;
    if(eventListener_){
        eventListener_(QrEvent{simulator_.Now(), queue.side, queue.level, static_cast<QrEventType>(chosenType), id,
                               static_cast<int>(queue.orders.size())});
    }

    FlushDepletions();
    Reschedule();
}

// One resting limit order of one AES at the queue's price. It can trade on arrival only if another participant
// quotes through our fixed price (e.g. the market maker's ask at the price of an empty Q-1): it then joins the queue
// only if something is left resting.
OrderId QueueReactiveTraders::InsertOrder(Queue& queue){
    const OrderId id = exchange_.NextOrderId();
    exchange_.Submit(std::make_shared<Order>(OrderType::GoodTillCancel, id, queue.side, queue.price, config_.aesVolume, config_.participantId));

    if(exchange_.Book().Contains(id)){
        queue.orders.push_back(id);
        queueOf_[id] = Index(queue.side, queue.level);
    }
    return id;
}

// Assumption 3 of the paper: the cancelled order is drawn uniformly among the resting orders of the queue.
// Only this flow's orders are candidates, so the market maker's orders are never cancelled here.
OrderId QueueReactiveTraders::CancelOrder(Queue& queue){
    if(queue.orders.empty()) return 0;   // cannot happen: lambdaC(0) = 0

    const std::size_t count = queue.orders.size();
    const std::size_t index = std::min(count - 1, static_cast<std::size_t>(cancelRng_.Uniform() * static_cast<double>(count)));
    const OrderId id = queue.orders[index];

    RemoveFromQueue(queue, id);
    exchange_.Cancel(id);
    return id;
}

// Market order on queue Q+-1 = FillAndKill of one AES limited to the queue's price: it consumes the front of that
// queue (whoever is there, market maker included) and never sweeps deeper. Our filled orders leave the queue
// through OnTrade().
OrderId QueueReactiveTraders::SendMarketOrder(Queue& queue){
    const Side aggressor = queue.side == Side::Buy ? Side::Sell : Side::Buy;
    const OrderId id = exchange_.NextOrderId();
    exchange_.Submit(std::make_shared<Order>(OrderType::FillAndKill, id, aggressor, queue.price, config_.aesVolume, config_.participantId));
    return id;
}

void QueueReactiveTraders::OnTrade(const Trade& trade){
    const std::size_t before = queueOf_.size();
    ForgetIfGone(trade.GetBidTrade().orderId_);
    ForgetIfGone(trade.GetAskTrade().orderId_);

    // A change caused by someone else: the scheduled event used outdated rates.
    if(queueOf_.size() != before && !inEvent_){
        FlushDepletions();
        Reschedule();
    }
}

// A partially filled order stays in its queue and still counts as one unit (this only happens when another
// participant takes part of a trade; without one, every order is exactly one AES and is filled in one go).
void QueueReactiveTraders::ForgetIfGone(OrderId id){
    const auto it = queueOf_.find(id);
    if(it == queueOf_.end() || exchange_.Book().Contains(id)) return;

    AccumulateOccupancy();
    RemoveFromQueue(queues_[it->second], id);
}

void QueueReactiveTraders::RemoveFromQueue(Queue& queue, OrderId id){
    const auto it = std::find(queue.orders.begin(), queue.orders.end(), id);
    if(it == queue.orders.end()) return;

    *it = queue.orders.back();   // order inside the vector does not matter
    queue.orders.pop_back();
    queueOf_.erase(id);

    if(queue.level == 1 && queue.orders.empty()) depleted_[queue.side == Side::Buy ? 0 : 1] = true;
}

void QueueReactiveTraders::AccumulateOccupancy(){
    const SimTime now = simulator_.Now();
    if(now > lastChange_){
        const double elapsed = static_cast<double>(now - lastChange_) / static_cast<double>(kSecond);
        for(Queue& queue : queues_){
            const std::size_t size = queue.orders.size();
            if(queue.occupancy.size() <= size) queue.occupancy.resize(size + 1, 0.0);
            queue.occupancy[size] += elapsed;
        }
    }
    lastChange_ = now;
}

std::vector<double> QueueReactiveTraders::OccupancyTime(Side side, int level) const{
    const Queue& queue = queues_[Index(side, level)];
    std::vector<double> occupancy = queue.occupancy;

    const SimTime now = simulator_.Now();
    if(now > lastChange_){   // time spent in the current state, not charged yet
        const std::size_t size = queue.orders.size();
        if(occupancy.size() <= size) occupancy.resize(size + 1, 0.0);
        occupancy[size] += static_cast<double>(now - lastChange_) / static_cast<double>(kSecond);
    }
    return occupancy;
}

void QueueReactiveTraders::ResetOccupancy(){
    for(Queue& queue : queues_) queue.occupancy.clear();
    lastChange_ = simulator_.Now();
}

void QueueReactiveTraders::FlushDepletions(){
    for(int s = 0; s < 2; ++s){
        if(!depleted_[s]) continue;
        depleted_[s] = false;
        if(depletedHook_) depletedHook_(s == 0 ? Side::Buy : Side::Sell);
    }
}
