#include "hash_tables.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace lp_exp;

// Helper to run hovering workload (alternating delete + insert at fixed load 1 - 1/x)
struct HoverResult {
    double avg_ins_probes = 0;
    double avg_ins_shifts = 0;
    double avg_pos_lookup = 0;
    double avg_neg_lookup = 0;
    double end_window_neg_lookup = 0;
    double avg_rebuild_work_per_ins = 0;
};

template <typename HT>
HoverResult run_hovering(HT& ht, uint32_t target_items, uint32_t warmup_pairs,
                         uint32_t measure_pairs, uint64_t seed,
                         bool init_graveyard = false,
                         uint32_t end_window_sample_period = 0) {
    FastRng rng(seed);
    std::vector<uint64_t> present;
    present.reserve(target_items + 16);
    uint64_t next_key = 1;

    while (present.size() < target_items) {
        uint64_t k = next_key++;
        ht.insert(k);
        present.push_back(k);
    }

    if constexpr (std::is_same_v<HT, GraveyardHT>) {
        if (init_graveyard) ht.force_graveyard_rebuild();
    }

    // Warmup alternating delete/insert
    for (uint32_t i = 0; i < warmup_pairs; ++i) {
        size_t idx = rng.uniform(present.size());
        uint64_t del_k = present[idx];
        ht.erase(del_k);
        uint64_t ins_k = next_key++;
        ht.insert(ins_k);
        present[idx] = ins_k;
    }

    ht.reset_counters();
    uint64_t neg_key_base = 1000000000000ULL + seed * 100000000ULL;
    uint64_t neg_idx = 0;

    uint64_t end_win_probes = 0;
    uint64_t end_win_queries = 0;

    for (uint32_t i = 0; i < measure_pairs; ++i) {
        size_t idx = rng.uniform(present.size());
        uint64_t del_k = present[idx];
        ht.erase(del_k);
        uint64_t ins_k = next_key++;
        ht.insert(ins_k);
        present[idx] = ins_k;

        // Interleave periodic positive & negative lookups
        if ((i & 7) == 0) {
            ht.lookup(present[rng.uniform(present.size())], false);
            ht.lookup(neg_key_base + (neg_idx++), true);
        }

        // Sample negative queries right before a rebuild window completes (for Exp 1B)
        if (end_window_sample_period > 0 &&
            (i + 1) % end_window_sample_period == end_window_sample_period - 1) {
            uint64_t before_p = ht.counters().neg_lookup_probes;
            uint64_t before_c = ht.counters().neg_lookups;
            for (int q = 0; q < 2000; ++q) {
                ht.lookup(neg_key_base + (neg_idx++), true);
            }
            end_win_probes += (ht.counters().neg_lookup_probes - before_p);
            end_win_queries += (ht.counters().neg_lookups - before_c);
        }
    }

    const auto& c = ht.counters();
    HoverResult r;
    r.avg_ins_probes = c.inserts ? static_cast<double>(c.insert_probes) / c.inserts : 0.0;
    r.avg_ins_shifts = c.inserts ? static_cast<double>(c.insert_shifts) / c.inserts : 0.0;
    r.avg_pos_lookup = c.lookups ? static_cast<double>(c.lookup_probes) / c.lookups : 0.0;
    r.avg_neg_lookup = c.neg_lookups ? static_cast<double>(c.neg_lookup_probes) / c.neg_lookups : 0.0;
    r.end_window_neg_lookup =
        end_win_queries ? static_cast<double>(end_win_probes) / end_win_queries : r.avg_neg_lookup;
    r.avg_rebuild_work_per_ins =
        c.inserts ? static_cast<double>(c.rebuild_work) / c.inserts : 0.0;
    return r;
}

