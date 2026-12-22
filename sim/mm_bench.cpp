// Benchmark of market maker configurations: every configuration runs on the same seeds, so that they can be compared
// seed by seed (paired differences). Prints mean +/- standard error over the seeds, and writes one CSV row per
// (configuration, seed).
//
// Default protocol: queue-reactive market (Model III at the paper's calibration), 8 simulated hours after 10 minutes of
// warm-up, 30 seeds; naive market maker with offsets 0, 1, 2 and Avellaneda-Stoikov with gamma from 0.01 to 3
// (sigma and k measured by qr_calib).

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "BenchStats.h"
#include "Scenario.h"

namespace {

constexpr double kQrSigma = 0.164;   // measured by qr_calib (see mm_run)
constexpr double kQrK = 2.81;

struct Options{
    std::uint64_t seed = 42;
    int seeds = 30;
    double hours = 8.0;
    double warmupMinutes = 10.0;
    std::string market = "qr";
    double theta = 0.7;
    double thetaReinit = 0.85;
    std::vector<int> naiveOffsets{0, 1, 2};
    std::vector<double> asGammas{0.01, 0.03, 0.1, 0.3, 1.0, 3.0};
    std::optional<double> sigma;
    std::optional<double> k;
    double quoteIntervalMs = 100.0;
    int quoteSize = MarketMakerConfig{}.quoteSize;
    bool countMm = false;   // qr: the flow sees the market maker's orders
    int jobs = 0;   // 0 = one per hardware thread
    std::string baseline;   // name of the reference configuration; default: the first one
    std::string csv;
};

void PrintUsage(){
    std::cerr << "Usage: mm_bench [--seed N] [--seeds K] [--hours H] [--warmup M] [--market qr|noise]\n"
              << "                [--theta T] [--theta-reinit R] [--naive-offsets LIST] [--as-gammas LIST]\n"
              << "                [--sigma S] [--k K] [--quote-interval MS] [--quote-size N] [--qr-count-mm]\n"
              << "                [--baseline NAME] [--jobs J] [--csv FILE]\n"
              << "  --seed N            first seed (default 42); the seeds are N .. N+K-1, the same for every configuration\n"
              << "  --seeds K           number of seeds (default 30)\n"
              << "  --hours H           simulated hours per run, after the warm-up (default 8)\n"
              << "  --warmup M          warm-up in minutes, the market alone (default 10)\n"
              << "  --market M          qr (default, queue-reactive Model III) or noise (NoiseTraders, default settings)\n"
              << "  --theta T           qr: theta (default 0.7)\n"
              << "  --theta-reinit R    qr: thetaReinit (default 0.85)\n"
              << "  --naive-offsets L   naive market maker offsets in ticks, e.g. 0,1,2 (default); 'none' for no naive run\n"
              << "  --as-gammas L       Avellaneda-Stoikov risk aversions (default 0.01,0.03,0.1,0.3,1,3); 'none' for none\n"
              << "  --sigma S           AS volatility, ticks/sqrt(s) (default: 0.164 on qr, 1 on noise)\n"
              << "  --k K               AS fill intensity decay, per tick (default: 2.81 on qr, 1.5 on noise)\n"
              << "  --quote-interval MS market maker refresh interval (default 100)\n"
              << "  --quote-size N      lots per quote (default 10)\n"
              << "  --qr-count-mm       qr: the flow counts the market maker's orders in the queue sizes (default: it ignores them)\n"
              << "  --baseline NAME     configuration the others are compared with, e.g. naive-0 (default: the first)\n"
              << "  --jobs J            parallel runs (default: number of hardware threads)\n"
              << "  --csv FILE          one row per (configuration, seed)\n";
}

template<typename T>
std::vector<T> ParseList(const std::string& text){
    std::vector<T> values;
    if(text == "none") return values;
    std::stringstream stream{text};
    std::string item;
    while(std::getline(stream, item, ',')){
        if constexpr(std::is_same_v<T, int>) values.push_back(std::stoi(item));
        else values.push_back(std::stod(item));
    }
    return values;
}

Options ParseArgs(int argc, char* argv[]){
    Options o;
    try{
        for(int i = 1; i < argc; ++i){
            const std::string name = argv[i];
            if(name == "--help"){ PrintUsage(); std::exit(0); }
            if(name == "--qr-count-mm"){ o.countMm = true; continue; }   // flag, no value
            if(i + 1 >= argc) throw std::invalid_argument("missing value for " + name);
            const std::string value = argv[++i];

            if(name == "--seed") o.seed = std::stoull(value);
            else if(name == "--seeds") o.seeds = std::stoi(value);
            else if(name == "--hours") o.hours = std::stod(value);
            else if(name == "--warmup") o.warmupMinutes = std::stod(value);
            else if(name == "--market") o.market = value;
            else if(name == "--theta") o.theta = std::stod(value);
            else if(name == "--theta-reinit") o.thetaReinit = std::stod(value);
            else if(name == "--naive-offsets") o.naiveOffsets = ParseList<int>(value);
            else if(name == "--as-gammas") o.asGammas = ParseList<double>(value);
            else if(name == "--sigma") o.sigma = std::stod(value);
            else if(name == "--k") o.k = std::stod(value);
            else if(name == "--quote-interval") o.quoteIntervalMs = std::stod(value);
            else if(name == "--quote-size") o.quoteSize = std::stoi(value);
            else if(name == "--baseline") o.baseline = value;
            else if(name == "--jobs") o.jobs = std::stoi(value);
            else if(name == "--csv") o.csv = value;
            else throw std::invalid_argument("unknown option " + name);
        }
        if(o.seeds < 1) throw std::invalid_argument("--seeds must be at least 1");
        if(o.hours <= 0.0 || o.warmupMinutes < 0.0) throw std::invalid_argument("--hours must be positive, --warmup non-negative");
        if(o.market != "qr" && o.market != "noise") throw std::invalid_argument("--market must be qr or noise");
        if(o.theta < 0.0 || o.theta > 1.0 || o.thetaReinit < 0.0 || o.thetaReinit > 1.0)
            throw std::invalid_argument("--theta and --theta-reinit must be in [0, 1]");
        if(o.naiveOffsets.empty() && o.asGammas.empty()) throw std::invalid_argument("no configuration to run");
        for(const int offset : o.naiveOffsets) if(offset < 0) throw std::invalid_argument("offsets must be non-negative");
        for(const double gamma : o.asGammas) if(gamma <= 0.0) throw std::invalid_argument("gammas must be positive");
        if(!o.sigma) o.sigma = o.market == "qr" ? kQrSigma : 1.0;
        if(!o.k) o.k = o.market == "qr" ? kQrK : 1.5;
        if(*o.sigma <= 0.0 || *o.k <= 0.0) throw std::invalid_argument("--sigma and --k must be positive");
        if(o.quoteIntervalMs <= 0.0) throw std::invalid_argument("--quote-interval must be positive");
        if(o.quoteSize < 1) throw std::invalid_argument("--quote-size must be at least 1");
        if(o.countMm && o.market != "qr") throw std::invalid_argument("--qr-count-mm only applies to --market qr");
        if(o.jobs < 0) throw std::invalid_argument("--jobs must be non-negative");
    }catch(const std::exception& error){
        std::cerr << "Error: " << error.what() << "\n";
        PrintUsage();
        std::exit(1);
    }
    return o;
}

struct Configuration{
    std::string name;
    Strategy strategy{};
    int offset{};
    double gamma{};
};

std::string Format(double value){
    std::ostringstream text;
    text << value;
    return text.str();
}

std::vector<Configuration> Configurations(const Options& o){
    std::vector<Configuration> list;
    for(const int offset : o.naiveOffsets) list.push_back({"naive-" + std::to_string(offset), Strategy::Naive, offset, 0.0});
    for(const double gamma : o.asGammas) list.push_back({"as-" + Format(gamma), Strategy::AvellanedaStoikov, 0, gamma});
    return list;
}

ScenarioConfig MakeScenario(const Options& o, const Configuration& c, std::uint64_t seed){
    ScenarioConfig s;
    s.market = o.market == "qr" ? Market::QueueReactive : Market::Noise;
    s.noise.seed = seed;
    s.theta = o.theta;
    s.thetaReinit = o.thetaReinit;
    s.countOtherOrders = o.countMm;
    s.maker.quoteSize = static_cast<Quantity>(o.quoteSize);
    s.maker.strategy = c.strategy;
    s.maker.offsetTicks = c.offset;
    s.maker.quoteInterval = std::max<SimTime>(1, std::llround(o.quoteIntervalMs * static_cast<double>(kMillisecond)));
    s.maker.avellaneda.gamma = c.strategy == Strategy::AvellanedaStoikov ? c.gamma : s.maker.avellaneda.gamma;
    s.maker.avellaneda.sigma = *o.sigma;
    s.maker.avellaneda.k = *o.k;
    s.warmupSeconds = o.warmupMinutes * 60.0;
    s.durationSeconds = o.hours * 3600.0;
    return s;
}

// The per-seed values compared across configurations.
struct Row{
    double pnlPerHour{}, pnlPerUnit{}, spreadPerHour{}, inventoryPerHour{}, hourlyStd{}, maxDrawdown{};
    double avgAbsPosition{}, timeAtLimit{}, markout1s{}, movesPerHour{}, pickedOff{};
};

Row ToRow(const ScenarioResult& r, double hours){
    const PortfolioSummary& p = r.portfolio;
    Row row;
    row.pnlPerHour = p.totalPnl / hours;
    row.pnlPerUnit = p.volume ? p.totalPnl / static_cast<double>(p.volume) : std::nan("");
    row.spreadPerHour = p.spreadPnl / hours;
    row.inventoryPerHour = p.inventoryPnl / hours;
    row.hourlyStd = p.hourlyPnlStd;
    row.maxDrawdown = p.maxDrawdown;
    row.avgAbsPosition = p.avgAbsPosition;
    row.timeAtLimit = 100.0 * p.timeAtLimit;
    row.markout1s = p.markout1s;
    row.movesPerHour = r.priceMovesPerHour;
    row.pickedOff = 100.0 * p.pickedOffShare;
    return row;
}

// The std of the hourly PnL needs at least 2 hours per run.
std::string HourlyStdText(const SampleStats& stats){
    if(stats.n == 0) return "n/a";
    std::ostringstream text;
    text << std::fixed << std::setprecision(1) << stats.mean;
    return text.str();
}

void WriteCsv(const std::string& path, const Options& o, const std::vector<Configuration>& configs,
              const std::vector<std::vector<ScenarioResult>>& results){
    std::ofstream csv{path};
    if(!csv) throw std::runtime_error("cannot open " + path);
    csv << "config,strategy,offset,gamma,sigma,k,seed,hours,total_pnl,pnl_per_hour,pnl_per_unit,spread_pnl,inventory_pnl,"
           "hourly_pnl_std,max_drawdown,avg_abs_position,max_abs_position,time_at_limit,fills,volume,market_volume,"
           "markout_0.1s,markout_1s,markout_10s,markout_60s,price_moves_per_hour,"
           "count_mm,quote_size,quote_interval_ms,picked_off_share,picked_off_pnl,eta,sigma_600s\n"
        << std::setprecision(10);
    for(std::size_t c = 0; c < configs.size(); ++c){
        for(int s = 0; s < o.seeds; ++s){
            const ScenarioResult& r = results[c][static_cast<std::size_t>(s)];
            const PortfolioSummary& p = r.portfolio;
            const Row row = ToRow(r, o.hours);
            csv << configs[c].name << ',' << (configs[c].strategy == Strategy::Naive ? "naive" : "as") << ','
                << configs[c].offset << ',' << configs[c].gamma << ',' << *o.sigma << ',' << *o.k << ','
                << o.seed + static_cast<std::uint64_t>(s) << ',' << o.hours << ',' << p.totalPnl << ',' << row.pnlPerHour << ','
                << row.pnlPerUnit << ',' << p.spreadPnl << ',' << p.inventoryPnl << ',' << p.hourlyPnlStd << ','
                << p.maxDrawdown << ',' << p.avgAbsPosition << ',' << p.maxAbsPosition << ',' << p.timeAtLimit << ','
                << p.fills << ',' << p.volume << ',' << r.market.volume << ',' << p.markoutProfile[0] << ','
                << p.markoutProfile[1] << ',' << p.markoutProfile[2] << ',' << p.markoutProfile[3] << ','
                << r.priceMovesPerHour << ',' << (o.countMm ? 1 : 0) << ',' << o.quoteSize << ',' << o.quoteIntervalMs << ','
                << p.pickedOffShare << ',' << p.pickedOffPnl << ',' << r.eta << ',' << r.sigma600 << '\n';
        }
    }
}

} // namespace

