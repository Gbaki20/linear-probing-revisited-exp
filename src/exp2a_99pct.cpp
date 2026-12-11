#include "hash_tables.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

using namespace lp_exp;

// ============================================================================
// Exp 2A-99%: 99% Load Factor (x = 100) Churn Cycles (Throughput + 50-op Latency)
//   - N = 2^20 (1,048,576 slots, 16 MB, matching 95% Exp 2A)
//   - 99% load factor (x = 100)
//   - 120 churn cycles; interleaved 50-op batches (del -> ins -> 2x lkp)
//     so load stays strictly locked at ~99.0% (no temporary dip to 97.7%)
//   - 3 core methods: RobinHoodHT, GraveyardHT, ZombieHT
// ============================================================================
template <typename HT>
void run_churn_99(const std::string& name, HT& ht, uint32_t n, int num_cycles, uint64_t seed,
                  std::ofstream& f_tput, std::ofstream& f_lat, bool init_graveyard = false) {
    FastRng rng(seed);
    constexpr double LF = 0.99;
    constexpr uint32_t BATCH = 50;
    uint32_t target = static_cast<uint32_t>(std::round(n * LF));
    // 50 batches per cycle: 2,500 deletes + 2,500 inserts + 5,000 lookups = 10,000 ops/cycle
    constexpr uint32_t NUM_BATCHES = 50;
    constexpr uint32_t UPDATES_PER_CYCLE = NUM_BATCHES * BATCH;
    constexpr uint32_t LOOKUPS_PER_CYCLE = 2 * UPDATES_PER_CYCLE;

    std::vector<uint64_t> present;
    present.reserve(target + 16);
    uint64_t next_key = 1;

    // Load phase to 99%
    while (present.size() < target) {
        uint64_t k = next_key++;
        ht.insert(k);
        present.push_back(k);
    }
    if constexpr (std::is_same_v<HT, GraveyardHT>) {
        if (init_graveyard) ht.force_graveyard_rebuild();
    }

    // Warmup 5 cycles so ZombieHT / GraveyardHT enter steady state at 99%
    for (int w = 0; w < 5; ++w) {
        for (uint32_t i = 0; i < UPDATES_PER_CYCLE; ++i) {
            size_t idx = rng.uniform(present.size());
            ht.erase(present[idx]);
            uint64_t nk = next_key++;
            ht.insert(nk);
            present[idx] = nk;
        }
    }

    std::vector<double> ins_lat_us;
    std::vector<double> del_lat_us;
    std::vector<double> lkp_lat_us;
    ins_lat_us.reserve(num_cycles * NUM_BATCHES);
    del_lat_us.reserve(num_cycles * NUM_BATCHES);
    lkp_lat_us.reserve(num_cycles * 2 * NUM_BATCHES);

    std::vector<uint64_t> del_keys(UPDATES_PER_CYCLE);
    std::vector<uint64_t> ins_keys(UPDATES_PER_CYCLE);
    std::vector<uint64_t> lkp_keys(LOOKUPS_PER_CYCLE);

    uint64_t dummy_sink = 0;
    double total_time_s = 0.0;
    uint64_t total_ops = 0;

    for (int cyc = 0; cyc < num_cycles; ++cyc) {
        // Partial Fisher-Yates without-replacement sampling (identical to 95% Exp 2A)
        size_t avail = present.size();
        for (uint32_t i = 0; i < UPDATES_PER_CYCLE; ++i) {
            size_t idx = rng.uniform(avail);
            del_keys[i] = present[idx];
            uint64_t nk = next_key++;
            ins_keys[i] = nk;
            present[idx] = present[avail - 1];
            present[avail - 1] = nk;
            --avail;
        }
        for (uint32_t i = 0; i < LOOKUPS_PER_CYCLE; ++i) {
            lkp_keys[i] = present[rng.uniform(avail)];
        }

        uint64_t cycle_t0 = now_ns();
        for (uint32_t b = 0; b < NUM_BATCHES; ++b) {
            uint32_t base = b * BATCH;
            // 50 deletes
            uint64_t t0 = now_ns();
            for (uint32_t j = 0; j < BATCH; ++j) dummy_sink += ht.erase(del_keys[base + j]);
            uint64_t t1 = now_ns();
            del_lat_us.push_back((t1 - t0) / 1000.0);

            // 50 inserts (immediately restores 99.0% load)
            uint64_t t2 = now_ns();
            for (uint32_t j = 0; j < BATCH; ++j) dummy_sink += ht.insert(ins_keys[base + j]);
            uint64_t t3 = now_ns();
            ins_lat_us.push_back((t3 - t2) / 1000.0);

            // 2 x 50 lookups
            for (uint32_t rep = 0; rep < 2; ++rep) {
                uint32_t lbase = (2 * b + rep) * BATCH;
                uint64_t t4 = now_ns();
                for (uint32_t j = 0; j < BATCH; ++j) dummy_sink += ht.lookup(lkp_keys[lbase + j]);
                uint64_t t5 = now_ns();
                lkp_lat_us.push_back((t5 - t4) / 1000.0);
            }
        }
        uint64_t cycle_t1 = now_ns();
        double dt_s = (cycle_t1 - cycle_t0) / 1e9;
        uint32_t cycle_ops = 2 * UPDATES_PER_CYCLE + LOOKUPS_PER_CYCLE;
        double mops = (cycle_ops / 1e6) / dt_s;
        total_time_s += dt_s;
        total_ops += cycle_ops;

        auto [mean_psl, max_psl] = ht.psl_stats();
        f_tput << name << "," << cyc << "," << std::fixed << std::setprecision(4) << mops << ","
               << mean_psl << "," << max_psl << "," << ht.tombstone_count() << "\n";
    }

    auto s_ins = compute_latency_stats(ins_lat_us);
    auto s_del = compute_latency_stats(del_lat_us);
    auto s_lkp = compute_latency_stats(lkp_lat_us);
    double avg_mops = (total_ops / 1e6) / total_time_s;

    auto write_lat = [&](const std::string& op, const LatencyStats& s) {
        f_lat << name << "," << op << "," << std::fixed << std::setprecision(3) << avg_mops << ","
              << s.min_us << "," << s.p50_us << "," << s.p99_us << "," << s.p999_us << ","
              << s.max_us << "," << s.std_us << "\n";
    };
    write_lat("insert", s_ins);
    write_lat("delete", s_del);
    write_lat("lookup", s_lkp);

    std::cout << "  " << std::setw(16) << name
              << " | avg=" << std::fixed << std::setprecision(3) << std::setw(6) << avg_mops
              << " Mops/s"
              << " | ins P50=" << std::setw(7) << s_ins.p50_us << " us"
              << " | ins P99.9=" << std::setw(9) << s_ins.p999_us << " us"
              << " | ins Max=" << std::setw(9) << s_ins.max_us << " us"
              << " (sink=" << (dummy_sink & 1) << ")\n";
}

