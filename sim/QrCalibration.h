#pragma once

#include <cstdint>
#include <vector>

#include "Simulator.h"

// Measures, on the queue-reactive market (Model III), the two market parameters of the Avellaneda-Stoikov strategy:
//   - sigma, the volatility of the price in ticks per square root of second;
//   - k, the decay of the fill intensity of a quote with its distance delta to the mid: lambda(delta) = A exp(-k delta).

// One point of the volatility signature: sigma measured from the price changes over `horizon` seconds.
struct SigmaPoint{
    double horizon{};          // seconds
    double sigma{};            // ticks / sqrt(s)
    std::size_t increments{};  // number of (overlapping) price changes used
};

// Fills of the probe quotes that were at distance `delta` from the mid.
struct FillPoint{
    double delta{};            // ticks
    std::uint64_t fills{};
    double exposure{};         // seconds spent live at that distance, summed over the probes

    double Intensity() const {return exposure > 0.0 ? static_cast<double>(fills) / exposure : 0.0;}   // fills / s
};

struct ExponentialFit{
    double a{};                // A, fills per second at delta = 0
    double k{};                // per tick
    double r2{};               // weighted R^2 of the regression of log lambda on delta
    std::size_t points{};      // number of deltas used
};

// sigma = sqrt(Var(x[i + lag] - x[i]) / (lag * step)), over all the overlapping increments of the samples, which are taken
// every `step` seconds. Throws if there are fewer than 2 increments.
double RealizedSigma(const std::vector<double>& samples, double step, int lag);

// Least squares fit of log lambda = log A - k delta, each point weighted by its number of fills (the variance of the log
// of a Poisson estimate is about 1 / fills). Points with fewer than `minFills` fills are left out. Throws if fewer than
// 2 points are left.
ExponentialFit FitExponential(const std::vector<FillPoint>& points, std::uint64_t minFills);

struct CalibrationConfig{
    std::uint64_t seed = 42;           // seed of the queue-reactive flow
    double hours = 50.0;               // measured duration, after the warm-up
    double warmupSeconds = 600.0;
    double theta = 0.7;                // Model III parameters (the paper's calibration)
    double thetaReinit = 0.85;

    // Volatility: the reference price is sampled every `sampleStep` seconds.
    double sampleStep = 1.0;
    std::vector<int> horizons{1, 10, 60, 300, 600};   // seconds, multiples of sampleStep

    // Fill intensity: on each side, `probeOffsets` virtual 1-lot quotes are priced like the naive market maker with
    // offsets 0, 1, ..., probeOffsets - 1 (bid at ceil(mid) - 1 - offset, ask at floor(mid) + 1 + offset) and reviewed
    // every `refreshInterval`, like the market maker's quotes. They are not sent to the exchange, so the market is
    // exactly the same with or without them (see the .cpp).
    bool probes = true;
    int probeOffsets = 5;
    SimTime refreshInterval = 100 * kMillisecond;
    std::uint64_t minFills = 20;          // points with fewer fills are left out of the fit
};

struct CalibrationResult{
    std::vector<SigmaPoint> sigma;     // one per horizon
    std::vector<FillPoint> fills;      // delta = 0.5, 1, 1.5, ... (half-tick steps), both sides pooled
    ExponentialFit fit;                // valid only if fitted is true
    bool fitted = false;
    double movesPerHour{};             // reference price moves, to check that the probes do not change the market
};

// Runs the queue-reactive flow with the probes and measures sigma (on the reference price) and lambda(delta).
// The mid used by the probes is the one the market maker would see: the middle of the best non-empty queues of the flow.
// delta is the distance to that mid at the last review of the probe; time and fills are counted at that delta.
// The flow's event and price move listeners are used by the probes.
CalibrationResult Calibrate(const CalibrationConfig& config);
