#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include <algorithm>

#include "BenchStats.h"
#include "Scenario.h"

// Avellaneda-Stoikov market parameters measured by qr_calib on the queue-reactive market at the paper's calibration
// (seed 42, 50 h): sigma at the 10-minute horizon, k fitted on the fill intensity of quotes reviewed every 100 ms.
constexpr double kQrSigma = 0.164;
constexpr double kQrK = 2.81;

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
    std::optional<double> sigma;                       // default: 1 on the noise market, kQrSigma on the queue-reactive one
    std::optional<double> k;                           // default: 1.5 on the noise market, kQrK on the queue-reactive one
    double reprice = 0.0;                              // probability that a resting noise order is requoted after a jump
    double reaction = NoiseConfig{}.repriceDelaySec;   // mean reaction delay of the requoting, in seconds
    double lifetime = NoiseConfig{}.meanLifetimeSec;   // mean lifetime of a noise limit order, in seconds
    double quoteInterval = static_cast<double>(MarketMakerConfig{}.quoteInterval) / static_cast<double>(kMillisecond);   // market maker quote refresh interval, in milliseconds
    int quoteSize = MarketMakerConfig{}.quoteSize;
    bool countMm = false;                              // qr only: the flow sees the market maker's orders
};

void PrintUsage(){
    std::cerr << "Usage: mm_run [--seed N] [--seeds K] [--duration S] [--offset T] [--jump N] [--informed P]\n"
              << "              [--market M] [--theta T] [--theta-reinit R]\n"
              << "              [--strategy S] [--gamma G] [--sigma S] [--k K]\n"
              << "              [--reprice P] [--reaction S] [--lifetime S]\n"
              << "              [--quote-interval MS] [--quote-size N] [--qr-count-mm] [--csv FILE]\n"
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
              << "  --sigma S      volatility in ticks/sqrt(s) for 'as' (default 1, use the jump size;\n"
              << "                 qr: 0.164, measured by qr_calib)\n"
              << "  --k K          fill intensity decay for 'as' (default 1.5; qr: 2.81, measured by qr_calib)\n"
              << "  --reprice P    probability that a resting noise order is requoted after a jump, in [0, 1] (default 0)\n"
              << "  --reaction S   mean reaction delay of the requoting, in seconds (default 0.1)\n"
              << "  --lifetime S   mean lifetime of a noise limit order, in seconds (default 5)\n"
              << "  --csv FILE     PnL samples, only used when seeds == 1\n"
              << "  --quote-interval MS  how often the market maker reviews its quotes, in milliseconds (default 100)\n"
              << "  --quote-size N       lots per quote (default 10)\n"
              << "  --qr-count-mm        qr: the flow counts the market maker's orders in the queue sizes (default: it ignores them)\n";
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
            if(name == "--qr-count-mm"){   // flag, no value
                options.countMm = true;
                continue;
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
            else if(name == "--quote-size") options.quoteSize = std::stoi(value);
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
        if(!options.sigma) options.sigma = options.market == "qr" ? kQrSigma : 1.0;
        if(!options.k) options.k = options.market == "qr" ? kQrK : 1.5;
        if(options.gamma <= 0 || *options.sigma <= 0 || *options.k <= 0) throw std::invalid_argument("gamma, sigma and k must be strictly positive");
        if(options.reprice < 0.0 || options.reprice > 1.0) throw std::invalid_argument("--reprice must be between 0 and 1");
        if(options.reaction <= 0.0) throw std::invalid_argument("--reaction must be positive");
        if(options.lifetime <= 0.0) throw std::invalid_argument("--lifetime must be positive");
        if(options.quoteInterval <= 0.0) throw std::invalid_argument("--quote-interval must be positive");
        if(options.quoteSize < 1) throw std::invalid_argument("--quote-size must be at least 1");
        if(options.countMm && options.market != "qr") throw std::invalid_argument("--qr-count-mm only applies to --market qr");

    }catch(const std::exception& error){
        std::cerr << "Error: " << error.what() << "\n";
        PrintUsage();
        std::exit(1);
    }

    return options;
}

// market == "qr": the queue-reactive flow replaces the noise traders (same seed); otherwise the noise traders run.
ScenarioResult RunOnce(const NoiseConfig& noiseConfig, const MarketMakerConfig& mmConfig, double durationSeconds, const Options& options){
    ScenarioConfig config;
    config.market = options.market == "qr" ? Market::QueueReactive : Market::Noise;
    config.noise = noiseConfig;
    config.theta = options.theta;
    config.thetaReinit = options.thetaReinit;
    config.countOtherOrders = options.countMm;
    config.maker = mmConfig;
    config.warmupSeconds = 10.0;
    config.durationSeconds = durationSeconds;
    return RunScenario(config);
}

