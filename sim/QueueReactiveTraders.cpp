#include "QueueReactiveTraders.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>
#include <stdexcept>

namespace {

enum RateType{ kLimit = 0, kCancel = 1, kMarket = 2 };

} // namespace

double IntensityCurve::operator()(int n) const{
    if(points.empty()) return 0.0;
    if(n <= points.front().first) return points.front().second;
    if(n >= points.back().first) return points.back().second;

    // First point strictly to the right of n, then linear interpolation with the one before it.
    const auto right = std::upper_bound(points.begin(), points.end(), n,
                                        [](int value, const std::pair<int, double>& point){ return value < point.first; });
    const auto left = std::prev(right);
    const double t = static_cast<double>(n - left->first) / static_cast<double>(right->first - left->first);
    return left->second + t * (right->second - left->second);
}

// All values are read on Fig. 2 of Huang, Lehalle & Rosenbaum (2014), France Telecom, in events per second,
// queue sizes in AES. Points are denser where the curves move fast (small n).
std::array<QueueIntensityParams, 3> DefaultQueueIntensities(){
    std::array<QueueIntensityParams, 3> levels;

    // ---- Insertion (left panel of Fig. 2)
    // Q+-1: about constant, with a much smaller value at n = 0 (posting alone in an empty best queue is risky).
    levels[0].limit.points = {{0, 0.27}, {1, 0.62}, {2, 0.57}, {4, 0.57}, {6, 0.60}, {10, 0.67}, {14, 0.72},
                              {18, 0.75}, {25, 0.74}, {30, 0.70}, {40, 0.67}, {50, 0.68}};
    // Q+-2: very high at n = 0 (traders post in a small second queue to gain priority), then decreasing.
    levels[1].limit.points = {{0, 2.85}, {1, 1.27}, {2, 0.92}, {3, 0.83}, {4, 0.76}, {6, 0.71}, {8, 0.65},
                              {10, 0.60}, {12, 0.55}, {15, 0.50}, {20, 0.46}, {30, 0.44}, {40, 0.50}, {50, 0.54}};
    // Q+-3: same behaviour as Q+-2, with a faster decrease.
    levels[2].limit.points = {{0, 3.12}, {1, 0.95}, {2, 0.65}, {3, 0.55}, {4, 0.48}, {5, 0.45}, {10, 0.45},
                              {15, 0.41}, {20, 0.42}, {25, 0.44}, {30, 0.48}, {35, 0.53}, {40, 0.57}, {50, 0.58}};

    // ---- Cancellation (middle panel)
    // Q+-1: increasing and concave up to n ~ 20, then flat / slightly decreasing.
    levels[0].cancel.points = {{1, 0.225}, {2, 0.39}, {3, 0.46}, {4, 0.50}, {5, 0.54}, {6, 0.58}, {8, 0.655},
                               {10, 0.71}, {12, 0.765}, {14, 0.80}, {16, 0.83}, {20, 0.86}, {25, 0.85}, {30, 0.82},
                               {40, 0.79}, {50, 0.72}};
    // Q+-2: reaches its plateau (~0.57) very quickly.
    levels[1].cancel.points = {{1, 0.43}, {2, 0.51}, {3, 0.56}, {5, 0.59}, {8, 0.595}, {10, 0.585}, {15, 0.56},
                               {20, 0.55}, {30, 0.54}, {40, 0.58}, {50, 0.61}};
    // Q+-3: large at n = 1 (traders alone in the queue cancel quickly), then almost linear.
    // The last point (n = 100) is NOT on the figure: it extends the linear trend (~0.006 /s per AES) beyond n = 50.
    levels[2].cancel.points = {{1, 0.50}, {2, 0.285}, {4, 0.31}, {6, 0.35}, {8, 0.375}, {10, 0.38}, {15, 0.405},
                               {20, 0.44}, {25, 0.48}, {30, 0.515}, {35, 0.56}, {40, 0.595}, {50, 0.62}, {100, 0.92}};

    // ---- Market orders (right panel): only at Q+-1, peak at n = 1 then fast decrease to a floor of ~0.07.
    levels[0].market.points = {{1, 0.247}, {2, 0.194}, {3, 0.151}, {4, 0.121}, {5, 0.104}, {6, 0.094}, {7, 0.088},
                               {8, 0.082}, {10, 0.075}, {12, 0.073}, {20, 0.072}, {30, 0.075}, {40, 0.09}, {50, 0.095}};

    return levels;
}

