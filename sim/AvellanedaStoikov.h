#pragma once

#include <cmath>
#include <cstdint>

struct AvellanedaStoikovParams{
    double gamma = 0.01;    // Risk aversion coefficient (higher values penalize inventory more strongly)
    double sigma = 1.0;     // Price volatility, measured in ticks per square root of second
    double k = 1.5;         // Order book liquidity parameter controlling how quickly fill intensity decreases with quote distance
    double horizon = 1.0;   // Remaining time until the end of the trading horizon, in seconds
};

struct AsQuotes{
    double reservation{};   
    double spread{};        
    double bid{};
    double ask{};
};

inline AsQuotes ComputeAvellanedaStoikov(double mid, std::int64_t position, const AvellanedaStoikovParams& p){
    AsQuotes quotes;

    quotes.reservation = mid - position * p.gamma * std::pow(p.sigma, 2) * p.horizon;
    const double inventoryTerm = p.gamma * std::pow(p.sigma, 2) * p.horizon;
    const double marketTerm = p.gamma > 0.0 ? (2.0 / p.gamma) * std::log1p(p.gamma / p.k) : 2.0 / p.k;
    quotes.spread = inventoryTerm + marketTerm;
    quotes.bid = quotes.reservation - quotes.spread / 2.0;
    quotes.ask = quotes.reservation + quotes.spread / 2.0;

    return quotes;
}