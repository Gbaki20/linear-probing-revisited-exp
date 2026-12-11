#include "hash_tables.hpp"

#include <iostream>
#include <unordered_set>
#include <vector>

using namespace lp_exp;

template <typename HT>
void fuzz_test(const std::string& name, HT& ht, uint32_t target_load_items,
               uint32_t num_ops, uint64_t seed) {
    FastRng rng(seed);
    std::unordered_set<uint64_t> ref;
    std::vector<uint64_t> present;
    present.reserve(target_load_items + 100);

    uint64_t next_key = 1;
    // Fill to target load
    while (ref.size() < target_load_items) {
        uint64_t k = next_key++;
        bool r1 = ht.insert(k);
        bool r2 = ref.insert(k).second;
        if (r1 != r2) {
            std::cerr << "[FAIL] " << name << " fill insert mismatch!\n";
            std::exit(1);
        }
        present.push_back(k);
    }
    if (!ht.verify_invariants()) {
        std::cerr << "[FAIL] " << name << " invariant broken after fill!\n";
        std::exit(1);
    }

    // Hovering + random lookup/insert/delete + duplicate tests
    for (uint32_t op = 0; op < num_ops; ++op) {
        uint32_t action = static_cast<uint32_t>(rng.uniform(100));
        if (action < 35 && !present.empty()) {
            // Delete an existing key
            size_t idx = rng.uniform(present.size());
            uint64_t k = present[idx];
            present[idx] = present.back();
            present.pop_back();
            bool r1 = ht.erase(k);
            bool r2 = (ref.erase(k) > 0);
            if (r1 != r2) {
                std::cerr << "[FAIL] " << name << " erase mismatch at op " << op << "\n";
                std::exit(1);
            }
        } else if (action < 70 && ref.size() < ht.capacity() - 4) {
            // Insert a new key (or occasional duplicate)
            uint64_t k = (rng.uniform(10) == 0 && !present.empty())
                             ? present[rng.uniform(present.size())]
                             : next_key++;
            bool r1 = ht.insert(k);
            bool r2 = ref.insert(k).second;
            if (r1 != r2) {
                std::cerr << "[FAIL] " << name << " insert mismatch at op " << op << "\n";
                std::exit(1);
            }
            if (r2) present.push_back(k);
        } else if (action < 85 && !present.empty()) {
            // Positive lookup
            uint64_t k = present[rng.uniform(present.size())];
            if (!ht.lookup(k)) {
                std::cerr << "[FAIL] " << name << " positive lookup failed at op " << op << "\n";
                std::exit(1);
            }
        } else {
            // Negative lookup
            uint64_t k = next_key + 1000000 + rng.uniform(100000);
            if (ht.lookup(k, true)) {
                std::cerr << "[FAIL] " << name << " negative lookup false positive at op " << op
                          << "\n";
                std::exit(1);
            }
        }

        if ((op & 1023) == 0) {
            if (!ht.verify_invariants()) {
                std::cerr << "[FAIL] " << name << " invariant broken at op " << op << "\n";
                std::exit(1);
            }
        }
    }

    // Final exhaustive verification: every key in ref must be found
    if (!ht.verify_invariants()) {
        std::cerr << "[FAIL] " << name << " final invariant check failed!\n";
        std::exit(1);
    }
    if (ht.size() != ref.size()) {
        std::cerr << "[FAIL] " << name << " size mismatch: " << ht.size() << " vs " << ref.size()
                  << "\n";
        std::exit(1);
    }
    for (uint64_t k : ref) {
        if (!ht.lookup(k)) {
            std::cerr << "[FAIL] " << name << " missing key " << k << " in final check!\n";
            std::exit(1);
        }
    }
    std::cout << "[PASS] " << name << " (" << num_ops << " ops, final size=" << ht.size()
              << ", rebuilds=" << ht.counters().rebuild_count << ")\n";
}

