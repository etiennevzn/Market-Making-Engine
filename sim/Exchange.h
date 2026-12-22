#pragma once

#include <functional>
#include <vector>

#include "Orderbook.h"
#include "Simulator.h"

// The "venue" every participant (noise traders, later the market maker) talks to.
// It wraps the Orderbook and broadcasts every trade, with its timestamp, to the listeners (stats, PnL tracking...).
// Trades that happen on a RESTING order are only visible here: AddOrder() returns them to the aggressor only.
class Exchange{
public:
    using TradeListener = std::function<void(const Trade&, SimTime)>;
    using BookListener = std::function<void()>;

    explicit Exchange(Simulator& simulator) : simulator_(simulator) {}

    Orderbook& Book() {return book_;}
    const Orderbook& Book() const {return book_;}

    OrderId NextOrderId() {return nextOrderId_++;}
    void AddTradeListener(TradeListener listener) {listeners_.push_back(std::move(listener));}

    // Called after every Submit, Modify and Cancel, whoever sent it, once the trade listeners have run: the book may
    // have changed (an order resting, leaving or trading). Lets a participant react to the orders of the others.
    void AddBookListener(BookListener listener) {bookListeners_.push_back(std::move(listener));}

    Trades Submit(OrderPointer order){
        Trades trades = Publish(book_.AddOrder(std::move(order)));
        NotifyBookChange();
        return trades;
    }

    Trades Modify(OrderModify modify){
        Trades trades = Publish(book_.ModifyOrder(std::move(modify)));
        NotifyBookChange();
        return trades;
    }

    void Cancel(OrderId orderId){
        book_.CancelOrder(orderId);
        NotifyBookChange();
    }

private:
    Trades Publish(Trades trades){
        for(const auto& trade : trades)
            for(const auto& listener : listeners_) listener(trade, simulator_.Now());
        return trades;
    }

    void NotifyBookChange(){
        for(const auto& listener : bookListeners_) listener();
    }

    Simulator& simulator_;
    Orderbook book_{false}; //no wall-clock thread: simulated time only
    OrderId nextOrderId_{1};
    std::vector<TradeListener> listeners_;
    std::vector<BookListener> bookListeners_;
};
