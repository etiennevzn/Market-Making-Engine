// Measures, on the queue-reactive market (Model III), the market parameters of the Avellaneda-Stoikov strategy:
//   - sigma (ticks / sqrt(s)) from the changes of the reference price over several horizons (signature plot);
//   - k (per tick) from the fill intensity lambda(delta) of probe quotes at distance delta from the mid,
//     fitted as lambda(delta) = A exp(-k delta).
// Then prints the mm_run command line that uses them.

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

#include "QrCalibration.h"

namespace {

struct Options{
    CalibrationConfig config;
    double sigmaHorizon = 600.0;   // horizon whose sigma is suggested for mm_run
    std::string csv;
};

void PrintUsage(){
    std::cerr << "Usage: qr_calib [--seed N] [--hours H] [--theta T] [--theta-reinit R] [--refresh MS] [--offsets N]\n"
              << "                [--sigma-horizon S] [--no-probes] [--csv FILE]\n"
              << "  --seed N           seed of the flow (default 42)\n"
              << "  --hours H          simulated hours, after 10 min of warm-up (default 50)\n"
              << "  --theta T          Model III theta (default 0.7)\n"
              << "  --theta-reinit R   Model III thetaReinit (default 0.85)\n"
              << "  --refresh MS       review interval of the probe quotes, in ms (default 100, as the market maker)\n"
              << "  --offsets N        probe quotes per side, at offsets 0..N-1 ticks (default 5)\n"
              << "  --sigma-horizon S  horizon (s) of the sigma suggested for mm_run, one of 1,10,60,300,600 (default 600)\n"
              << "  --no-probes        measure sigma only\n"
              << "  --csv FILE         write kind,x,value,count,exposure_s (kind = sigma or fill)\n";
}

Options ParseArgs(int argc, char* argv[]){
    Options options;
    try{
        for(int i = 1; i < argc; ++i){
            const std::string name = argv[i];
            if(name == "--help"){ PrintUsage(); std::exit(0); }
            if(name == "--no-probes"){ options.config.probes = false; continue; }
            if(i + 1 >= argc) throw std::invalid_argument("missing value for " + name);
            const std::string value = argv[++i];

            if(name == "--seed") options.config.seed = std::stoull(value);
            else if(name == "--hours") options.config.hours = std::stod(value);
            else if(name == "--theta") options.config.theta = std::stod(value);
            else if(name == "--theta-reinit") options.config.thetaReinit = std::stod(value);
            else if(name == "--refresh") options.config.refreshInterval = std::stoll(value) * kMillisecond;
            else if(name == "--offsets") options.config.probeOffsets = std::stoi(value);
            else if(name == "--sigma-horizon") options.sigmaHorizon = std::stod(value);
            else if(name == "--csv") options.csv = value;
            else throw std::invalid_argument("unknown option " + name);
        }
        const auto& c = options.config;
        if(c.hours <= 0.0) throw std::invalid_argument("--hours must be positive");
        if(c.theta < 0.0 || c.theta > 1.0 || c.thetaReinit < 0.0 || c.thetaReinit > 1.0)
            throw std::invalid_argument("--theta and --theta-reinit must be in [0, 1]");
        if(c.refreshInterval <= 0) throw std::invalid_argument("--refresh must be positive");
        if(c.probeOffsets <= 0) throw std::invalid_argument("--offsets must be positive");
    }catch(const std::exception& error){
        std::cerr << "Error: " << error.what() << "\n";
        PrintUsage();
        std::exit(1);
    }
    return options;
}

} // namespace

int main(int argc, char* argv[]){
    const Options options = ParseArgs(argc, argv);
    const CalibrationConfig& c = options.config;

    std::cout << "Queue-reactive Model III (theta " << c.theta << ", thetaReinit " << c.thetaReinit << "), seed " << c.seed
              << ", " << c.hours << " simulated hours after 10 min of warm-up\n"
              << "probes: " << c.probeOffsets << " virtual 1-lot quotes per side, reviewed every "
              << c.refreshInterval / kMillisecond << " ms\n\n";

    const CalibrationResult result = Calibrate(c);

    std::cout << std::fixed << "Volatility of the reference price (signature plot)\n"
              << "  horizon(s)   sigma(ticks/sqrt(s))   std over the horizon(ticks)\n";
    for(const SigmaPoint& p : result.sigma)
        std::cout << "  " << std::setw(10) << std::setprecision(0) << p.horizon
                  << "   " << std::setw(20) << std::setprecision(4) << p.sigma
                  << "   " << std::setw(27) << std::setprecision(3) << p.sigma * std::sqrt(p.horizon) << "\n";

    std::cout << "\nFill intensity of the probe quotes (both sides pooled)\n"
              << "  delta(ticks)    fills   exposure(s)   lambda(fills/s)\n";
    for(const FillPoint& p : result.fills){
        if(p.exposure <= 0.0) continue;
        std::cout << "  " << std::setw(12) << std::setprecision(1) << p.delta
                  << "  " << std::setw(7) << p.fills
                  << "  " << std::setw(12) << std::setprecision(0) << p.exposure
                  << "  " << std::setw(16) << std::setprecision(6) << p.Intensity() << "\n";
    }

    std::cout << "\nReference price moves per hour: " << std::setprecision(1) << result.movesPerHour << "\n";

    const SigmaPoint* chosen = nullptr;
    for(const SigmaPoint& p : result.sigma)
        if(std::abs(p.horizon - options.sigmaHorizon) < 1e-9) chosen = &p;

    if(result.fitted){
        std::cout << "\nFit lambda(delta) = A exp(-k delta) on the deltas with at least " << c.minFills << " fills ("
                  << result.fit.points << " points): A = " << std::setprecision(4) << result.fit.a
                  << " /s, k = " << result.fit.k << " /tick, weighted R^2 = " << std::setprecision(3) << result.fit.r2 << "\n";
    }else{
        std::cout << "\nNot enough fills to fit lambda(delta) (fewer than 2 deltas with " << c.minFills << " fills)\n";
    }
    if(chosen && result.fitted){
        std::cout << "\nSuggested: mm_run --market qr --theta " << c.theta << " --theta-reinit " << c.thetaReinit
                  << " --strategy as --sigma " << std::setprecision(4) << chosen->sigma
                  << " --k " << result.fit.k << "\n";
    }

    if(!options.csv.empty()){
        std::ofstream csv{options.csv};
        if(!csv){
            std::cerr << "Cannot open " << options.csv << "\n";
            return 1;
        }
        csv << "kind,x,value,count,exposure_s\n" << std::setprecision(10);
        for(const SigmaPoint& p : result.sigma) csv << "sigma," << p.horizon << ',' << p.sigma << ',' << p.increments << ",\n";
        for(const FillPoint& p : result.fills)
            if(p.exposure > 0.0) csv << "fill," << p.delta << ',' << p.Intensity() << ',' << p.fills << ',' << p.exposure << '\n';
        if(result.fitted) csv << "fit_k," << result.fit.points << ',' << result.fit.k << ",," << '\n'
                              << "fit_a," << result.fit.points << ',' << result.fit.a << ",," << '\n'
                              << "fit_r2," << result.fit.points << ',' << result.fit.r2 << ",," << '\n';
        std::cout << "\nResults written to " << options.csv << "\n";
    }
    return 0;
}
