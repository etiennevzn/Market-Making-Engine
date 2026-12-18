#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include <algorithm>

#include "Exchange.h"
#include "MarketMaker.h"
#include "NoiseTraders.h"
#include "Portfolio.h"
#include "QueueReactiveTraders.h"
#include "Simulator.h"
#include "StatsCollector.h"

struct Options{
    std::uint64_t seed = 42;
    int seeds = 1;              
    double duration = 300.0;
    Price offset = 0;
    double informed = 0.0;    
    std::string csv;    
    Price jumpSize = 1;
    std::string strategy = "naive";
    std::string market = "noise";                      // background order flow: noise (NoiseTraders) or qr (queue-reactive)
    double theta = 0.7;                                // qr only: probability that the reference price moves when a best queue empties
    double thetaReinit = 0.85;                         // qr only: probability that the book is redrawn after a move (paper: 0.7 / 0.85)
    double gamma = 0.01;
    double sigma = 1.0;
    double k = 1.5;     
    double reprice = 0.0;                              // probability that a resting noise order is requoted after a jump
    double reaction = NoiseConfig{}.repriceDelaySec;   // mean reaction delay of the requoting, in seconds
    double lifetime = NoiseConfig{}.meanLifetimeSec;   // mean lifetime of a noise limit order, in seconds
    double quoteInterval = static_cast<double>(MarketMakerConfig{}.quoteInterval) / static_cast<double>(kMillisecond);   // market maker quote refresh interval, in milliseconds
};

void PrintUsage(){
    std::cerr << "Usage: mm_run [--seed N] [--seeds K] [--duration S] [--offset T] [--jump N] [--informed P]\n"
              << "              [--market M] [--theta T] [--theta-reinit R]\n"
              << "              [--strategy S] [--gamma G] [--sigma S] [--k K]\n"
              << "              [--reprice P] [--reaction S] [--lifetime S]\n"
              << "              [--quote-interval MS] [--csv FILE]\n"
              << "  --seed N       first seed (default 42)\n"
              << "  --seeds K      number of seeds: N, N+1, ... (default 1)\n"
              << "  --duration S   simulated seconds after warm-up (default 300)\n"
              << "  --offset T     quote offset in ticks, naive strategy only (default 0)\n"
              << "  --jump N       size of a reference price jump, in ticks (default 1)\n"
              << "  --informed P   probability that a jump is anticipated, in [0, 1] (default 0)\n"
              << "  --market M     background flow: noise (default) or qr (queue-reactive model;\n"
              << "                 --jump, --informed, --reprice, --reaction and --lifetime only apply to noise)\n"
              << "  --theta T      qr: probability that the reference price moves when a best queue empties (default 0.7;\n"
              << "                 0 with --theta-reinit 0 = Model I, fixed price)\n"
              << "  --theta-reinit R  qr: probability that the book is redrawn after a move (default 0.85)\n"
              << "  --strategy S   naive or as (Avellaneda-Stoikov), default naive\n"
              << "  --gamma G      risk aversion for 'as' (default 0.01)\n"
              << "  --sigma S      volatility in ticks/sqrt(s) for 'as' (default 1, use the jump size)\n"
              << "  --k K          fill intensity decay for 'as' (default 1.5)\n"
              << "  --reprice P    probability that a resting noise order is requoted after a jump, in [0, 1] (default 0)\n"
              << "  --reaction S   mean reaction delay of the requoting, in seconds (default 0.1)\n"
              << "  --lifetime S   mean lifetime of a noise limit order, in seconds (default 5)\n"
              << "  --csv FILE     PnL samples, only used when seeds == 1\n"
              << "  --quote-interval MS  how often the market maker reviews its quotes, in milliseconds (default 100)\n";
}

