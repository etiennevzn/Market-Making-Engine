// Runs the queue-reactive flow alone (no market maker) and prints, for each of the first three queues,
// the empirical time-weighted distribution of its size next to the stationary distribution pi(n)
// (compare with Fig. 3 of Huang, Lehalle & Rosenbaum, 2014).

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Exchange.h"
#include "QueueReactiveTraders.h"
#include "Simulator.h"

namespace {

struct Options{
    std::uint64_t seed = 42;
    double duration = 20'000.0;   // simulated seconds after warm-up
    double warmup = 100.0;
    double threshold = 1e-3;      // rows are printed while pi(n) or an empirical value exceeds it
    std::string csv;              // if set, every n from 0 to kCsvMaxN is also written to this file
};

constexpr std::size_t kCsvMaxN = 100;   // Fig. 3 of the paper stops at 50 AES; the extra rows show the tails

void PrintUsage(){
    std::cerr << "Usage: qr_hist [--seed N] [--duration S] [--warmup S] [--threshold P] [--csv FILE]\n"
              << "  --seed N       seed of the flow (default 42)\n"
              << "  --duration S   simulated seconds measured after the warm-up (default 20000)\n"
              << "  --warmup S     simulated seconds discarded at the start (default 100)\n"
              << "  --threshold P  smallest probability printed (default 0.001)\n"
              << "  --csv FILE     also write level,n,pi,sim_bid,sim_ask,sim for n = 0.." << kCsvMaxN << "\n"
              << "                 (sim = bid and ask pooled, as the paper aggregates Q-i and Qi)\n";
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
            else if(name == "--duration") options.duration = std::stod(value);
            else if(name == "--warmup") options.warmup = std::stod(value);
            else if(name == "--threshold") options.threshold = std::stod(value);
            else if(name == "--csv") options.csv = value;
            else throw std::invalid_argument("unknown option " + name);
        }
        if(options.duration <= 0.0 || options.warmup < 0.0) throw std::invalid_argument("durations must be positive");
    }catch(const std::exception& error){
        std::cerr << "Error: " << error.what() << "\n";
        PrintUsage();
        std::exit(1);
    }
    return options;
}

std::vector<double> Normalise(std::vector<double> values){
    double sum = 0.0;
    for(const double v : values) sum += v;
    if(sum > 0.0) for(double& v : values) v /= sum;
    return values;
}

double At(const std::vector<double>& values, std::size_t n){
    return n < values.size() ? values[n] : 0.0;
}

double Mean(const std::vector<double>& distribution){
    double mean = 0.0;
    for(std::size_t n = 0; n < distribution.size(); ++n) mean += static_cast<double>(n) * distribution[n];
    return mean;
}

double TotalVariation(const std::vector<double>& p, const std::vector<double>& q){
    double sum = 0.0;
    for(std::size_t n = 0; n < std::max(p.size(), q.size()); ++n) sum += std::abs(At(p, n) - At(q, n));
    return 0.5 * sum;
}

// One row per (level, n). Plain comma-separated values with '.' decimals, for scripts; Excel with a French locale
// expects ';' and ',' and must import it through Data > From Text/CSV.
void WriteCsv(const std::string& path, const QueueReactiveTraders& flow){
    std::ofstream csv{path};
    if(!csv){
        std::cerr << "Cannot open " << path << "\n";
        std::exit(1);
    }

    csv << "level,n,pi,sim_bid,sim_ask,sim\n" << std::setprecision(10);
    for(int level = 1; level <= QueueReactiveTraders::kLevels; ++level){
        const std::vector<double>& pi = flow.Stationary(level);
        const std::vector<double> bid = Normalise(flow.OccupancyTime(Side::Buy, level));
        const std::vector<double> ask = Normalise(flow.OccupancyTime(Side::Sell, level));

        // Both sides are measured over the same duration, so pooling them is the mean of the two distributions.
        for(std::size_t n = 0; n <= kCsvMaxN; ++n){
            csv << level << ',' << n << ',' << At(pi, n) << ',' << At(bid, n) << ',' << At(ask, n) << ','
                << 0.5 * (At(bid, n) + At(ask, n)) << '\n';
        }
    }

    std::cout << "\nDistributions written to " << path << "\n";
}

} // namespace

int main(int argc, char* argv[]){
    const Options options = ParseArgs(argc, argv);

    Simulator simulator;
    Exchange exchange{simulator};
    QueueReactiveConfig config;
    config.seed = options.seed;
    QueueReactiveTraders flow{simulator, exchange, config};

    flow.Start();
    const SimTime warmupEnd = static_cast<SimTime>(options.warmup * static_cast<double>(kSecond));
    simulator.RunUntil(warmupEnd);
    flow.ResetOccupancy();
    simulator.RunUntil(warmupEnd + static_cast<SimTime>(options.duration * static_cast<double>(kSecond)));

    std::cout << "Queue-reactive Model I, seed " << options.seed << ", " << options.duration << " s measured after "
              << options.warmup << " s of warm-up, " << flow.EventCount() << " events, AES = " << config.aesVolume << " lots\n"
              << "Queue sizes in AES; empirical = share of time spent at each size.\n";

    std::cout << std::fixed;
    for(int level = 1; level <= QueueReactiveTraders::kLevels; ++level){
        const std::vector<double>& pi = flow.Stationary(level);
        const std::vector<double> bid = Normalise(flow.OccupancyTime(Side::Buy, level));
        const std::vector<double> ask = Normalise(flow.OccupancyTime(Side::Sell, level));

        std::cout << "\nLevel " << level << " (Q-" << level << " / Q" << level << ")\n"
                  << "   n     Q-" << level << "      Q" << level << "      pi(n)\n";

        for(std::size_t n = 0; n < pi.size(); ++n){
            if(At(bid, n) < options.threshold && At(ask, n) < options.threshold && pi[n] < options.threshold) continue;
            std::cout << std::setw(4) << n << "  " << std::setprecision(4)
                      << std::setw(7) << At(bid, n) << "  " << std::setw(7) << At(ask, n) << "  " << std::setw(7) << pi[n] << "  "
                      << std::string(static_cast<std::size_t>(std::lround(pi[n] * 200.0)), '#') << "\n";
        }

        std::cout << "  mean: Q-" << level << " " << std::setprecision(3) << Mean(bid) << ", Q" << level << " " << Mean(ask)
                  << ", pi " << Mean(pi) << "   total variation to pi: " << std::setprecision(4)
                  << TotalVariation(bid, pi) << " / " << TotalVariation(ask, pi) << "\n";
    }

    if(!options.csv.empty()) WriteCsv(options.csv, flow);
    return 0;
}
