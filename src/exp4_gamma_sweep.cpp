#include "hash_tables.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace lp_exp;

struct PhaseSpec {
    int id;
    double target_lf;
    double write_ratio;
    int cycles;
};

struct Runner {
    std::string name;
    double gamma_val = -1.0;
    std::unique_ptr<OrderedLPBase> ht;
    bool is_graveyard = false;
    bool is_adaptive = false;

    double total_time_s = 0.0;
    uint64_t total_ops = 0;
    double phase_time_s[4] = {0, 0, 0, 0};
    uint64_t phase_ops[4] = {0, 0, 0, 0};
    std::vector<double> ins_lat_us;
    double phase_cp_sum[4] = {0, 0, 0, 0};
    uint64_t phase_cp_cnt[4] = {0, 0, 0, 0};
    uint64_t dummy_sink = 0;
};

struct TrialResult {
    double overall_mops = 0.0;
    double pm[4] = {0, 0, 0, 0};
    double cp2 = 0.0;
    double cp3 = 0.0;
    double ins_p50_us = 0.0;
    double ins_p999_us = 0.0;
    double ins_max_us = 0.0;
    double p_lkp_probes[4] = {0, 0, 0, 0};
    double p_ins_shifts[4] = {0, 0, 0, 0};
    double p_reb_work[4] = {0, 0, 0, 0};
    double p_mean_psl[4] = {0, 0, 0, 0};
    double p_tombs[4] = {0, 0, 0, 0};
    std::vector<double> cycle_mops;
    std::vector<double> cycle_cp;
    uint64_t sink = 0;
};