Options ParseArgs(int argc, char* argv[]){
    Options options;

    try{
        for(int i = 1; i < argc; ++i){
            const std::string name = argv[i];

            if(name == "--help"){
                PrintUsage();
                std::exit(0);
            }

            if(i + 1 >= argc) throw std::invalid_argument("missing value for " + name);
            const std::string value = argv[++i];   // consume the value too

            if(name == "--seed") options.seed = std::stoull(value);
            else if(name == "--seeds") options.seeds = std::stoi(value);
            else if(name == "--duration") options.duration = std::stod(value);
            else if(name == "--offset") options.offset = std::stoi(value);
            else if(name == "--informed") options.informed = std::stod(value);
            else if(name == "--csv") options.csv = value;
            else if(name == "--jump") options.jumpSize = std::stoi(value);
            else if(name == "--strategy") options.strategy = value;
            else if(name == "--market") options.market = value;
            else if(name == "--theta") options.theta = std::stod(value);
            else if(name == "--theta-reinit") options.thetaReinit = std::stod(value);
            else if(name == "--gamma") options.gamma = std::stod(value);
            else if(name == "--sigma") options.sigma = std::stod(value);
            else if(name == "--k") options.k = std::stod(value);
            else if(name == "--reprice") options.reprice = std::stod(value);
            else if(name == "--reaction") options.reaction = std::stod(value);
            else if(name == "--lifetime") options.lifetime = std::stod(value);
            else if(name == "--quote-interval") options.quoteInterval = std::stod(value);
            else throw std::invalid_argument("unknown option " + name);
        }

        if(options.seeds < 1) throw std::invalid_argument("--seeds must be at least 1");
        if(options.informed < 0.0 || options.informed > 1.0) throw std::invalid_argument("--informed must be between 0 and 1");
        if(options.duration <= 0.0) throw std::invalid_argument("--duration must be positive");
        if(options.jumpSize < 1) throw std::invalid_argument("--jump must be at least 1");
        if(options.strategy != "naive" && options.strategy != "as") throw std::invalid_argument("--strategy must be naive or as");
        if(options.market != "noise" && options.market != "qr") throw std::invalid_argument("--market must be noise or qr");
        if(options.theta < 0.0 || options.theta > 1.0 || options.thetaReinit < 0.0 || options.thetaReinit > 1.0)
            throw std::invalid_argument("--theta and --theta-reinit must be between 0 and 1");
        if(options.gamma <= 0 || options.sigma <= 0 || options.k <= 0) throw std::invalid_argument("gamma, sigma and k must be strictly positive");
        if(options.reprice < 0.0 || options.reprice > 1.0) throw std::invalid_argument("--reprice must be between 0 and 1");
        if(options.reaction <= 0.0) throw std::invalid_argument("--reaction must be positive");
        if(options.lifetime <= 0.0) throw std::invalid_argument("--lifetime must be positive");
        if(options.quoteInterval <= 0.0) throw std::invalid_argument("--quote-interval must be positive");

    }catch(const std::exception& error){
        std::cerr << "Error: " << error.what() << "\n";
        PrintUsage();
        std::exit(1);
    }

    return options;
}

struct RunResult{
    MarketSummary market;
    PortfolioSummary portfolio;
    std::vector<PnlSample> samples;
};

// market == "qr": the queue-reactive flow replaces the noise traders (same seed); otherwise the noise traders run.
RunResult RunOnce(const NoiseConfig& noiseConfig, const MarketMakerConfig& mmConfig, double durationSeconds, const Options& options){
    const double warmupSeconds = 10.0;

    Simulator simulator;
    Exchange exchange{simulator};
    std::optional<NoiseTraders> noise;
    std::optional<QueueReactiveTraders> queueReactive;
    if(options.market == "qr"){
        QueueReactiveConfig qrConfig;
        qrConfig.seed = noiseConfig.seed;
        qrConfig.bestBidPrice = noiseConfig.initialFair;
        qrConfig.theta = options.theta;
        qrConfig.thetaReinit = options.thetaReinit;
        queueReactive.emplace(simulator, exchange, qrConfig);
    }else{
        noise.emplace(simulator, exchange, noiseConfig);
    }
    StatsCollector stats{simulator, exchange, static_cast<SimTime>(warmupSeconds * kSecond)};
    Portfolio portfolio{simulator, exchange};
    NaiveMarketMaker maker{simulator, exchange, portfolio, mmConfig};

    const SimTime start = static_cast<SimTime>(warmupSeconds * kSecond);
    if(noise) noise->Start();
    if(queueReactive) queueReactive->Start();
    stats.Start();
    maker.Start(start);
    simulator.Schedule(start, [&]{ portfolio.StartSampling(kSecond); });

    const SimTime end = static_cast<SimTime>((warmupSeconds + durationSeconds) * kSecond);
    simulator.RunUntil(end);

    return RunResult{stats.Summary(end), portfolio.Summary(), portfolio.Samples()};
}

