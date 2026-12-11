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
// Exp 2A: 95% Load Factor Churn Cycles (Throughput + 50-op Latency Distribution)
// Follows SIGMOD 2025 (Zombie Hashing) churn methodology:
//   - N = 2^20 (1,048,576 slots, 16 MB)
//   - 95% load factor (x = 20)
//   - 120 churn cycles, each cycle performs 5% * N = 52,428 operations
//     (50% updates [25% delete + 25% insert] + 50% lookups [positive])
//   - Latency measured in batches of 50 operations (as in ZombieHT Table 5)
// ============================================================================
template <typename HT>
void run_churn_exp(const std::string& name, HT& ht, uint32_t n, double load_factor,
                   int num_cycles, uint64_t seed,
                   std::ofstream& f_tput, std::ofstream& f_lat,
                   bool init_graveyard = false) {
    FastRng rng(seed);
    uint32_t target = static_cast<uint32_t>(std::round(n * load_factor));
    uint32_t ops_per_cycle = static_cast<uint32_t>(std::round(n * 0.05));  // 5% of N
    uint32_t updates_per_cycle = ops_per_cycle / 4;                        // 25% del + 25% ins = 50% updates
    uint32_t lookups_per_cycle = ops_per_cycle / 2;                        // 50% lookups

    std::vector<uint64_t> present;
    present.reserve(target + 16);
    uint64_t next_key = 1;

    // Load phase
    while (present.size() < target) {
        uint64_t k = next_key++;
        ht.insert(k);
        present.push_back(k);
    }
    if constexpr (std::is_same_v<HT, GraveyardHT>) {
        if (init_graveyard) ht.force_graveyard_rebuild();
    }

    // Warmup 5 cycles so ZombieHT / GraveyardHT enter steady state
    for (int w = 0; w < 5; ++w) {
        for (uint32_t i = 0; i < updates_per_cycle; ++i) {
            size_t idx = rng.uniform(present.size());
            ht.erase(present[idx]);
            uint64_t nk = next_key++;
            ht.insert(nk);
            present[idx] = nk;
        }
    }

    constexpr uint32_t BATCH = 50;
    std::vector<double> ins_lat_us;
    std::vector<double> del_lat_us;
    std::vector<double> lkp_lat_us;
    ins_lat_us.reserve(num_cycles * (updates_per_cycle / BATCH + 1));
    del_lat_us.reserve(num_cycles * (updates_per_cycle / BATCH + 1));
    lkp_lat_us.reserve(num_cycles * (lookups_per_cycle / BATCH + 1));

    // Pre-allocated cycle scratch vectors (exclude RNG/key-prep from operation timing!)
    std::vector<size_t> del_indices(updates_per_cycle);
    std::vector<uint64_t> del_keys(updates_per_cycle);
    std::vector<uint64_t> ins_keys(updates_per_cycle);
    std::vector<uint64_t> lkp_keys(lookups_per_cycle);

    uint64_t dummy_sink = 0;
    double total_time_s = 0.0;
    uint64_t total_ops = 0;

    for (int cyc = 0; cyc < num_cycles; ++cyc) {
        // Prepare distinct live keys for this cycle via partial Fisher-Yates (outside timed region)
        size_t avail = present.size();
        for (uint32_t i = 0; i < updates_per_cycle; ++i) {
            size_t idx = rng.uniform(avail);
            del_indices[i] = idx;
            del_keys[i] = present[idx];
            uint64_t nk = next_key++;
            ins_keys[i] = nk;
            present[idx] = present[avail - 1];
            present[avail - 1] = nk;
            --avail;
        }
        for (uint32_t i = 0; i < lookups_per_cycle; ++i) {
            lkp_keys[i] = present[rng.uniform(present.size())];
        }

        // Timed churn cycle: Deletes -> Inserts -> Lookups (exact SIGMOD 2025 Sec 8.2 order)
        uint64_t cycle_t0 = now_ns();

        // Deletes in 50-op batches
        for (uint32_t i = 0; i < updates_per_cycle; i += BATCH) {
            uint32_t end = std::min(i + BATCH, updates_per_cycle);
            uint64_t t0 = now_ns();
            for (uint32_t j = i; j < end; ++j) {
                dummy_sink += ht.erase(del_keys[j]);
            }
            uint64_t t1 = now_ns();
            if (end - i == BATCH) {
                del_lat_us.push_back((t1 - t0) / 1000.0);
            }
        }

        // Inserts in 50-op batches
        for (uint32_t i = 0; i < updates_per_cycle; i += BATCH) {
            uint32_t end = std::min(i + BATCH, updates_per_cycle);
            uint64_t t0 = now_ns();
            for (uint32_t j = i; j < end; ++j) {
                dummy_sink += ht.insert(ins_keys[j]);
            }
            uint64_t t1 = now_ns();
            if (end - i == BATCH) {
                ins_lat_us.push_back((t1 - t0) / 1000.0);
            }
        }

        // Lookups in 50-op batches
        for (uint32_t i = 0; i < lookups_per_cycle; i += BATCH) {
            uint32_t end = std::min(i + BATCH, lookups_per_cycle);
            uint64_t t0 = now_ns();
            for (uint32_t j = i; j < end; ++j) {
                dummy_sink += ht.lookup(lkp_keys[j]);
            }
            uint64_t t1 = now_ns();
            if (end - i == BATCH) {
                lkp_lat_us.push_back((t1 - t0) / 1000.0);
            }
        }

        uint64_t cycle_t1 = now_ns();
        if (ht.size() != target) {
            std::cerr << "ERROR: load drift in " << name << " size=" << ht.size()
                      << " expected=" << target << "\n";
            std::exit(1);
        }
        double dt_s = (cycle_t1 - cycle_t0) / 1e9;
        uint32_t cycle_ops = 2 * updates_per_cycle + lookups_per_cycle;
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

    std::cout << "  " << std::setw(22) << name
              << " | avg=" << std::fixed << std::setprecision(2) << std::setw(5) << avg_mops
              << " Mops/s"
              << " | ins P50=" << std::setw(6) << s_ins.p50_us << " us"
              << " | ins Max=" << std::setw(9) << s_ins.max_us << " us"
              << " | ins Std=" << std::setw(7) << s_ins.std_us << " us"
              << " (sink=" << (dummy_sink & 1) << ")\n";
}

// ============================================================================
// Exp 2B: Ordered vs Unordered Linear Probing with/without Artificial Tombstones
// ============================================================================
template <typename HT>
void run_ord_vs_unord(const std::string& family, const std::string& variant, HT& ht, uint32_t n,
                      double lf, uint64_t seed, std::ofstream& fout, bool init_rebuild = false) {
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
    if (init_rebuild) {
        if constexpr (std::is_same_v<HT, GraveyardHT>) ht.force_graveyard_rebuild();
        if constexpr (std::is_same_v<HT, UnorderedLPHT>) ht.force_rebuild();
    }

    // Warmup
    for (uint32_t i = 0; i < 40000; ++i) {
        size_t idx = rng.uniform(present.size());
        ht.erase(present[idx]);
        uint64_t nk = next_key++;
        ht.insert(nk);
        present[idx] = nk;
    }

    ht.reset_counters();
    constexpr uint32_t UPDATES = 100000;   // 100k del + 100k ins = 200k updates (50%)
    constexpr uint32_t POS_LKP = 100000;   // 25% positive lookups
    constexpr uint32_t NEG_LKP = 100000;   // 25% negative lookups

    std::vector<uint64_t> del_k(UPDATES), ins_k(UPDATES), pos_k(POS_LKP), neg_k(NEG_LKP);
    for (uint32_t i = 0; i < UPDATES; ++i) {
        size_t idx = rng.uniform(present.size());
        del_k[i] = present[idx];
        ins_k[i] = next_key++;
        present[idx] = ins_k[i];
    }
    for (uint32_t i = 0; i < POS_LKP; ++i) pos_k[i] = present[rng.uniform(present.size())];
    for (uint32_t i = 0; i < NEG_LKP; ++i) neg_k[i] = 9000000000000ULL + seed * 1000000ULL + i;

    uint64_t sink = 0;
    uint64_t t0 = now_ns();
    for (uint32_t i = 0; i < UPDATES; ++i) {
        sink += ht.erase(del_k[i]);
        sink += ht.insert(ins_k[i]);
        sink += ht.lookup(pos_k[i], false);
        sink += ht.lookup(neg_k[i], true);
    }
    uint64_t t1 = now_ns();
    double dt_s = (t1 - t0) / 1e9;
    double mops = (4.0 * UPDATES / 1e6) / dt_s;

    const auto& c = ht.counters();
    double avg_ins = c.inserts ? static_cast<double>(c.insert_probes) / c.inserts : 0.0;
    double avg_pos = c.lookups ? static_cast<double>(c.lookup_probes) / c.lookups : 0.0;
    double avg_neg = c.neg_lookups ? static_cast<double>(c.neg_lookup_probes) / c.neg_lookups : 0.0;

    fout << std::fixed << std::setprecision(4) << lf << "," << family << "," << variant << ","
         << mops << "," << avg_ins << "," << avg_pos << "," << avg_neg << "\n";

    std::cout << "  lf=" << std::setprecision(0) << lf * 100 << "% | " << std::setw(10) << family
              << " | " << std::setw(18) << variant
              << " | tput=" << std::setprecision(2) << std::setw(5) << mops << " Mops/s"
              << " | ins=" << std::setw(6) << avg_ins
              << " | neg_q=" << std::setw(7) << avg_neg
              << " (s=" << (sink & 1) << ")\n";
}

int main() {
    std::filesystem::create_directories("results");
    constexpr uint32_t N = 1u << 20;  // 1,048,576 slots (~16 MB)

    std::cout << "=== Running Exp 2A: 95% Load Churn Aging (N=" << N << ", 120 cycles) ===\n";
    std::ofstream f_tput("results/exp2a_churn_throughput.csv");
    f_tput << "method,cycle,throughput_mops,mean_psl,max_psl,tombstone_count\n";
    std::ofstream f_lat("results/exp2a_latency_dist.csv");
    f_lat << "method,op,avg_mops,min_us,p50_us,p99_us,p999_us,max_us,std_us\n";

    constexpr int CYCLES = 120;
    {
        RobinHoodHT ht(N);
        run_churn_exp("RobinHoodHT", ht, N, 0.95, CYCLES, 201, f_tput, f_lat);
    }
    {
        TombstoneOrderedHT ht(N, 0);  // Never rebuild
        run_churn_exp("TombstoneHT_NoRebuild", ht, N, 0.95, CYCLES, 202, f_tput, f_lat);
    }
    {
        GraveyardHT ht(N, 0.80);
        run_churn_exp("GraveyardHT", ht, N, 0.95, CYCLES, 203, f_tput, f_lat, true);
    }
    {
        ZombieHT ht(N, 3.0, 1.0, 0.80);
        run_churn_exp("ZombieHT", ht, N, 0.95, CYCLES, 204, f_tput, f_lat);
    }
    f_tput.close();
    f_lat.close();

    std::cout << "\n=== Running Exp 2B: Ordered vs Unordered + Artificial Tombstones (N=" << N
              << ") ===\n";
    std::ofstream f2b("results/exp2b_ordered_vs_unordered.csv");
    f2b << "load_factor,family,variant,throughput_mops,avg_ins_probes,avg_pos_lookup,avg_neg_lookup\n";

    for (double lf : {0.85, 0.90, 0.95}) {
        {
            RobinHoodHT ht(N);
            run_ord_vs_unord("Ordered", "NoArtificialTomb", ht, N, lf, 301, f2b, false);
        }
        {
            GraveyardHT ht(N, 0.70);
            run_ord_vs_unord("Ordered", "WithArtificialTomb", ht, N, lf, 302, f2b, true);
        }
        {
            UnorderedLPHT ht(N, false, 0.70);
            run_ord_vs_unord("Unordered", "NoArtificialTomb", ht, N, lf, 303, f2b, true);
        }
        {
            UnorderedLPHT ht(N, true, 0.70);
            run_ord_vs_unord("Unordered", "WithArtificialTomb", ht, N, lf, 304, f2b, true);
        }
    }
    f2b.close();

    std::cout << "\nExp 2 completed! CSV files saved to results/.\n";
    return 0;
}
