#include "BenchStats.h"

#include <cmath>
#include <stdexcept>

SampleStats Summarize(const std::vector<double>& values){
    SampleStats stats;
    double sum = 0.0;
    for(const double v : values){
        if(std::isnan(v)) continue;
        sum += v;
        ++stats.n;
    }
    if(stats.n == 0) return stats;
    stats.mean = sum / static_cast<double>(stats.n);
    if(stats.n < 2) return stats;

    double squares = 0.0;
    for(const double v : values)
        if(!std::isnan(v)) squares += (v - stats.mean) * (v - stats.mean);
    stats.sd = std::sqrt(squares / static_cast<double>(stats.n - 1));
    stats.stdError = stats.sd / std::sqrt(static_cast<double>(stats.n));
    return stats;
}

SampleStats PairedDifference(const std::vector<double>& a, const std::vector<double>& b){
    if(a.size() != b.size()) throw std::invalid_argument("PairedDifference: the two samples must have the same size");
    std::vector<double> differences;
    differences.reserve(a.size());
    for(std::size_t i = 0; i < a.size(); ++i)
        if(!std::isnan(a[i]) && !std::isnan(b[i])) differences.push_back(a[i] - b[i]);
    return Summarize(differences);
}