void PrintDetailed(const NoiseConfig& noiseConfig, const MarketMakerConfig& mmConfig, double durationSeconds, const RunResult& result){
    const MarketSummary& market = result.market;
    const PortfolioSummary& p = result.portfolio;

    std::cout << "seed " << noiseConfig.seed << ", " << durationSeconds << " s, quotes " << mmConfig.quoteSize << " lots at mid -/+ offset " << mmConfig.offsetTicks
                << " tick(s), inventory limit +/-" << mmConfig.maxPosition << "\n\n"
                << "market   : avg spread " << market.avgSpread << " ticks, " << market.trades << " trades, volume " << market.volume << "\n"
                << "us       : " << p.fills << " fills, volume " << p.volume << " (" << (market.volume ? 100.0 * static_cast<double>(p.volume) / static_cast<double>(market.volume) : 0.0) << " % of the market)\n"
                << "position : final " << p.position << ", max |pos| " << p.maxAbsPosition << ", avg |pos| " << p.avgAbsPosition << "\n"
                << "PnL      : realized " << p.realizedPnl << ", unrealized " << p.unrealizedPnl << ", total " << p.totalPnl << " (ticks x units)\n"
                << "           per unit traded " << (p.volume ? p.totalPnl / static_cast<double>(p.volume) : 0.0) << " ticks, max drawdown " << p.maxDrawdown << "\n"
                << "markout  : " << p.markout1s << " ticks/unit after 1 s, " << p.markout5s << " after 5 s  (positive = the price moved our way)\n"
                << "self-trades: " << p.selfTrades << "\n";
}

void PrintSeedLine(std::uint64_t seed, const RunResult& result){
    const PortfolioSummary& p = result.portfolio;

    const std::ios_base::fmtflags flags = std::cout.flags();
    const std::streamsize precision = std::cout.precision();

    std::cout << "seed " << std::setw(4) << seed
              << "  PnL " << std::setw(9) << std::fixed << std::setprecision(1) << p.totalPnl
              << "  markout1s " << std::setw(7) << std::setprecision(3) << p.markout1s
              << "  avg|pos| " << std::setw(6) << std::setprecision(1) << p.avgAbsPosition
              << "  fills " << p.fills << "\n";

    std::cout.flags(flags);
    std::cout.precision(precision);
}

void WriteCsv(const std::string& path, const std::vector<PnlSample>& samples){
    std::ofstream csv{path};
    if(!csv){
        std::cerr << "Cannot open " << path << "\n";
        return;
    }

    csv << "time_s,position,mid,total_pnl\n";
    for(const auto& s : samples) csv << static_cast<double>(s.time) / static_cast<double>(kSecond) << ',' << s.position << ',' << s.mid << ',' << s.totalPnl << '\n';

    std::cout << "PnL samples written to " << path << "\n";
}

struct Stat{
    double mean{};
    double stdError{};   // sample standard deviation / sqrt(n)
};