int main(int argc, char* argv[]){
    const Options o = ParseArgs(argc, argv);
    const std::vector<Configuration> configs = Configurations(o);

    std::size_t baseline = 0;
    if(!o.baseline.empty()){
        const auto it = std::find_if(configs.begin(), configs.end(), [&](const Configuration& c){ return c.name == o.baseline; });
        if(it == configs.end()){
            std::cerr << "Error: unknown baseline " << o.baseline << "\n";
            return 1;
        }
        baseline = static_cast<std::size_t>(it - configs.begin());
    }

    std::cout << "Market: " << (o.market == "qr" ? "queue-reactive Model III (theta " + Format(o.theta) + ", theta reinit "
                                                   + Format(o.thetaReinit) + (o.countMm ? "), the flow sees the market maker's orders"
                                                                                        : "), the flow ignores the market maker's orders")
                                                 : std::string{"noise traders (default settings)"})
              << "\n" << o.seeds << " seeds (" << o.seed << " to " << o.seed + static_cast<std::uint64_t>(o.seeds) - 1 << "), "
              << o.hours << " h per run after " << o.warmupMinutes << " min of warm-up, quotes reviewed every "
              << o.quoteIntervalMs << " ms, " << o.quoteSize << " lots per quote; Avellaneda-Stoikov with sigma " << *o.sigma << ", k " << *o.k << "\n";

    // Every (configuration, seed) run is independent: they are spread over threads, each result stored at its place.
    std::vector<std::vector<ScenarioResult>> results(configs.size(), std::vector<ScenarioResult>(static_cast<std::size_t>(o.seeds)));
    const std::size_t total = configs.size() * static_cast<std::size_t>(o.seeds);
    std::atomic<std::size_t> next{0};
    std::atomic<std::size_t> done{0};
    std::mutex progressMutex;
    const auto worker = [&]{
        for(std::size_t job = next++; job < total; job = next++){
            const std::size_t c = job / static_cast<std::size_t>(o.seeds);
            const std::size_t s = job % static_cast<std::size_t>(o.seeds);
            results[c][s] = RunScenario(MakeScenario(o, configs[c], o.seed + s));
            const std::size_t finished = ++done;
            if(finished == total || finished % std::max<std::size_t>(1, total / 20) == 0){   // every 5 %
                std::lock_guard lock{progressMutex};
                std::cerr << "  " << finished << "/" << total << " runs\n";
            }
        }
    };
    const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
    const std::size_t threads = std::min<std::size_t>(total, o.jobs > 0 ? static_cast<std::size_t>(o.jobs) : hardware);
    std::vector<std::thread> pool;
    for(std::size_t t = 0; t < threads; ++t) pool.emplace_back(worker);
    for(std::thread& thread : pool) thread.join();

    // Per-configuration statistics.
    std::vector<std::vector<Row>> rows(configs.size());
    for(std::size_t c = 0; c < configs.size(); ++c)
        for(const ScenarioResult& r : results[c]) rows[c].push_back(ToRow(r, o.hours));
    const auto column = [&](std::size_t c, double Row::*field){
        std::vector<double> values;
        for(const Row& row : rows[c]) values.push_back(row.*field);
        return values;
    };

    std::cout << "\nMean over the seeds (+/- standard error). PnL in ticks x units; spread + inventory = PnL.\n"
              << "difference = PnL/h minus the baseline's (" << configs[baseline].name << "), seed by seed\n\n"
              << std::left << std::setw(10) << "config" << std::right
              << std::setw(16) << "PnL/h" << std::setw(9) << "PnL/unit" << std::setw(10) << "spread/h" << std::setw(12) << "inventory/h"
              << std::setw(11) << "std 1h PnL" << std::setw(9) << "max DD" << std::setw(9) << "avg|pos|" << std::setw(9) << "% limit"
              << std::setw(11) << "markout1s" << std::setw(19) << "difference PnL/h";
    std::cout << std::setw(11) << "picked %";
    if(o.market == "qr") std::cout << std::setw(9) << "moves/h";
    std::cout << "\n" << std::fixed;

    for(std::size_t c = 0; c < configs.size(); ++c){
        const SampleStats pnl = Summarize(column(c, &Row::pnlPerHour));
        std::ostringstream pnlText;
        pnlText << std::fixed << std::setprecision(1) << pnl.mean << " +/- " << pnl.stdError;
        std::ostringstream differenceText;
        if(c == baseline){
            differenceText << "(baseline)";
        }else{
            const SampleStats d = PairedDifference(column(c, &Row::pnlPerHour), column(baseline, &Row::pnlPerHour));
            differenceText << std::fixed << std::setprecision(1) << std::showpos << d.mean << std::noshowpos << " +/- " << d.stdError;
        }
        std::cout << std::left << std::setw(10) << configs[c].name << std::right
                  << std::setw(16) << pnlText.str()
                  << std::setw(9) << std::setprecision(3) << Summarize(column(c, &Row::pnlPerUnit)).mean
                  << std::setw(10) << std::setprecision(1) << Summarize(column(c, &Row::spreadPerHour)).mean
                  << std::setw(12) << Summarize(column(c, &Row::inventoryPerHour)).mean
                  << std::setw(11) << HourlyStdText(Summarize(column(c, &Row::hourlyStd)))
                  << std::setw(9) << std::setprecision(0) << Summarize(column(c, &Row::maxDrawdown)).mean
                  << std::setw(9) << std::setprecision(1) << Summarize(column(c, &Row::avgAbsPosition)).mean
                  << std::setw(9) << Summarize(column(c, &Row::timeAtLimit)).mean
                  << std::setw(11) << std::setprecision(3) << Summarize(column(c, &Row::markout1s)).mean
                  << std::setw(19) << differenceText.str()
                  << std::setw(11) << std::setprecision(1) << Summarize(column(c, &Row::pickedOff)).mean;
        if(o.market == "qr") std::cout << std::setw(9) << std::setprecision(1) << Summarize(column(c, &Row::movesPerHour)).mean;
        std::cout << "\n";
    }

    if(!o.csv.empty()){
        try{
            WriteCsv(o.csv, o, configs, results);
        }catch(const std::exception& error){
            std::cerr << "Error: " << error.what() << "\n";
            return 1;
        }
        std::cout << "\nResults written to " << o.csv << "\n";
    }
    return 0;
}