int main() {
    std::filesystem::create_directories("results");
    constexpr uint32_t N = 1U << 20;  // 1,048,576 slots (16 MB)
    constexpr int CYCLES = 120;

    std::ofstream f_tput("results/exp2a_99_throughput.csv");
    f_tput << "method,cycle,throughput_mops,mean_psl,max_psl,tombstones\n";
    std::ofstream f_lat("results/exp2a_99_latency.csv");
    f_lat << "method,op,avg_mops,min_us,p50_us,p99_us,p999_us,max_us,std_us\n";

    std::cout << "=== Exp 2A-99%: 99% Load (x=100) Churn (N=2^20, 120 cycles) ===\n";
    {
        RobinHoodHT ht(N);
        run_churn_99("RobinHoodHT", ht, N, CYCLES, 9901, f_tput, f_lat);
    }
    {
        GraveyardHT ht(N);
        run_churn_99("GraveyardHT", ht, N, CYCLES, 9901, f_tput, f_lat, true);
    }
    {
        ZombieHT ht(N, 3.0, 1.0, 0.80);
        run_churn_99("ZombieHT", ht, N, CYCLES, 9901, f_tput, f_lat);
    }

    std::cout << "Done! Wrote exp2a_99_throughput.csv & exp2a_99_latency.csv\n";
    return 0;
}