Stat Aggregate(const std::vector<double>& values){
    Stat stat;
    const std::size_t n = values.size();
    if(n == 0) return stat;

    stat.mean = std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(n);
    if(n < 2) return stat;

    double sumSquares = 0.0;
    for(const double val : values){
        sumSquares += (val - stat.mean) * (val - stat.mean);
    }

    const double variance = sumSquares / static_cast<double>(n - 1);
    stat.stdError = std::sqrt(variance) / std::sqrt(static_cast<double>(n));

    return stat;
}

void PrintStat(const std::string& name, const Stat& stat, int precision){
    const std::ios_base::fmtflags flags = std::cout.flags();
    const std::streamsize oldPrecision = std::cout.precision();

    std::cout << std::left << std::setw(14) << name << std::right
              << std::fixed << std::setprecision(precision)
              << stat.mean << "  +/- " << stat.stdError << "\n";

    std::cout.flags(flags);
    std::cout.precision(oldPrecision);
}

int main(int argc, char* argv[]){
    const Options options = ParseArgs(argc, argv);

    if(options.seeds > 1 && !options.csv.empty()) std::cerr << "Note: --csv is ignored when --seeds > 1\n";

    std::vector<double> pnl, markout1s, avgAbsPosition, fills;

    for(int i = 0; i < options.seeds; ++i){
        NoiseConfig noiseConfig;
        noiseConfig.jumpSizeTicks = options.jumpSize;
        noiseConfig.seed = options.seed + i;
        noiseConfig.informedProbability = options.informed;
        noiseConfig.repriceProbability = options.reprice;
        noiseConfig.repriceDelaySec = options.reaction;
        noiseConfig.meanLifetimeSec = options.lifetime;

        MarketMakerConfig mmConfig;
        mmConfig.offsetTicks = options.offset;
        mmConfig.quoteInterval = std::max<SimTime>(1, std::llround(options.quoteInterval * static_cast<double>(kMillisecond)));

        if(options.strategy == "as"){
            mmConfig.strategy = Strategy::AvellanedaStoikov;
            mmConfig.avellaneda.gamma = options.gamma;
            mmConfig.avellaneda.sigma = options.sigma;
            mmConfig.avellaneda.k = options.k;
        }

        const RunResult result = RunOnce(noiseConfig, mmConfig, options.duration, options);

        pnl.push_back(result.portfolio.totalPnl);
        markout1s.push_back(result.portfolio.markout1s);
        avgAbsPosition.push_back(result.portfolio.avgAbsPosition);
        fills.push_back(static_cast<double>(result.portfolio.fills));

        if(options.seeds == 1){
            PrintDetailed(noiseConfig, mmConfig, options.duration, result);
            if(!options.csv.empty()) WriteCsv(options.csv, result.samples);
        }else{
            PrintSeedLine(noiseConfig.seed, result);
        }
    }

    if(options.seeds > 1){
        std::cout << "\n" << options.seeds << " seeds, strategy " << options.strategy;
        if(options.market == "qr"){   // the noise-flow parameters do not apply
            std::cout << ", queue-reactive market (theta " << options.theta << ", theta reinit " << options.thetaReinit
                      << "), offset " << options.offset;
        }else{
            std::cout << ", informed probability " << options.informed
                      << ", jump " << options.jumpSize << ", offset " << options.offset
                      << ", lifetime " << options.lifetime << " s, requoting " << options.reprice;
            if(options.reprice > 0.0) std::cout << " (reaction " << options.reaction << " s)";
        }
        std::cout << ", market maker refresh " << options.quoteInterval << " ms"
                  << " (mean +/- standard error)\n";

        PrintStat("PnL", Aggregate(pnl), 1);
        PrintStat("markout 1 s", Aggregate(markout1s), 3);
        PrintStat("avg |pos|", Aggregate(avgAbsPosition), 1);
        PrintStat("fills", Aggregate(fills), 0);
        
        int negPnlCounter = 0;
        for(double p : pnl) if(p < 0) negPnlCounter++;
        std::cout << "Number of negative seeds with a negative PnL: " << negPnlCounter << "/" << options.seeds << "\n";
    }

    return 0;
}