// Only printed on the queue-reactive market, so that the output of the noise market stays as it was.
void PrintDecomposition(const ScenarioResult& result){
    const PortfolioSummary& p = result.portfolio;
    std::cout << "sources  : spread " << p.spreadPnl << ", inventory " << p.inventoryPnl << " (ticks x units)\n"
              << "risk     : " << 100.0 * p.timeAtLimit << " % of the time at the inventory limit";
    if(p.hourlyWindows >= 2) std::cout << ", std of the hourly PnL " << p.hourlyPnlStd;
    std::cout << "\n"
              << "markouts : " << p.markoutProfile[0] << " / " << p.markoutProfile[1] << " / " << p.markoutProfile[2]
              << " / " << p.markoutProfile[3] << " ticks/unit after 0.1 / 1 / 10 / 60 s\n"
              << "picked off: " << 100.0 * p.pickedOffShare << " % of the volume (mid >= 1 tick against us 100 ms after the fill), PnL "
              << p.pickedOffPnl << "\n"
              << "market   : " << result.priceMovesPerHour << " reference price moves per hour, eta " << result.eta
              << ", sigma(600 s) " << result.sigma600 << "\n";
}

void PrintDetailed(const NoiseConfig& noiseConfig, const MarketMakerConfig& mmConfig, double durationSeconds, const ScenarioResult& result){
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

void PrintSeedLine(std::uint64_t seed, const ScenarioResult& result){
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

void PrintStat(const std::string& name, const SampleStats& stat, int precision){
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

    std::vector<double> pnl, markout1s, avgAbsPosition, fills, spreadPnl, inventoryPnl, timeAtLimit;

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
        mmConfig.quoteSize = static_cast<Quantity>(options.quoteSize);
        mmConfig.quoteInterval = std::max<SimTime>(1, std::llround(options.quoteInterval * static_cast<double>(kMillisecond)));

        if(options.strategy == "as"){
            mmConfig.strategy = Strategy::AvellanedaStoikov;
            mmConfig.avellaneda.gamma = options.gamma;
            mmConfig.avellaneda.sigma = *options.sigma;
            mmConfig.avellaneda.k = *options.k;
        }

        const ScenarioResult result = RunOnce(noiseConfig, mmConfig, options.duration, options);

        pnl.push_back(result.portfolio.totalPnl);
        markout1s.push_back(result.portfolio.markout1s);
        avgAbsPosition.push_back(result.portfolio.avgAbsPosition);
        fills.push_back(static_cast<double>(result.portfolio.fills));
        spreadPnl.push_back(result.portfolio.spreadPnl);
        inventoryPnl.push_back(result.portfolio.inventoryPnl);
        timeAtLimit.push_back(100.0 * result.portfolio.timeAtLimit);

        if(options.seeds == 1){
            PrintDetailed(noiseConfig, mmConfig, options.duration, result);
            if(options.market == "qr") PrintDecomposition(result);
            if(!options.csv.empty()) WriteCsv(options.csv, result.samples);
        }else{
            PrintSeedLine(noiseConfig.seed, result);
        }
    }

    if(options.seeds > 1){
        std::cout << "\n" << options.seeds << " seeds, strategy " << options.strategy;
        if(options.market == "qr"){   // the noise-flow parameters do not apply
            std::cout << ", queue-reactive market (theta " << options.theta << ", theta reinit " << options.thetaReinit
                      << (options.countMm ? ", sees the market maker" : "") << "), offset " << options.offset;
        }else{
            std::cout << ", informed probability " << options.informed
                      << ", jump " << options.jumpSize << ", offset " << options.offset
                      << ", lifetime " << options.lifetime << " s, requoting " << options.reprice;
            if(options.reprice > 0.0) std::cout << " (reaction " << options.reaction << " s)";
        }
        std::cout << ", market maker refresh " << options.quoteInterval << " ms"
                  << " (mean +/- standard error)\n";

        PrintStat("PnL", Summarize(pnl), 1);
        PrintStat("markout 1 s", Summarize(markout1s), 3);
        PrintStat("avg |pos|", Summarize(avgAbsPosition), 1);
        PrintStat("fills", Summarize(fills), 0);
        if(options.market == "qr"){   // not on the noise market, whose output stays as it was
            PrintStat("spread PnL", Summarize(spreadPnl), 1);
            PrintStat("inventory PnL", Summarize(inventoryPnl), 1);
            PrintStat("% at limit", Summarize(timeAtLimit), 1);
        }

        int negPnlCounter = 0;
        for(double p : pnl) if(p < 0) negPnlCounter++;
        std::cout << "Number of negative seeds with a negative PnL: " << negPnlCounter << "/" << options.seeds << "\n";
    }

    return 0;
}
