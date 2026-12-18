// Runs the queue-reactive flow with a moving reference price (Model III) on a grid of (theta, thetaReinit) and measures,
// for each point, the two statistics of Fig. 10 of Huang, Lehalle & Rosenbaum (2014):
//   - the 10-minute volatility: standard deviation of the 10-minute changes of the mid-price, in ticks;
//   - the mean reversion ratio eta = Nc / (2 Na) of the reference price, where Nc counts consecutive moves in the same
//     direction (continuations) and Na consecutive moves in opposite directions (alternations).

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Exchange.h"
#include "QueueReactiveTraders.h"
#include "Simulator.h"

namespace {

struct Options{
    std::uint64_t seed = 42;
    double hours = 50.0;                                     // simulated hours per grid point, after warm-up
    std::vector<double> grid{0.0, 0.2, 0.4, 0.6, 0.8, 1.0};  // values of theta and of thetaReinit
    std::string csv;
};

void PrintUsage(){
    std::cerr << "Usage: qr_price [--seed N] [--hours H] [--grid v1,v2,...] [--csv FILE]\n"
              << "  --seed N     seed of the flow (default 42)\n"
              << "  --hours H    simulated hours per (theta, thetaReinit) point (default 50)\n"
              << "  --grid LIST  values used for both theta and thetaReinit (default 0,0.2,0.4,0.6,0.8,1)\n"
              << "  --csv FILE   write theta,theta_reinit,vol_10min_ticks,eta,moves_per_hour,windows\n";
}

std::vector<double> ParseList(const std::string& text){
    std::vector<double> values;
    std::stringstream stream{text};
    std::string item;
    while(std::getline(stream, item, ',')){
        const double value = std::stod(item);
        if(value < 0.0 || value > 1.0) throw std::invalid_argument("grid values must be in [0, 1]");
        values.push_back(value);
    }
    if(values.empty()) throw std::invalid_argument("empty grid");
    return values;
}

Options ParseArgs(int argc, char* argv[]){
    Options options;
    try{
        for(int i = 1; i < argc; ++i){
            const std::string name = argv[i];
            if(name == "--help"){ PrintUsage(); std::exit(0); }
            if(i + 1 >= argc) throw std::invalid_argument("missing value for " + name);
            const std::string value = argv[++i];

            if(name == "--seed") options.seed = std::stoull(value);
            else if(name == "--hours") options.hours = std::stod(value);
            else if(name == "--grid") options.grid = ParseList(value);
            else if(name == "--csv") options.csv = value;
            else throw std::invalid_argument("unknown option " + name);
        }
        if(options.hours <= 0.0) throw std::invalid_argument("--hours must be positive");
    }catch(const std::exception& error){
        std::cerr << "Error: " << error.what() << "\n";
        PrintUsage();
        std::exit(1);
    }
    return options;
}

struct PointResult{
    double theta{};
    double thetaReinit{};
    double volatility{};     // std of 10-minute mid changes, in ticks
    double eta{};            // NaN if there was no alternation
    double movesPerHour{};
    std::size_t windows{};   // number of 10-minute changes used for the volatility
};

// Mid of the book; when one side is empty, the reference price of the flow.
double Mid(const Exchange& exchange, const QueueReactiveTraders& flow){
    const auto bid = exchange.Book().BestBid();
    const auto ask = exchange.Book().BestAsk();
    if(bid && ask) return 0.5 * (static_cast<double>(*bid) + static_cast<double>(*ask));
    return flow.ReferencePrice();
}

PointResult RunPoint(std::uint64_t seed, double theta, double thetaReinit, double hours){
    constexpr SimTime kWindow = 600 * kSecond;   // 10 minutes
    constexpr SimTime kWarmup = 600 * kSecond;

    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveConfig config;
    config.seed = seed;
    config.theta = theta;
    config.thetaReinit = thetaReinit;
    QueueReactiveTraders flow{simulator, exchange, config};

    // Continuations and alternations of the reference price, counted after the warm-up.
    std::uint64_t continuations = 0, alternations = 0, moves = 0;
    int lastDirection = 0;
    bool measuring = false;
    flow.SetPriceMoveListener([&](int direction, bool){
        if(!measuring) return;
        ++moves;
        if(lastDirection != 0) (direction == lastDirection ? continuations : alternations) += 1;
        lastDirection = direction;
    });

    flow.Start();
    simulator.RunUntil(kWarmup);
    measuring = true;

    const auto windows = static_cast<std::size_t>(std::llround(hours * 6.0));
    std::vector<double> changes;
    changes.reserve(windows);
    double previous = Mid(exchange, flow);
    for(std::size_t w = 1; w <= windows; ++w){
        simulator.RunUntil(kWarmup + static_cast<SimTime>(w) * kWindow);
        const double mid = Mid(exchange, flow);
        changes.push_back(mid - previous);
        previous = mid;
    }

    double mean = 0.0;
    for(const double c : changes) mean += c;
    mean /= static_cast<double>(changes.size());
    double variance = 0.0;
    for(const double c : changes) variance += (c - mean) * (c - mean);
    variance /= static_cast<double>(changes.size() > 1 ? changes.size() - 1 : 1);

    PointResult result;
    result.theta = theta;
    result.thetaReinit = thetaReinit;
    result.volatility = std::sqrt(variance);
    result.eta = alternations > 0 ? static_cast<double>(continuations) / (2.0 * static_cast<double>(alternations))
                                  : std::numeric_limits<double>::quiet_NaN();
    result.movesPerHour = static_cast<double>(moves) / hours;
    result.windows = changes.size();
    return result;
}

} // namespace

int main(int argc, char* argv[]){
    const Options options = ParseArgs(argc, argv);

    std::cout << "Queue-reactive Model III, seed " << options.seed << ", " << options.hours
              << " simulated hours per point (after 10 min of warm-up)\n"
              << "vol = std of the 10-minute mid changes (ticks); eta = Nc / (2 Na) of the reference price\n\n"
              << " theta  reinit   vol(ticks)    eta   moves/hour\n" << std::fixed;

    std::vector<PointResult> results;
    for(const double theta : options.grid){
        for(const double thetaReinit : options.grid){
            const PointResult r = RunPoint(options.seed, theta, thetaReinit, options.hours);
            results.push_back(r);
            std::cout << std::setprecision(2) << std::setw(6) << r.theta << "  " << std::setw(6) << r.thetaReinit
                      << "  " << std::setw(10) << std::setprecision(3) << r.volatility
                      << "  " << std::setw(6) << r.eta
                      << "  " << std::setw(10) << std::setprecision(1) << r.movesPerHour << "\n";
        }
    }

    if(!options.csv.empty()){
        std::ofstream csv{options.csv};
        if(!csv){
            std::cerr << "Cannot open " << options.csv << "\n";
            return 1;
        }
        csv << "theta,theta_reinit,vol_10min_ticks,eta,moves_per_hour,windows\n" << std::setprecision(10);
        for(const PointResult& r : results){
            csv << r.theta << ',' << r.thetaReinit << ',' << r.volatility << ',';
            if(std::isnan(r.eta)) csv << "nan"; else csv << r.eta;
            csv << ',' << r.movesPerHour << ',' << r.windows << '\n';
        }
        std::cout << "\nResults written to " << options.csv << "\n";
    }
    return 0;
}