template <typename HT>
HoverResult run_pure_insert(HT& ht, uint32_t n, double x, uint64_t seed) {
    uint32_t pre_items = static_cast<uint32_t>(std::floor(n * (1.0 - 1.25 / x)));
    uint32_t end_items = static_cast<uint32_t>(std::floor(n * (1.0 - 1.0 / x)));
    if (end_items <= pre_items) end_items = pre_items + 1;

    uint64_t next_key = 1 + seed * 10000000ULL;
    for (uint32_t i = 0; i < pre_items; ++i) {
        ht.insert(next_key++);
    }
    if constexpr (std::is_same_v<HT, GraveyardHT>) {
        ht.force_graveyard_rebuild();
    }
    ht.reset_counters();
    for (uint32_t i = pre_items; i < end_items; ++i) {
        ht.insert(next_key++);
    }
    // Sample 10000 negative lookups at final load 1 - 1/x
    uint64_t neg_base = 9000000000000ULL + seed * 1000000ULL;
    for (uint32_t q = 0; q < 10000; ++q) {
        ht.lookup(neg_base + q, true);
    }

    const auto& c = ht.counters();
    HoverResult r;
    r.avg_ins_probes = c.inserts ? static_cast<double>(c.insert_probes) / c.inserts : 0.0;
    r.avg_ins_shifts = c.inserts ? static_cast<double>(c.insert_shifts) / c.inserts : 0.0;
    r.avg_neg_lookup = c.neg_lookups ? static_cast<double>(c.neg_lookup_probes) / c.neg_lookups : 0.0;
    r.avg_rebuild_work_per_ins =
        c.inserts ? static_cast<double>(c.rebuild_work) / c.inserts : 0.0;
    return r;
}