std::vector<double> StationaryDistribution(const QueueIntensityParams& params, int nMax){
    if(nMax < 0) throw std::invalid_argument("StationaryDistribution: nMax must be non-negative");
    for(const IntensityCurve* curve : {&params.limit, &params.cancel, &params.market}){
        for(std::size_t i = 0; i < curve->points.size(); ++i){
            if(curve->points[i].second < 0.0) throw std::invalid_argument("StationaryDistribution: intensities must be non-negative");
            if(i > 0 && curve->points[i].first <= curve->points[i - 1].first)
                throw std::invalid_argument("StationaryDistribution: curve points must have strictly increasing n");
        }
    }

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
    cancelRng_(config.seed ^ 0x94D049BB133111EBULL),
    priceRng_(config.seed ^ 0xBF58476D1CE4E5B9ULL),
    redrawRng_(config.seed ^ 0x9FB21C651E98DF25ULL),
    bestBid_(config.bestBidPrice)
{
    if(config_.aesVolume == 0) throw std::invalid_argument("QueueReactiveConfig: aesVolume must be positive");
    if(config_.nMax < 1) throw std::invalid_argument("QueueReactiveConfig: nMax must be at least 1");
    if(config_.theta < 0.0 || config_.theta > 1.0) throw std::invalid_argument("QueueReactiveConfig: theta must be in [0, 1]");
    if(config_.thetaReinit < 0.0 || config_.thetaReinit > 1.0) throw std::invalid_argument("QueueReactiveConfig: thetaReinit must be in [0, 1]");

    for(int level = 1; level <= kLevels; ++level){
        stationary_[level - 1] = StationaryDistribution(config_.levels[level - 1], config_.nMax);

        Queue& bid = queues_[Index(Side::Buy, level)];
        bid.side = Side::Buy;
        bid.level = level;

        Queue& ask = queues_[Index(Side::Sell, level)];
        ask.side = Side::Sell;
        ask.level = level;
    }
    SetPrices();

    // Our orders can also disappear because someone else traded with them (the market maker crossing the spread,
    // or a market order that first filled the market maker and then one of ours): the sizes must follow.
    exchange_.AddTradeListener([this](const Trade& trade, SimTime){ OnTrade(trade); });

    // The queue sizes then depend on the orders of the others: every change they make to the book can change them.
    if(config_.countOtherOrders) exchange_.AddBookListener([this]{ OnBookChange(); });
}

Price QueueReactiveTraders::LevelPrice(Side side, int level) const{
    return queues_[Index(side, level)].price;
}

int QueueReactiveTraders::QueueSize(Side side, int level) const{
    return static_cast<int>(queues_[Index(side, level)].orders.size());
}

int QueueReactiveTraders::TotalQueueSize(Side side, int level) const{
    return TotalSize(queues_[Index(side, level)]);
}

int QueueReactiveTraders::OtherUnits(const Queue& queue) const{
    if(!config_.countOtherOrders) return 0;
    const Quantity total = exchange_.Book().QuantityAt(queue.side, queue.price);
    Quantity own = 0;
    for(const OrderId id : queue.orders)
        if(const auto remaining = exchange_.Book().RemainingQuantity(id)) own += *remaining;
    const Quantity others = total > own ? total - own : 0;
    return static_cast<int>((others + config_.aesVolume - 1) / config_.aesVolume);   // a started unit counts as one
}

int QueueReactiveTraders::TotalSize(const Queue& queue) const{
    return static_cast<int>(queue.orders.size()) + OtherUnits(queue);
}

const std::vector<OrderId>& QueueReactiveTraders::QueueOrders(Side side, int level) const{
    return queues_[Index(side, level)].orders;
}

void QueueReactiveTraders::SetPrices(){
    for(int level = 1; level <= kLevels; ++level){
        queues_[Index(Side::Buy, level)].price = bestBid_ - (level - 1);
        queues_[Index(Side::Sell, level)].price = bestBid_ + level;
    }
}

// Inverse of the cumulative distribution of pi.
int QueueReactiveTraders::DrawSize(int level, Rng& rng) const{
    const std::vector<double>& pi = stationary_[level - 1];
    const double u = rng.Uniform();

    double cumulative = 0.0;
    for(std::size_t n = 0; n < pi.size(); ++n){
        cumulative += pi[n];
        if(u < cumulative) return static_cast<int>(n);
    }
    return static_cast<int>(pi.size()) - 1;
}

// The size drawn is the size of the whole queue: with countOtherOrders, the others' orders already there count in it.
void QueueReactiveTraders::Fill(Queue& queue, Rng& rng){
    const int size = DrawSize(queue.level, rng) - OtherUnits(queue);
    for(int k = 0; k < size; ++k) InsertOrder(queue);
}

void QueueReactiveTraders::Start(){
    // Initial book: each queue drawn independently from its stationary distribution (queues are independent in Model I).
    for(Queue& queue : queues_) Fill(queue, initRng_);

    for(int s = 0; s < 2; ++s) bestEmpty_[s] = TotalSize(queues_[Index(s == 0 ? Side::Buy : Side::Sell, 1)]) == 0;
    lastChange_ = simulator_.Now();
    started_ = true;
    Reschedule();
}

void QueueReactiveTraders::SnapshotSizes(){
    for(int q = 0; q < kQueues; ++q) sizes_[q] = TotalSize(queues_[q]);
}

// Someone else posted, cancelled or traded: if a queue size changed, the scheduled event used outdated rates.
void QueueReactiveTraders::OnBookChange(){
    if(!started_ || inEvent_) return;   // our own changes are handled where they are made

    bool changed = false;
    for(int q = 0; q < kQueues && !changed; ++q) changed = TotalSize(queues_[q]) != sizes_[q];
    if(!changed) return;

    AccumulateOccupancy();   // the time since the last change is charged to the sizes in force until now (sizes_)
    DetectDepletions();
    FlushDepletions();
    Reschedule();
}

void QueueReactiveTraders::DetectDepletions(){
    for(int s = 0; s < 2; ++s){
        const bool empty = TotalSize(queues_[Index(s == 0 ? Side::Buy : Side::Sell, 1)]) == 0;
        if(empty && !bestEmpty_[s]) depleted_[s] = true;
        bestEmpty_[s] = empty;
    }
}

void QueueReactiveTraders::Reschedule(){
    ++version_;   // any event scheduled before is now stale

    SnapshotSizes();
    totalRate_ = 0.0;
    for(int q = 0; q < kQueues; ++q){
        const Queue& queue = queues_[q];
        const int size = sizes_[q];
        const int own = static_cast<int>(queue.orders.size());

        rates_[q][kLimit] = size >= config_.nMax ? 0.0 : Params(queue).Limit(size);
        rates_[q][kCancel] = Params(queue).Cancel(size);
        if(own < size) rates_[q][kCancel] *= static_cast<double>(own) / static_cast<double>(size);   // only our share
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
                               TotalSize(queue)});
    }

    if(config_.countOtherOrders) DetectDepletions();   // otherwise RemoveFromQueue flags the depletions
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

    // A change caused by someone else: the scheduled event used outdated rates. (With countOtherOrders, OnBookChange
    // handles it: it runs after every change of the book by someone else, trades included.)
    if(queueOf_.size() != before && !inEvent_ && !config_.countOtherOrders){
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

    // With countOtherOrders the queue is not empty while others are in it: DetectDepletions decides instead.
    if(!config_.countOtherOrders && queue.level == 1 && queue.orders.empty()) depleted_[queue.side == Side::Buy ? 0 : 1] = true;
}

