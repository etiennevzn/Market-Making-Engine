#include <gtest/gtest.h>

#include <cmath>
#include <stdexcept>
#include <vector>

#include "QrCalibration.h"
#include "Rng.h"

// ---------- RealizedSigma ----------

TEST(RealizedSigma, AlternatingWalkOfOneTickPerSecond){
    // +1, -1, +1, ...: every 1-second change is +-1 (sigma 1), every 2-second change is 0.
    std::vector<double> samples;
    for(int i = 0; i < 1001; ++i) samples.push_back(i % 2 == 0 ? 0.0 : 1.0);
    EXPECT_NEAR(RealizedSigma(samples, 1.0, 1), 1.0, 1e-3);
    EXPECT_NEAR(RealizedSigma(samples, 1.0, 2), 0.0, 1e-12);
}

TEST(RealizedSigma, RandomWalkIsTheSameAtEveryHorizon){
    // A +-1 random walk sampled every 0.5 s: variance 1 per step, so sigma = 1 / sqrt(0.5) at every horizon.
    Rng rng{7};
    std::vector<double> samples{0.0};
    for(int i = 0; i < 400'000; ++i) samples.push_back(samples.back() + (rng.Bernoulli(0.5) ? 1.0 : -1.0));
    const double expected = 1.0 / std::sqrt(0.5);
    for(const int lag : {1, 10, 100}) EXPECT_NEAR(RealizedSigma(samples, 0.5, lag), expected, 0.03 * expected) << "lag " << lag;
}

TEST(RealizedSigma, DriftIsRemoved){
    std::vector<double> samples;
    for(int i = 0; i < 100; ++i) samples.push_back(3.0 * i);   // constant drift, no noise
    EXPECT_NEAR(RealizedSigma(samples, 1.0, 5), 0.0, 1e-12);
}

TEST(RealizedSigma, RejectsTooFewSamples){
    EXPECT_THROW(RealizedSigma({0.0, 1.0}, 1.0, 1), std::invalid_argument);   // a single increment
    EXPECT_THROW(RealizedSigma({0.0, 1.0, 2.0}, 1.0, 0), std::invalid_argument);
    EXPECT_THROW(RealizedSigma({0.0, 1.0, 2.0}, 0.0, 1), std::invalid_argument);
}

// ---------- FitExponential ----------

namespace {
FillPoint Point(double delta, double intensity, std::uint64_t fills){
    return FillPoint{delta, fills, static_cast<double>(fills) / intensity};
}
} // namespace

TEST(FitExponential, RecoversAnExactExponential){
    const double a = 0.8, k = 1.7;
    std::vector<FillPoint> points;
    for(const double delta : {0.5, 1.0, 1.5, 2.0}) points.push_back(Point(delta, a * std::exp(-k * delta), 100));
    const ExponentialFit fit = FitExponential(points, 1);
    EXPECT_NEAR(fit.a, a, 1e-9);
    EXPECT_NEAR(fit.k, k, 1e-9);
    EXPECT_NEAR(fit.r2, 1.0, 1e-12);
    EXPECT_EQ(fit.points, 4u);
}

TEST(FitExponential, LeavesOutPointsWithFewFills){
    std::vector<FillPoint> points{Point(0.5, std::exp(-0.5), 500), Point(1.0, std::exp(-1.0), 500),
                                  Point(3.0, 1.0, 3)};   // far off the line, but only 3 fills
    const ExponentialFit fit = FitExponential(points, 10);
    EXPECT_NEAR(fit.k, 1.0, 1e-9);
    EXPECT_EQ(fit.points, 2u);
}

TEST(FitExponential, WeightsByTheNumberOfFills){
    // Three points not on a line: the fit must lean towards the two with many fills.
    std::vector<FillPoint> heavy{Point(0.0, 1.0, 1000), Point(1.0, std::exp(-1.0), 1000), Point(2.0, std::exp(-4.0), 10)};
    std::vector<FillPoint> light{Point(0.0, 1.0, 10), Point(1.0, std::exp(-1.0), 10), Point(2.0, std::exp(-4.0), 1000)};
    EXPECT_LT(std::abs(FitExponential(heavy, 1).k - 1.0), std::abs(FitExponential(light, 1).k - 1.0));
}

TEST(FitExponential, RejectsFewerThanTwoPoints){
    EXPECT_THROW(FitExponential({Point(0.5, 1.0, 100)}, 1), std::invalid_argument);
    EXPECT_THROW(FitExponential({Point(0.5, 1.0, 100), Point(1.0, 0.5, 2)}, 10), std::invalid_argument);
    EXPECT_THROW(FitExponential({Point(0.5, 1.0, 100), Point(0.5, 0.5, 100)}, 1), std::invalid_argument);
}

// ---------- Calibrate on the queue-reactive market ----------

namespace {
CalibrationConfig ShortConfig(std::uint64_t seed, double hours){
    CalibrationConfig config;
    config.seed = seed;
    config.hours = hours;
    return config;
}

const FillPoint& At(const CalibrationResult& result, double delta){
    for(const FillPoint& p : result.fills)
        if(std::abs(p.delta - delta) < 1e-9) return p;
    throw std::out_of_range("no such delta");
}
} // namespace

TEST(Calibrate, SameSeedSameResult){
    const CalibrationResult a = Calibrate(ShortConfig(11, 3.0));
    const CalibrationResult b = Calibrate(ShortConfig(11, 3.0));
    ASSERT_EQ(a.sigma.size(), b.sigma.size());
    for(std::size_t i = 0; i < a.sigma.size(); ++i) EXPECT_EQ(a.sigma[i].sigma, b.sigma[i].sigma);
    ASSERT_EQ(a.fills.size(), b.fills.size());
    for(std::size_t i = 0; i < a.fills.size(); ++i){
        EXPECT_EQ(a.fills[i].fills, b.fills[i].fills);
        EXPECT_EQ(a.fills[i].exposure, b.fills[i].exposure);
    }

    const CalibrationResult c = Calibrate(ShortConfig(12, 3.0));
    EXPECT_NE(a.fills[0].fills, c.fills[0].fills);
}

TEST(Calibrate, ProbesDoNotChangeTheMarket){
    // The probes are virtual: the flow, hence the price, must be exactly the same without them.
    CalibrationConfig with = ShortConfig(5, 5.0);
    CalibrationConfig without = with;
    without.probes = false;
    const CalibrationResult a = Calibrate(with);
    const CalibrationResult b = Calibrate(without);
    EXPECT_EQ(a.movesPerHour, b.movesPerHour);
    ASSERT_EQ(a.sigma.size(), b.sigma.size());
    for(std::size_t i = 0; i < a.sigma.size(); ++i) EXPECT_EQ(a.sigma[i].sigma, b.sigma[i].sigma);
    EXPECT_TRUE(b.fills.empty());
}

TEST(Calibrate, FillIntensityFallsWithTheDistance){
    const CalibrationResult result = Calibrate(ShortConfig(42, 20.0));
    // Every probe spends time at its distance: offset + 0.5 with a 1-tick spread, offset + 1 with a 2-tick spread (the
    // larger deltas are only reached with a wider spread, which is rare).
    for(const FillPoint& p : result.fills){
        if(p.delta <= 5.0){ EXPECT_GT(p.exposure, 0.0) << "delta " << p.delta; }
    }

    // At the best limit: about 0.046 fills/s per side over 8 seeds of 50 h (0.045 to 0.047).
    EXPECT_NEAR(At(result, 0.5).Intensity(), 0.046, 0.004);
    EXPECT_GT(At(result, 0.5).Intensity(), At(result, 1.0).Intensity());
    EXPECT_GT(At(result, 1.0).Intensity(), At(result, 1.5).Intensity());
    // Market orders only hit the best queues: beyond them a quote is filled only if the price reaches it before the
    // next review, which is rare (about 1 fill an hour at delta 1.5, none beyond 2 in 50 h).
    EXPECT_LT(At(result, 1.5).Intensity(), 0.01 * At(result, 0.5).Intensity());
    EXPECT_EQ(At(result, 2.5).fills + At(result, 3.5).fills + At(result, 4.5).fills, 0u);
}

TEST(Calibrate, StaleQuotesAreFilledMoreOften){
    // Beyond the best limit, fills come from quotes the price reached before they were moved: reviewing them less
    // often must give more fills (about 10 times more at delta 1.5 with 1 s instead of 100 ms).
    CalibrationConfig fast = ShortConfig(42, 20.0);
    CalibrationConfig slow = fast;
    slow.refreshInterval = 1000 * kMillisecond;
    const double fastLambda = At(Calibrate(fast), 1.5).Intensity();
    const double slowLambda = At(Calibrate(slow), 1.5).Intensity();
    EXPECT_GT(slowLambda, 3.0 * fastLambda);
}

TEST(Calibrate, VolatilityMatchesThePaperCalibration){
    // Model III at (theta, thetaReinit) = (0.7, 0.85). Over 8 seeds of 50 h, sigma at 600 s is 0.165 to 0.187
    // tick/sqrt(s) (std over 10 min 4.0 to 4.6 ticks), and the price moves about 130 times an hour.
    const CalibrationResult result = Calibrate(ShortConfig(42, 50.0));
    ASSERT_EQ(result.sigma.size(), 5u);
    const SigmaPoint& tenMinutes = result.sigma.back();
    EXPECT_EQ(tenMinutes.horizon, 600.0);
    EXPECT_NEAR(tenMinutes.sigma, 0.172, 0.025);
    EXPECT_NEAR(result.movesPerHour, 130.0, 15.0);

    // eta < 0.5 (mean reversion): the variance grows slower than the horizon, so sigma falls with it.
    EXPECT_GT(result.sigma.front().sigma, tenMinutes.sigma);
}

TEST(Calibrate, RejectsInvalidConfigs){
    CalibrationConfig config = ShortConfig(1, 1.0);
    config.hours = 0.0;
    EXPECT_THROW(Calibrate(config), std::invalid_argument);
    config = ShortConfig(1, 1.0);
    config.probeOffsets = 0;
    EXPECT_THROW(Calibrate(config), std::invalid_argument);
    config = ShortConfig(1, 1.0);
    config.horizons = {1, 3};
    config.sampleStep = 2.0;   // 1 s is not a multiple of 2 s
    EXPECT_THROW(Calibrate(config), std::invalid_argument);
}
