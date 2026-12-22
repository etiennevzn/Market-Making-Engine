#pragma once

#include <vector>

#include "MarketMaker.h"
#include "NoiseTraders.h"
#include "Portfolio.h"
#include "StatsCollector.h"

// One simulation of the market maker against a background order flow: the code shared by mm_run, mm_bench and the tests.

enum class Market{ Noise, QueueReactive };

struct ScenarioConfig{
    Market market = Market::Noise;
    NoiseConfig noise;                 // noise market; its seed and initialFair are also used by the queue-reactive flow
    double theta = 0.7;                // queue-reactive market (Model III, the paper's calibration)
    double thetaReinit = 0.85;
    bool countOtherOrders = false;     // queue-reactive market: the flow sees the market maker's orders (QueueReactiveConfig)
    MarketMakerConfig maker;
    double warmupSeconds = 10.0;       // the market runs alone, then the market maker starts and the measures begin
    double durationSeconds = 300.0;    // after the warm-up
};

struct ScenarioResult{
    MarketSummary market;
    PortfolioSummary portfolio;
    std::vector<PnlSample> samples;    // every second
    double priceMovesPerHour{};        // queue-reactive market: moves of its reference price after the warm-up; 0 otherwise
    // Queue-reactive market, after the warm-up: eta = continuations / (2 alternations) of consecutive reference price
    // moves (NaN without alternation), and the realized volatility of the mid at the 10-minute horizon (NaN if the run
    // is shorter than 2 horizons), in ticks/sqrt(s). NaN on the noise market.
    double eta{};
    double sigma600{};
};

ScenarioResult RunScenario(const ScenarioConfig& config);
