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
    MarketMakerConfig maker;
    double warmupSeconds = 10.0;       // the market runs alone, then the market maker starts and the measures begin
    double durationSeconds = 300.0;    // after the warm-up
};

struct ScenarioResult{
    MarketSummary market;
    PortfolioSummary portfolio;
    std::vector<PnlSample> samples;    // every second
    double priceMovesPerHour{};        // queue-reactive market: moves of its reference price after the warm-up; 0 otherwise
};

ScenarioResult RunScenario(const ScenarioConfig& config);