int main() {
    constexpr uint32_t N = 2048;
    constexpr uint32_t TARGET = 1945;  // ~95% load
    constexpr uint32_t OPS = 100000;

    {
        RobinHoodHT ht(N);
        fuzz_test("RobinHoodHT (95% load)", ht, TARGET, OPS, 101);
    }
    {
        TombstoneOrderedHT ht(N, 50);  // Small R = n/(2x)
        fuzz_test("TombstoneOrderedHT (small R=50)", ht, TARGET, OPS, 102);
    }
    {
        TombstoneOrderedHT ht(N, 400);  // Large R
        fuzz_test("TombstoneOrderedHT (large R=400)", ht, TARGET, OPS, 103);
    }
    {
        TombstoneOrderedHT ht(N, 0);  // No rebuild
        fuzz_test("TombstoneOrderedHT (no rebuild)", ht, TARGET, 40000, 104);
    }
    {
        GraveyardHT ht(N, 0.0);
        fuzz_test("GraveyardHT (95% load)", ht, TARGET, OPS, 105);
    }
    {
        ZombieHT ht(N, 3.0, 1.0, 0.75);
        fuzz_test("ZombieHT (cp=3, cb=1, 95% load)", ht, TARGET, OPS, 106);
    }
    {
        ZombieHT ht(N, 3.0, 6.0, 0.75);
        fuzz_test("ZombieHT (cp=3, cb=6, 95% load)", ht, TARGET, OPS, 107);
    }

    // Also test tiny table wrap-around stress (N=64, 93.75% load)
    {
        ZombieHT ht(64, 2.0, 2.0, 0.50);
        fuzz_test("ZombieHT tiny wrap stress (N=64)", ht, 60, 50000, 108);
    }
    {
        BitmaskZombieHT ht(N, 3.0, 1.0, 0.75);
        fuzz_test("BitmaskZombieHT (N=2048, 95% load)", ht, TARGET, OPS, 109);
        if (!ht.verify_bitmask()) {
            std::cerr << "[FAIL] BitmaskZombieHT bitmask desync!\n";
            return 1;
        }
    }
    {
        AdaptiveZombieHT ht(N, 0.8, true);
        fuzz_test("AdaptiveZombieHT (N=2048, 95% load)", ht, TARGET, OPS, 110);
    }
    {
        // High-load -> Low-load transition test: verify invariants AND strictly 0 residual tombstones
        AdaptiveZombieHT ht(N, 0.8, true);
        std::vector<uint64_t> keys;
        for (uint64_t k = 1; k <= TARGET; ++k) {
            ht.insert(k);
            keys.push_back(k);
        }
        // Churn at 95% to ensure zombie mode is active with tombstones
        FastRng rng(2026);
        uint64_t nk = TARGET + 1;
        for (int i = 0; i < 12000; ++i) {
            size_t idx = rng.uniform(keys.size());
            ht.erase(keys[idx]);
            ht.insert(nk);
            keys[idx] = nk++;
        }
        // Drop to 70% load
        uint32_t low_target = static_cast<uint32_t>(N * 0.70);
        while (keys.size() > low_target) {
            ht.erase(keys.back());
            keys.pop_back();
        }
        // Run low-load reads + updates until cleanup finishes
        for (int i = 0; i < 20000; ++i) {
            if (i % 20 == 0) {
                size_t idx = rng.uniform(keys.size());
                ht.erase(keys[idx]);
                ht.insert(nk);
                keys[idx] = nk++;
            } else {
                if (!ht.lookup_tracked(keys[rng.uniform(keys.size())])) {
                    std::cerr << "[FAIL] AdaptiveZombieHT transition missing live key!\n";
                    return 1;
                }
            }
        }
        if (!ht.verify_invariants() || ht.tombstone_count() != 0) {
            std::cerr << "[FAIL] AdaptiveZombieHT transition invariant or residual tombstones="
                      << ht.tombstone_count() << "!\n";
            return 1;
        }
        std::cout << "[PASS] AdaptiveZombieHT (95%->70% cleanup, tombstones=0 verified)\n";
    }

    std::cout << "All correctness tests PASSED!\n";
    return 0;
}