int main() {
#ifdef _WIN32
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
#endif
    std::filesystem::create_directories("results");

    constexpr uint32_t N = 1U << 19;  // 524,288 slots (8 MB per table)
    constexpr uint32_t OPS_PER_CYCLE = 40000;
    constexpr uint32_t BATCH = 50;
    constexpr uint8_t OP_UPDATE = 1;
    constexpr uint8_t OP_LOOKUP = 0;
    constexpr int NUM_TRIALS = 3;

    std::vector<PhaseSpec> phases = {
        {1, 0.75, 0.05, 30},  // Phase 1: Low load, read-heavy
        {2, 0.95, 0.05, 30},  // Phase 2: High load, read-heavy
        {3, 0.96, 0.50, 30},  // Phase 3: High load, write-heavy
        {4, 0.75, 0.05, 30},  // Phase 4: Return to low load
    };
    const int TOTAL_CYCLES = 120;

    std::vector<double> gammas = {0.2, 0.4, 0.6, 0.8, 1.0, 1.2, 1.4, 1.6};
    const size_t NUM_RUNNERS = 4 + gammas.size();  // RH, GY, StaticZombie, GatingOnly, + 8 Adaptive

    std::vector<std::string> names;
    std::vector<double> gamma_vals;
    names.push_back("RobinHoodHT");      gamma_vals.push_back(-1.0);
    names.push_back("GraveyardHT");      gamma_vals.push_back(-1.0);
    names.push_back("ZombieHT_Static");  gamma_vals.push_back(-1.0);
    names.push_back("GatingOnly_cp3");   gamma_vals.push_back(0.0);
    for (double g : gammas) {
        std::ostringstream oss;
        oss << "Adaptive_g" << std::fixed << std::setprecision(1) << g;
        names.push_back(oss.str());
        gamma_vals.push_back(g);
    }

    // [runner_idx][trial_idx]
    std::vector<std::vector<TrialResult>> all_results(NUM_RUNNERS, std::vector<TrialResult>(NUM_TRIALS));

    std::cout << "=== Exp 4: 3-Trial Lockstep Dynamic Workload + GatingOnly Ablation (N=2^19) ===\n";

    for (int trial = 0; trial < NUM_TRIALS; ++trial) {
        std::cout << "--- Running Trial " << (trial + 1) << "/" << NUM_TRIALS << " ---\n";
        std::vector<Runner> runners;
        runners.reserve(NUM_RUNNERS);
        {
            Runner r;
            r.name = "RobinHoodHT";
            r.ht = std::make_unique<RobinHoodHT>(N);
            runners.push_back(std::move(r));
        }
        {
            Runner r;
            r.name = "GraveyardHT";
            r.ht = std::make_unique<GraveyardHT>(N);
            r.is_graveyard = true;
            runners.push_back(std::move(r));
        }
        {
            Runner r;
            r.name = "ZombieHT_Static";
            r.ht = std::make_unique<ZombieHT>(N, 3.0, 1.0, 0.0);
            runners.push_back(std::move(r));
        }
        {
            Runner r;
            r.name = "GatingOnly_cp3";
            r.gamma_val = 0.0;
            r.ht = std::make_unique<AdaptiveZombieHT>(N, 0.8, false);
            r.is_adaptive = true;
            runners.push_back(std::move(r));
        }
        for (double g : gammas) {
            Runner r;
            std::ostringstream oss;
            oss << "Adaptive_g" << std::fixed << std::setprecision(1) << g;
            r.name = oss.str();
            r.gamma_val = g;
            r.ht = std::make_unique<AdaptiveZombieHT>(N, g, true);
            r.is_adaptive = true;
            runners.push_back(std::move(r));
        }

        for (size_t i = 0; i < NUM_RUNNERS; ++i) {
            all_results[i][trial].cycle_mops.resize(TOTAL_CYCLES, 0.0);
            all_results[i][trial].cycle_cp.resize(TOTAL_CYCLES, 0.0);
        }

        FastRng rng(4001 + static_cast<uint64_t>(trial) * 1009ULL);
        std::vector<uint64_t> present;
        present.reserve(N);
        uint64_t next_key = 1;

        uint32_t init_target = static_cast<uint32_t>(std::round(N * phases[0].target_lf));
        while (present.size() < init_target) {
            uint64_t k = next_key++;
            for (auto& r : runners) r.ht->insert(k);
            present.push_back(k);
        }
        for (auto& r : runners) {
            if (r.is_graveyard) static_cast<GraveyardHT*>(r.ht.get())->force_graveyard_rebuild();
        }

        int global_cycle = 0;
        for (size_t p_idx = 0; p_idx < phases.size(); ++p_idx) {
            const auto& ph = phases[p_idx];
            uint32_t target = static_cast<uint32_t>(std::round(N * ph.target_lf));

            while (present.size() < target) {
                uint64_t k = next_key++;
                for (auto& r : runners) r.ht->insert(k);
                present.push_back(k);
            }
            while (present.size() > target) {
                size_t idx = rng.uniform(present.size());
                uint64_t dk = present[idx];
                for (auto& r : runners) r.ht->erase(dk);
                present[idx] = present.back();
                present.pop_back();
            }
            for (auto& r : runners) {
                if (r.is_graveyard) static_cast<GraveyardHT*>(r.ht.get())->force_graveyard_rebuild();
                if (r.ht->size() != target) {
                    std::cerr << "ERROR: phase transition size mismatch in " << r.name << "\n";
                    return 1;
                }
                r.ht->reset_counters();
            }

            uint32_t updates = static_cast<uint32_t>(std::round(OPS_PER_CYCLE * ph.write_ratio / 2.0));
            uint32_t lookups = OPS_PER_CYCLE - 2 * updates;
            std::vector<uint64_t> del_keys(updates);
            std::vector<uint64_t> ins_keys(updates);
            std::vector<uint64_t> lkp_keys(lookups);
            std::vector<uint8_t> schedule(updates + lookups);

            for (int c = 0; c < ph.cycles; ++c) {
                size_t avail = present.size();
                for (uint32_t i = 0; i < updates; ++i) {
                    size_t idx = rng.uniform(avail);
                    del_keys[i] = present[idx];
                    uint64_t nk = next_key++;
                    ins_keys[i] = nk;
                    present[idx] = present[avail - 1];
                    present[avail - 1] = nk;
                    --avail;
                }
                for (uint32_t i = 0; i < lookups; ++i) {
                    lkp_keys[i] = present[rng.uniform(avail)];
                }

                std::fill(schedule.begin(), schedule.begin() + updates, OP_UPDATE);
                std::fill(schedule.begin() + updates, schedule.end(), OP_LOOKUP);
                for (size_t i = schedule.size() - 1; i > 0; --i) {
                    size_t j = rng.uniform(i + 1);
                    std::swap(schedule[i], schedule[j]);
                }

                for (size_t step = 0; step < NUM_RUNNERS; ++step) {
                    size_t ridx = (step + global_cycle + trial) % NUM_RUNNERS;
                    auto& r = runners[ridx];
                    OrderedLPBase* ht = r.ht.get();
                    AdaptiveZombieHT* aht = r.is_adaptive ? static_cast<AdaptiveZombieHT*>(ht) : nullptr;

                    uint32_t u_ptr = 0;
                    uint32_t l_ptr = 0;
                    uint32_t ins_in_batch = 0;
                    uint64_t ins_batch_ns = 0;
                    double cp_acc = 0.0;
                    uint32_t cp_cnt = 0;

                    uint64_t t0 = now_ns();
                    for (uint8_t op : schedule) {
                        if (op == OP_UPDATE) {
                            r.dummy_sink += ht->erase(del_keys[u_ptr]);
                            uint64_t b0 = now_ns();
                            r.dummy_sink += ht->insert(ins_keys[u_ptr]);
                            uint64_t b1 = now_ns();
                            ins_batch_ns += (b1 - b0);
                            ++ins_in_batch;
                            if (ins_in_batch == BATCH) {
                                r.ins_lat_us.push_back(ins_batch_ns / 1000.0);
                                ins_batch_ns = 0;
                                ins_in_batch = 0;
                            }
                            if (aht) {
                                cp_acc += aht->is_zombie_active() ? aht->current_cp() : 0.0;
                                ++cp_cnt;
                            }
                            ++u_ptr;
                        } else {
                            if (aht) {
                                r.dummy_sink += aht->lookup_tracked(lkp_keys[l_ptr++]);
                            } else {
                                r.dummy_sink += ht->lookup(lkp_keys[l_ptr++]);
                            }
                        }
                    }
                    uint64_t t1 = now_ns();

                    if (ht->size() != target) {
                        std::cerr << "ERROR: load drift in " << r.name << "\n";
                        return 1;
                    }

                    double dt_s = (t1 - t0) / 1e9;
                    uint32_t cyc_ops = 2 * updates + lookups;
                    double mops = (cyc_ops / 1e6) / dt_s;
                    r.phase_time_s[p_idx] += dt_s;
                    r.phase_ops[p_idx] += cyc_ops;
                    r.total_time_s += dt_s;
                    r.total_ops += cyc_ops;

                    double mean_cp = (cp_cnt > 0) ? (cp_acc / cp_cnt) : 0.0;
                    r.phase_cp_sum[p_idx] += cp_acc;
                    r.phase_cp_cnt[p_idx] += cp_cnt;

                    all_results[ridx][trial].cycle_mops[global_cycle] = mops;
                    all_results[ridx][trial].cycle_cp[global_cycle] = mean_cp;
                }
                ++global_cycle;
            }
            // Record exact per-phase internal algorithmic counters for CSV reproducibility
            for (size_t i = 0; i < NUM_RUNNERS; ++i) {
                auto& ht = *runners[i].ht;
                const auto& st = ht.counters();
                auto [mpsl, max_psl] = ht.psl_stats();
                (void)max_psl;
                auto& tr = all_results[i][trial];
                tr.p_lkp_probes[p_idx] = st.lookups ? double(st.lookup_probes) / st.lookups : 0.0;
                tr.p_ins_shifts[p_idx] = st.inserts ? double(st.insert_shifts) / st.inserts : 0.0;
                tr.p_reb_work[p_idx] = st.inserts ? double(st.rebuild_work) / st.inserts : 0.0;
                tr.p_mean_psl[p_idx] = mpsl;
                tr.p_tombs[p_idx] = static_cast<double>(ht.tombstone_count());
            }
        }

        for (size_t i = 0; i < NUM_RUNNERS; ++i) {
            auto& r = runners[i];
            auto& tr = all_results[i][trial];
            auto s_ins = compute_latency_stats(r.ins_lat_us);
            tr.overall_mops = (r.total_ops / 1e6) / r.total_time_s;
            for (int p = 0; p < 4; ++p) tr.pm[p] = (r.phase_ops[p] / 1e6) / r.phase_time_s[p];
            tr.cp2 = r.phase_cp_cnt[1] ? r.phase_cp_sum[1] / r.phase_cp_cnt[1] : 0.0;
            tr.cp3 = r.phase_cp_cnt[2] ? r.phase_cp_sum[2] / r.phase_cp_cnt[2] : 0.0;
            tr.ins_p50_us = s_ins.p50_us;
            tr.ins_p999_us = s_ins.p999_us;
            tr.ins_max_us = s_ins.max_us;
            tr.sink = r.dummy_sink;
        }
    }

    // Write averaged cycle CSV and summary CSV
    std::ofstream f_cycles("results/exp4_gamma_cycles.csv");
    f_cycles << "method,gamma,cycle,phase,throughput_mops,active_cp\n";
    for (int cyc = 0; cyc < TOTAL_CYCLES; ++cyc) {
        int ph_id = (cyc / 30) + 1;
        for (size_t i = 0; i < NUM_RUNNERS; ++i) {
            double m_sum = 0.0, cp_sum = 0.0;
            for (int t = 0; t < NUM_TRIALS; ++t) {
                m_sum += all_results[i][t].cycle_mops[cyc];
                cp_sum += all_results[i][t].cycle_cp[cyc];
            }
            f_cycles << names[i] << "," << std::fixed << std::setprecision(2) << gamma_vals[i] << ","
                     << cyc << "," << ph_id << "," << std::setprecision(4) << (m_sum / NUM_TRIALS) << ","
                     << std::setprecision(2) << (cp_sum / NUM_TRIALS) << "\n";
        }
    }

    std::ofstream f_summary("results/exp4_gamma_sweep.csv");
    f_summary << "method,gamma,overall_mops,overall_min,overall_max,p1_mops,p2_mops,p3_mops,p4_mops,ins_p50_us,ins_p999_us,ins_max_us\n";

    std::cout << "\n=== 3-Trial Averaged Summary ===\n";
    for (size_t i = 0; i < NUM_RUNNERS; ++i) {
        double ov = 0, ov_min = 1e9, ov_max = 0;
        double pm[4] = {0, 0, 0, 0};
        double cp2 = 0, cp3 = 0, p50 = 0, p999 = 0, mx = 0;
        uint64_t sink = 0;
        for (int t = 0; t < NUM_TRIALS; ++t) {
            const auto& tr = all_results[i][t];
            ov += tr.overall_mops;
            ov_min = std::min(ov_min, tr.overall_mops);
            ov_max = std::max(ov_max, tr.overall_mops);
            for (int p = 0; p < 4; ++p) pm[p] += tr.pm[p];
            cp2 += tr.cp2;
            cp3 += tr.cp3;
            p50 += tr.ins_p50_us;
            p999 += tr.ins_p999_us;
            mx = std::max(mx, tr.ins_max_us);
            sink ^= tr.sink;
        }
        ov /= NUM_TRIALS;
        for (int p = 0; p < 4; ++p) pm[p] /= NUM_TRIALS;
        cp2 /= NUM_TRIALS;
        cp3 /= NUM_TRIALS;
        p50 /= NUM_TRIALS;
        p999 /= NUM_TRIALS;

        f_summary << names[i] << "," << std::fixed << std::setprecision(2) << gamma_vals[i] << ","
                  << std::setprecision(3) << ov << "," << ov_min << "," << ov_max << ","
                  << pm[0] << "," << pm[1] << "," << pm[2] << "," << pm[3] << ","
                  << p50 << "," << p999 << "," << mx << "\n";

        std::cout << "  " << std::setw(16) << names[i]
                  << " | overall=" << std::fixed << std::setprecision(2) << std::setw(5) << ov
                  << " [" << std::setw(4) << ov_min << "-" << std::setw(4) << ov_max << "]"
                  << " | P1=" << std::setw(5) << pm[0]
                  << " P2=" << std::setw(5) << pm[1]
                  << " P3=" << std::setw(4) << pm[2]
                  << " P4=" << std::setw(5) << pm[3]
                  << " | cp=" << std::setprecision(1) << cp2 << "/" << cp3
                  << " | Max=" << std::setw(7) << std::setprecision(1) << mx << " us"
                  << " (s=" << (sink & 1) << ")\n";
    }

    // Write per-phase internal algorithmic metrics CSV (zero hardcoded plotting!)
    std::ofstream f_ablation("results/exp4_ablation_metrics.csv");
    f_ablation << "method,gamma,phase,throughput_mops,lkp_probes,ins_shifts,reb_work_per_ins,mean_psl,tombstones\n";
    for (size_t i = 0; i < NUM_RUNNERS; ++i) {
        for (int p = 0; p < 4; ++p) {
            double tp = 0, lp = 0, sh = 0, rb = 0, psl = 0, tb = 0;
            for (int t = 0; t < NUM_TRIALS; ++t) {
                const auto& tr = all_results[i][t];
                tp += tr.pm[p];
                lp += tr.p_lkp_probes[p];
                sh += tr.p_ins_shifts[p];
                rb += tr.p_reb_work[p];
                psl += tr.p_mean_psl[p];
                tb += tr.p_tombs[p];
            }
            f_ablation << names[i] << "," << std::fixed << std::setprecision(2) << gamma_vals[i] << ","
                       << (p + 1) << "," << std::setprecision(3) << (tp / NUM_TRIALS) << ","
                       << (lp / NUM_TRIALS) << "," << (sh / NUM_TRIALS) << ","
                       << (rb / NUM_TRIALS) << "," << (psl / NUM_TRIALS) << ","
                       << std::setprecision(1) << (tb / NUM_TRIALS) << "\n";
        }
    }

    std::cout << "Done! Wrote 3-trial averaged exp4_gamma_sweep.csv, exp4_gamma_cycles.csv & exp4_ablation_metrics.csv\n";
    return 0;
}
