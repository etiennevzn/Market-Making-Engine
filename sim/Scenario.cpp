#include "Scenario.h"

#include <cmath>
#include <optional>

#include "Exchange.h"
#include "QrCalibration.h"
#include "QueueReactiveTraders.h"
#include "Simulator.h"

ScenarioResult RunScenario(const ScenarioConfig& config){
    Simulator simulator;
    Exchange exchange{simulator};
    std::optional<NoiseTraders> noise;
    std::optional<QueueReactiveTraders> queueReactive;
    if(config.market == Market::QueueReactive){
        QueueReactiveConfig qrConfig;
        qrConfig.seed = config.noise.seed;
        qrConfig.bestBidPrice = config.noise.initialFair;
        qrConfig.theta = config.theta;
        qrConfig.thetaReinit = config.thetaReinit;
        qrConfig.countOtherOrders = config.countOtherOrders;
        queueReactive.emplace(simulator, exchange, qrConfig);
    }else{
        noise.emplace(simulator, exchange, config.noise);
    }

    const SimTime start = static_cast<SimTime>(config.warmupSeconds * kSecond);
    const SimTime end = static_cast<SimTime>((config.warmupSeconds + config.durationSeconds) * kSecond);

    StatsCollector stats{simulator, exchange, start};
    Portfolio portfolio{simulator, exchange};
    portfolio.SetPositionLimit(config.maker.maxPosition);
    NaiveMarketMaker maker{simulator, exchange, portfolio, config.maker};

    if(noise) noise->Start();
    if(queueReactive) queueReactive->Start();
    stats.Start();
    maker.Start(start);
    simulator.Schedule(start, [&]{ portfolio.StartSampling(kSecond); });

    std::uint64_t movesAtStart = 0;
    if(queueReactive) simulator.Schedule(start, [&]{ movesAtStart = queueReactive->PriceCounters().moves; });

    // Continuations / alternations of consecutive moves, counted once the measures have started.
    int lastDirection = 0;
    std::uint64_t continuations = 0, alternations = 0;
    if(queueReactive){
        queueReactive->SetPriceMoveListener([&](int direction, bool){
            if(simulator.Now() < start) return;
            if(lastDirection != 0) (direction == lastDirection ? continuations : alternations) += 1;
            lastDirection = direction;
        });
    }

    simulator.RunUntil(end);

    ScenarioResult result{stats.Summary(end), portfolio.Summary(), portfolio.Samples()};
    result.eta = std::nan("");
    result.sigma600 = std::nan("");
    if(queueReactive && config.durationSeconds > 0.0){
        result.priceMovesPerHour = static_cast<double>(queueReactive->PriceCounters().moves - movesAtStart) / (config.durationSeconds / 3600.0);
        if(alternations > 0) result.eta = static_cast<double>(continuations) / (2.0 * static_cast<double>(alternations));
        constexpr int kLag = 600;   // samples are taken every second
        if(result.samples.size() > 2 * kLag){
            std::vector<double> mids;
            mids.reserve(result.samples.size());
            for(const PnlSample& s : result.samples) mids.push_back(s.mid);
            result.sigma600 = RealizedSigma(mids, 1.0, kLag);
        }
    }
    return result;
}