int main() {
    std::filesystem::create_directories("results");
    constexpr uint32_t N = 1u << 18;  // 262,144 slots

    // ========================================================================
    // Exp 1A: Hovering workload scaling with x
    // ========================================================================
    std::cout << "=== Running Exp 1A: Hovering Workload Scaling (N=" << N << ") ===\n";
    std::ofstream f1a("results/exp1a_hovering.csv");
    f1a << "x,load_factor,method,avg_ins_probes,avg_ins_shifts,avg_pos_lookup,avg_neg_lookup,avg_rebuild_work\n";

    std::vector<double> xs = {5, 8, 10, 16, 20, 32, 50};
    for (double x : xs) {
        double lf = 1.0 - 1.0 / x;
        uint32_t target = static_cast<uint32_t>(std::round(N * lf));
        uint32_t R_small = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(N / (2.0 * x))));
        double lgx = std::log2(x);
        uint32_t R_large =
            std::max<uint32_t>(R_small, static_cast<uint32_t>(std::round(N / std::max(4.0, lgx * lgx))));
        uint32_t warmup = std::max<uint32_t>(30000, R_large);
        uint32_t measure = std::max<uint32_t>(120000, 3 * R_large);

        auto record = [&](const std::string& m, const HoverResult& r) {
            f1a << std::fixed << std::setprecision(4) << x << "," << lf << "," << m << ","
                << r.avg_ins_probes << "," << r.avg_ins_shifts << "," << r.avg_pos_lookup << ","
                << r.avg_neg_lookup << "," << r.avg_rebuild_work_per_ins << "\n";
            std::cout << "  x=" << std::setw(2) << (int)x << " (" << std::fixed << std::setprecision(2)
                      << lf * 100 << "%) | " << std::setw(18) << m
                      << " | ins_probes=" << std::setw(8) << r.avg_ins_probes
                      << " | neg_q=" << std::setw(6) << r.avg_neg_lookup << "\n";
        };

        {
            RobinHoodHT ht(N);
            record("RobinHood_NoTomb", run_hovering(ht, target, 30000, 80000, 1000 + (uint64_t)x));
        }
        {
            TombstoneOrderedHT ht(N, R_small);
            record("Tomb_SmallR", run_hovering(ht, target, warmup, measure, 2000 + (uint64_t)x));
        }
        {
            TombstoneOrderedHT ht(N, R_large);
            record("Tomb_LargeR", run_hovering(ht, target, warmup, measure, 3000 + (uint64_t)x));
        }
        {
            GraveyardHT ht(N, 0.0);
            record("GraveyardHT",
                   run_hovering(ht, target, 30000, 120000, 4000 + (uint64_t)x, true));
        }
        {
            ZombieHT ht(N, 3.0, 1.0, 0.70);
            record("ZombieHT", run_hovering(ht, target, 30000, 120000, 5000 + (uint64_t)x));
        }
    }
    f1a.close();

    // ========================================================================
    // Exp 1A-Pure: Pure insertion-only workload (ZERO deletions!)
    // ========================================================================
    std::cout << "\n=== Running Exp 1A-Pure: Insertion-Only Workload (N=" << N << ") ===\n";
    std::ofstream f1p("results/exp1a_pure_insert.csv");
    f1p << "x,load_factor,method,avg_ins_probes,avg_ins_shifts,avg_neg_lookup,avg_rebuild_work\n";

    for (double x : xs) {
        double lf = 1.0 - 1.0 / x;
        auto record_p = [&](const std::string& m, const HoverResult& r) {
            f1p << std::fixed << std::setprecision(4) << x << "," << lf << "," << m << ","
                << r.avg_ins_probes << "," << r.avg_ins_shifts << "," << r.avg_neg_lookup << ","
                << r.avg_rebuild_work_per_ins << "\n";
            std::cout << "  [PureIns] x=" << std::setw(2) << (int)x << " | " << std::setw(18) << m
                      << " | ins_probes=" << std::setw(8) << r.avg_ins_probes
                      << " | neg_q=" << std::setw(6) << r.avg_neg_lookup << "\n";
        };
        {
            RobinHoodHT ht(N);
            record_p("RobinHood_NoTomb", run_pure_insert(ht, N, x, 6000 + (uint64_t)x));
        }
        {
            GraveyardHT ht(N, 0.50);
            record_p("GraveyardHT", run_pure_insert(ht, N, x, 7000 + (uint64_t)x));
        }
        {
            ZombieHT ht(N, 3.0, 1.0, 0.50);
            record_p("ZombieHT", run_pure_insert(ht, N, x, 8000 + (uint64_t)x));
        }
    }
    f1p.close();

    // ========================================================================
    // Exp 1B: Rebuild window R Scissor Tradeoff (Theorem 1 & Corollary 6)
    // Fix alpha = 0.96 (x = 25), sweep R/n from 0.002 to 1.0
    // ========================================================================
    std::cout << "\n=== Running Exp 1B: R Scissor Tradeoff (N=" << N << ", x=25, alpha=96%) ===\n";
    std::ofstream f1b("results/exp1b_R_tradeoff.csv");
    f1b << "R_over_n,R,method,avg_ins_probes,avg_neg_lookup,end_window_neg_lookup\n";

    constexpr double X_B = 25.0;
    constexpr double LF_B = 1.0 - 1.0 / X_B;
    uint32_t target_b = static_cast<uint32_t>(std::round(N * LF_B));

    std::vector<double> ratios = {0.002, 0.005, 0.01, 0.02, 0.04, 0.08, 0.16, 0.32, 0.64, 1.0};
    for (double ratio : ratios) {
        uint32_t R = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(N * ratio)));
        uint32_t warmup = R;  // Align right to start of a fresh rebuild window!
        uint32_t measure = std::max<uint32_t>(2 * R, 120000);
        // Round measure to a multiple of R so we span exact integer windows
        measure = ((measure + R - 1) / R) * R;

        TombstoneOrderedHT ht(N, R);
        auto res = run_hovering(ht, target_b, warmup, measure, 9000 + R, false, R);
        f1b << std::fixed << std::setprecision(5) << ratio << "," << R << ",TombstoneOrderedHT,"
            << res.avg_ins_probes << "," << res.avg_neg_lookup << "," << res.end_window_neg_lookup
            << "\n";
        std::cout << "  R/n=" << std::setw(6) << ratio << " (R=" << std::setw(6) << R
                  << ") | ins_probes=" << std::setw(8) << std::setprecision(2) << res.avg_ins_probes
                  << " | avg_neg_q=" << std::setw(6) << res.avg_neg_lookup
                  << " | end_win_neg_q=" << std::setw(6) << res.end_window_neg_lookup << "\n";
    }

    // GraveyardHT horizontal reference at exact same x=25
    {
        GraveyardHT ht(N, 0.0);
        auto res = run_hovering(ht, target_b, 40000, 160000, 9999, true);
        f1b << "0.0,0,GraveyardHT_Ref," << res.avg_ins_probes << "," << res.avg_neg_lookup << ","
            << res.end_window_neg_lookup << "\n";
        std::cout << "  [Ref] GraveyardHT      | ins_probes=" << std::setw(8) << res.avg_ins_probes
                  << " | avg_neg_q=" << std::setw(6) << res.avg_neg_lookup << "\n";
    }
    f1b.close();

    std::cout << "\nExp 1 completed! CSV files saved to results/.\n";
    return 0;
}
