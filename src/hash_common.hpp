#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <string>
#include <vector>

namespace lp_exp {

// High-quality 64-bit mixing hash (SplitMix64) — fast, uniform, deterministic.
inline uint64_t splitmix64(uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

// Fast deterministic PRNG (xoshiro256** / splitmix64 wrapper)
struct FastRng {
    uint64_t state;
    explicit FastRng(uint64_t seed = 42) : state(seed) {}
    inline uint64_t next() noexcept {
        state += 0x9e3779b97f4a7c15ULL;
        uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    inline uint64_t uniform(uint64_t bound) noexcept {
        return next() % bound;
    }
    inline double uniform01() noexcept {
        return (next() >> 11) * (1.0 / 9007199254740992.0);
    }
};

// High-resolution monotonic clock in nanoseconds
inline uint64_t now_ns() noexcept {
    using clock = std::chrono::steady_clock;
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            clock::now().time_since_epoch())
            .count());
}

struct LatencyStats {
    double min_us = 0.0;
    double p50_us = 0.0;
    double p99_us = 0.0;
    double p999_us = 0.0;
    double max_us = 0.0;
    double mean_us = 0.0;
    double std_us = 0.0;
    size_t count = 0;
};

inline LatencyStats compute_latency_stats(std::vector<double> samples_us) {
    LatencyStats s;
    if (samples_us.empty()) return s;
    s.count = samples_us.size();
    std::sort(samples_us.begin(), samples_us.end());
    auto pct = [&](double p) -> double {
        double idx = p * static_cast<double>(samples_us.size() - 1);
        size_t lo = static_cast<size_t>(idx);
        size_t hi = std::min(lo + 1, samples_us.size() - 1);
        double frac = idx - static_cast<double>(lo);
        return samples_us[lo] * (1.0 - frac) + samples_us[hi] * frac;
    };
    s.min_us = samples_us.front();
    s.p50_us = pct(0.50);
    s.p99_us = pct(0.99);
    s.p999_us = pct(0.999);
    s.max_us = samples_us.back();
    double sum = std::accumulate(samples_us.begin(), samples_us.end(), 0.0);
    s.mean_us = sum / static_cast<double>(samples_us.size());
    double var = 0.0;
    for (double v : samples_us) {
        double diff = v - s.mean_us;
        var += diff * diff;
    }
    s.std_us = std::sqrt(var / static_cast<double>(samples_us.size()));
    return s;
}

// Operation probe counter summary
struct ProbeCounters {
    uint64_t inserts = 0;
    uint64_t insert_probes = 0;
    uint64_t insert_shifts = 0;
    uint64_t deletes = 0;
    uint64_t delete_probes = 0;
    uint64_t lookups = 0;
    uint64_t lookup_probes = 0;
    uint64_t neg_lookups = 0;
    uint64_t neg_lookup_probes = 0;
    uint64_t rebuild_count = 0;
    uint64_t rebuild_work = 0;

    void reset() { *this = ProbeCounters{}; }
};

}  // namespace lp_exp
