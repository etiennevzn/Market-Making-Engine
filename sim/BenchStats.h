#pragma once

#include <cstddef>
#include <vector>

// Statistics over the seeds of a benchmark.

struct SampleStats{
    std::size_t n{};
    double mean{};
    double sd{};          // sample standard deviation (n - 1); 0 if n < 2
    double stdError{};    // sd / sqrt(n)
};

// NaN values (e.g. a metric undefined for one run) are left out.
SampleStats Summarize(const std::vector<double>& values);

// Statistics of a[i] - b[i]: compares two configurations run on the same seeds. Both vectors must have the same size;
// pairs with a NaN are left out. The common randomness of the market cancels out in the differences, so the standard
// error is usually much smaller than with two independent means.
SampleStats PairedDifference(const std::vector<double>& a, const std::vector<double>& b);
