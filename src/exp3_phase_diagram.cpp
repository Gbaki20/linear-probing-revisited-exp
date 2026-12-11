#include "hash_tables.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

using namespace lp_exp;

enum OpType : uint8_t { OP_LOOKUP = 0, OP_UPDATE = 1 };

template <typename HT>
double measure_grid_cell(HT& ht, uint32_t n, double lf, double write_ratio, uint64_t seed,
                         bool init_graveyard = false) {
    FastRng rng(seed);
    uint32_t target = static_cast<uint32_t>(std::round(n * lf));
    std::vector<uint64_t> present;
    present.reserve(target + 16);
    uint64_t next_key = 1;

    while (present.size() < target) {
        uint64_t k = next_key++;
        ht.insert(k);
        present.push_back(k);
    }
    if constexpr (std::is_same_v<HT, GraveyardHT>) {
        if (init_graveyard) ht.force_graveyard_rebuild();
    }

    // Warmup updates to reach steady-state tombstone distribution
    constexpr uint32_t WARMUP_UPDATES = 25000;
    for (uint32_t i = 0; i < WARMUP_UPDATES; ++i) {
        size_t idx = rng.uniform(present.size());
        ht.erase(present[idx]);
        uint64_t nk = next_key++;
        ht.insert(nk);
        present[idx] = nk;
    }

    // Prepare 240,000 timed operations:
    // Each OP_UPDATE consists of 1 erase + 1 insert (= 2 ops), so we generate
    // num_updates_pairs = round(TOTAL_OPS * write_ratio / 2) and num_lookups = TOTAL_OPS - 2*pairs.
    constexpr uint32_t TOTAL_OPS = 240000;
    uint32_t update_pairs = static_cast<uint32_t>(std::round(TOTAL_OPS * write_ratio * 0.5));
    uint32_t num_lookups = TOTAL_OPS - 2 * update_pairs;

    // Pre-generate keys outside timed loop
    std::vector<uint64_t> del_keys(update_pairs);
    std::vector<uint64_t> ins_keys(update_pairs);
    std::vector<uint64_t> lkp_keys(num_lookups);
    std::vector<uint8_t> schedule;
    schedule.reserve(update_pairs + num_lookups);

    for (uint32_t i = 0; i < update_pairs; ++i) {
        size_t idx = rng.uniform(present.size());
        del_keys[i] = present[idx];
        uint64_t nk = next_key++;
        ins_keys[i] = nk;
        present[idx] = nk;
        schedule.push_back(OP_UPDATE);
    }
    for (uint32_t i = 0; i < num_lookups; ++i) {
        lkp_keys[i] = present[rng.uniform(present.size())];
        schedule.push_back(OP_LOOKUP);
    }

    // Deterministic Fisher-Yates shuffle so reads and writes are realistically interleaved
    for (size_t i = schedule.size() - 1; i > 0; --i) {
        size_t j = rng.uniform(i + 1);
        std::swap(schedule[i], schedule[j]);
    }

    uint32_t u_ptr = 0;
    uint32_t l_ptr = 0;
    uint64_t sink = 0;

    uint64_t t0 = now_ns();
    for (uint8_t op : schedule) {
        if (op == OP_UPDATE) {
            sink += ht.erase(del_keys[u_ptr]);
            sink += ht.insert(ins_keys[u_ptr]);
            ++u_ptr;
        } else {
            sink += ht.lookup(lkp_keys[l_ptr++]);
        }
    }
    uint64_t t1 = now_ns();
    double dt_s = (t1 - t0) / 1e9;
    volatile uint64_t keep = sink;
    (void)keep;
    return (TOTAL_OPS / 1e6) / dt_s;
}

int main() {
    std::filesystem::create_directories("results");
    constexpr uint32_t N = 1u << 19;  // 524,288 slots (8 MB)

    std::vector<double> load_factors = {0.65, 0.75, 0.85, 0.90, 0.95, 0.97};
    std::vector<double> write_ratios = {0.02, 0.05, 0.15, 0.30, 0.50, 0.80};

    std::ofstream fout("results/exp3_phase_diagram.csv");
    fout << "load_factor,write_ratio,robinhood_mops,graveyard_mops,zombie_mops,winner,zombie_vs_rh_ratio\n";

    std::cout << "=== Running Exp 3: Load Factor x Write Ratio Phase Diagram (N=" << N << ") ===\n";
    for (double lf : load_factors) {
        for (double wr : write_ratios) {
            uint64_t seed = static_cast<uint64_t>(lf * 1000) * 100 + static_cast<uint64_t>(wr * 100);
            auto median3 = [](double a, double b, double c) {
                if (a > b) std::swap(a, b);
                if (b > c) std::swap(b, c);
                if (a > b) std::swap(a, b);
                return b;
            };
            double rh_vals[3], gy_vals[3], zm_vals[3];
            for (int r = 0; r < 3; ++r) {
                {
                    RobinHoodHT ht(N);
                    rh_vals[r] = measure_grid_cell(ht, N, lf, wr, seed + 10 * r + 1);
                }
                {
                    GraveyardHT ht(N, 0.0);
                    gy_vals[r] = measure_grid_cell(ht, N, lf, wr, seed + 10 * r + 2, true);
                }
                {
                    ZombieHT ht(N, 3.0, 1.0, 0.0);
                    zm_vals[r] = measure_grid_cell(ht, N, lf, wr, seed + 10 * r + 3);
                }
            }
            double rh_mops = median3(rh_vals[0], rh_vals[1], rh_vals[2]);
            double gy_mops = median3(gy_vals[0], gy_vals[1], gy_vals[2]);
            double zm_mops = median3(zm_vals[0], zm_vals[1], zm_vals[2]);

            std::string winner = "RobinHoodHT";
            double best = rh_mops;
            if (gy_mops > best) {
                best = gy_mops;
                winner = "GraveyardHT";
            }
            if (zm_mops > best) {
                best = zm_mops;
                winner = "ZombieHT";
            }
            double ratio = zm_mops / rh_mops;

            fout << std::fixed << std::setprecision(4) << lf << "," << wr << "," << rh_mops << ","
                 << gy_mops << "," << zm_mops << "," << winner << "," << ratio << "\n";

            std::cout << "  lf=" << std::setw(2) << (int)std::round(lf * 100) << "% | wr="
                      << std::setw(2) << (int)std::round(wr * 100) << "%"
                      << " | RH=" << std::fixed << std::setprecision(2) << std::setw(5) << rh_mops
                      << " | GY=" << std::setw(5) << gy_mops
                      << " | ZM=" << std::setw(5) << zm_mops
                      << " | ZM/RH=" << std::setw(4) << ratio << "x"
                      << " -> " << winner << "\n";
        }
    }
    fout.close();
    std::cout << "\nExp 3 completed! Saved to results/exp3_phase_diagram.csv\n";
    return 0;
}
