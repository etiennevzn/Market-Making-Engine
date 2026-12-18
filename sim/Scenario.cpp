#include "Scenario.h"

#include <cmath>
#include <optional>

#include "Exchange.h"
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

    simulator.RunUntil(end);

    ScenarioResult result{stats.Summary(end), portfolio.Summary(), portfolio.Samples()};
    if(queueReactive && config.durationSeconds > 0.0)
        result.priceMovesPerHour = static_cast<double>(queueReactive->PriceCounters().moves - movesAtStart) / (config.durationSeconds / 3600.0);
    return result;
}