void QueueReactiveTraders::AccumulateOccupancy(){
    const SimTime now = simulator_.Now();
    if(now > lastChange_){
        const double elapsed = static_cast<double>(now - lastChange_) / static_cast<double>(kSecond);
        for(int q = 0; q < kQueues; ++q){   // the sizes in force since the last change (taken by Reschedule)
            Queue& queue = queues_[q];
            const auto size = static_cast<std::size_t>(sizes_[q]);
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
        const auto size = static_cast<std::size_t>(sizes_[Index(side, level)]);
        if(occupancy.size() <= size) occupancy.resize(size + 1, 0.0);
        occupancy[size] += static_cast<double>(now - lastChange_) / static_cast<double>(kSecond);
    }
    return occupancy;
}

void QueueReactiveTraders::ResetOccupancy(){
    for(Queue& queue : queues_) queue.occupancy.clear();
    lastChange_ = simulator_.Now();
}

// Called once the event (ours or someone else's trade) that emptied a best queue is fully processed, before Reschedule().
void QueueReactiveTraders::FlushDepletions(){
    for(int s = 0; s < 2; ++s){
        if(!depleted_[s]) continue;
        depleted_[s] = false;

        const Side side = s == 0 ? Side::Buy : Side::Sell;
        if(depletedHook_) depletedHook_(side);

        const std::uint64_t movesBefore = priceCounters_.moves;
        OnBestQueueDepleted(side);
        if(priceCounters_.moves != movesBefore){
            depleted_ = {};   // the queues were relabelled: a pending flag on the other side no longer means anything
            return;
        }
    }
}

// The mid-price has just moved away from the emptied side; the reference price follows it with probability theta.
void QueueReactiveTraders::OnBestQueueDepleted(Side side){
    if(config_.theta <= 0.0) return;   // Model I: no draw at all
    if(TotalQueueSize(side, 1) != 0) return;
    if(!priceRng_.Bernoulli(config_.theta)) return;

    const bool reinit = config_.thetaReinit > 0.0 && priceRng_.Bernoulli(config_.thetaReinit);
    MoveReferencePrice(side == Side::Sell ? +1 : -1, reinit);
}

// Slides the window of queues by one tick. Our orders keep their price; only the label of their queue changes.
void QueueReactiveTraders::MoveReferencePrice(int direction, bool reinit){
    AccumulateOccupancy();   // time spent before the move is charged to the old sizes
    const bool wasInEvent = inEvent_;
    inEvent_ = true;         // trades during the move (orders posted against the market maker) must not reschedule

    // Order lists by price, lowest first, then slide them: going up, every list moves one step towards the lowest
    // price (the old Q1 becomes Q-1, ...) and the lowest one leaves the window; going down, the opposite.
    std::array<std::vector<OrderId>, kQueues> lists;
    for(int k = 0; k < kQueues; ++k) lists[k] = std::move(queues_[kByPrice[k]].orders);

    std::vector<OrderId> leaving;
    if(direction > 0){
        leaving = std::move(lists[0]);
        for(int k = 0; k + 1 < kQueues; ++k) lists[k] = std::move(lists[k + 1]);
        lists[kQueues - 1].clear();
    }else{
        leaving = std::move(lists[kQueues - 1]);
        for(int k = kQueues - 1; k > 0; --k) lists[k] = std::move(lists[k - 1]);
        lists[0].clear();
    }

    bestBid_ += direction;
    SetPrices();
    queueOf_.clear();
    for(int k = 0; k < kQueues; ++k){
        queues_[kByPrice[k]].orders = std::move(lists[k]);
        for(const OrderId id : queues_[kByPrice[k]].orders) queueOf_[id] = kByPrice[k];
    }

    // The queue that left the window is no longer tracked: its orders are cancelled.
    for(const OrderId id : leaving) exchange_.Cancel(id);

    if(reinit){
        // Exogenous information: everybody reposts around the new price, the book is redrawn from pi.
        for(Queue& queue : queues_){
            for(const OrderId id : queue.orders){
                exchange_.Cancel(id);
                queueOf_.erase(id);
            }
            queue.orders.clear();
        }
        for(Queue& queue : queues_) Fill(queue, redrawRng_);
        ++priceCounters_.reinits;
    }else{
        // Only the queue entering the window (Q3 going up, Q-3 going down) is new: drawn from pi.
        Fill(queues_[kByPrice[direction > 0 ? kQueues - 1 : 0]], redrawRng_);
    }

    // The best queues are new: a queue that is empty now (the old Q1 becoming Q-1 going up) was not emptied by an event.
    for(int s = 0; s < 2; ++s) bestEmpty_[s] = TotalSize(queues_[Index(s == 0 ? Side::Buy : Side::Sell, 1)]) == 0;

    inEvent_ = wasInEvent;
    ++priceCounters_.moves;
    if(direction > 0) ++priceCounters_.up; else ++priceCounters_.down;
    if(priceListener_) priceListener_(direction, reinit);
}
