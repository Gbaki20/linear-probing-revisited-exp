#pragma once

#include "hash_common.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace lp_exp {

enum SlotState : uint8_t {
    EMPTY = 0,
    OCCUPIED = 1,
    TOMBSTONE = 2,
};

// Uniform 16-byte slot layout shared across all ordered linear probing variants
// for apples-to-apples memory and cache comparison.
#ifdef LP_SLOT_64B
struct alignas(64) Slot {
    uint64_t key = 0;
    uint32_t psl = 0;
    uint8_t state = EMPTY;
    uint8_t pad[3] = {0, 0, 0};
    uint64_t payload[6] = {0, 0, 0, 0, 0, 0};
};
static_assert(sizeof(Slot) == 64, "Slot must be 64 bytes when LP_SLOT_64B is set");
#else
struct alignas(16) Slot {
    uint64_t key = 0;
    uint32_t psl = 0;  // Exact clockwise probe sequence length from home hash
    uint8_t state = EMPTY;
    uint8_t pad[3] = {0, 0, 0};
};
static_assert(sizeof(Slot) == 16, "Slot must be 16 bytes");
#endif

// ============================================================================
// Base class for Ordered Linear Probing (Robin Hood) hash tables
// ============================================================================
class OrderedLPBase {
   public:
    explicit OrderedLPBase(uint32_t capacity_pow2)
        : n_(capacity_pow2), mask_(capacity_pow2 - 1), slots_(capacity_pow2) {
        if (capacity_pow2 == 0 || (capacity_pow2 & (capacity_pow2 - 1)) != 0) {
            throw std::invalid_argument("Capacity must be a power of 2");
        }
    }

    virtual ~OrderedLPBase() = default;

    uint32_t capacity() const noexcept { return n_; }
    uint32_t size() const noexcept { return count_; }
    double load_factor() const noexcept { return static_cast<double>(count_) / n_; }
    double current_x() const noexcept {
        uint32_t free_slots = (count_ < n_) ? (n_ - count_) : 1;
        return static_cast<double>(n_) / static_cast<double>(free_slots);
    }

    ProbeCounters& counters() noexcept { return stats_; }
    const ProbeCounters& counters() const noexcept { return stats_; }
    void reset_counters() noexcept { stats_.reset(); }

    inline uint32_t hash_key(uint64_t key) const noexcept {
        return static_cast<uint32_t>(splitmix64(key)) & mask_;
    }

    // Lookup returns true iff key is present.
    bool lookup(uint64_t key, bool count_as_negative_query = false) noexcept {
        uint32_t h = hash_key(key);
        uint32_t pos = h;
        uint32_t d = 0;
        uint64_t probes = 0;

        while (d < n_) {
            ++probes;
            const Slot& s = slots_[pos];
            if (s.state == EMPTY || s.psl < d) {
                if (count_as_negative_query) {
                    stats_.neg_lookups++;
                    stats_.neg_lookup_probes += probes;
                } else {
                    stats_.lookups++;
                    stats_.lookup_probes += probes;
                }
                return false;
            }
            if (s.state == OCCUPIED && s.psl == d && s.key == key) {
                stats_.lookups++;
                stats_.lookup_probes += probes;
                return true;
            }
            pos = (pos + 1) & mask_;
            ++d;
        }
        if (count_as_negative_query) {
            stats_.neg_lookups++;
            stats_.neg_lookup_probes += probes;
        } else {
            stats_.lookups++;
            stats_.lookup_probes += probes;
        }
        return false;
    }

    virtual bool insert(uint64_t key) = 0;
    virtual bool erase(uint64_t key) = 0;

    // Diagnostics: max/mean PSL of currently occupied items
    std::pair<double, uint32_t> psl_stats() const noexcept {
        uint64_t sum = 0;
        uint32_t mx = 0;
        uint32_t cnt = 0;
        for (const auto& s : slots_) {
            if (s.state == OCCUPIED) {
                sum += s.psl;
                if (s.psl > mx) mx = s.psl;
                ++cnt;
            }
        }
        return {cnt ? static_cast<double>(sum) / cnt : 0.0, mx};
    }

    uint32_t tombstone_count() const noexcept {
        uint32_t c = 0;
        for (const auto& s : slots_) {
            if (s.state == TOMBSTONE) ++c;
        }
        return c;
    }

    // Strict invariant checker for unit tests
    bool verify_invariants() const {
        uint32_t occ = 0;
        for (uint32_t i = 0; i < n_; ++i) {
            const Slot& s = slots_[i];
            if (s.state == OCCUPIED) {
                ++occ;
                uint32_t h = hash_key(s.key);
                if (((h + s.psl) & mask_) != i) return false;
            }
            if (s.state != EMPTY) {
                uint32_t next = (i + 1) & mask_;
                if (slots_[next].state != EMPTY) {
                    // Next slot's home must be cyclically >= current slot's home
                    // <=> next.psl <= cur.psl + 1
                    if (slots_[next].psl > s.psl + 1) return false;
                }
            }
        }
        return occ == count_;
    }

   protected:
    // Core ordered LP insertion (consumes first tombstone or empty slot encountered
    // at or after the insertion point). Returns true if inserted, false if duplicate.
    bool insert_ordered_core(uint64_t key) noexcept {
        uint32_t h = hash_key(key);
        uint32_t pos = h;
        uint32_t d = 0;
        uint64_t probes = 0;
        uint64_t shifts = 0;
        int64_t reuse_tomb_pos = -1;
        uint32_t reuse_tomb_d = 0;

        // Phase 1: scan until insertion point (and check duplicates in same hash run)
        while (d < n_) {
            ++probes;
            const Slot& s = slots_[pos];
            if (s.state == EMPTY) {
                if (reuse_tomb_pos != -1) {
                    slots_[reuse_tomb_pos] = Slot{key, reuse_tomb_d, OCCUPIED, {0, 0, 0}};
                } else {
                    slots_[pos] = Slot{key, d, OCCUPIED, {0, 0, 0}};
                }
                ++count_;
                stats_.inserts++;
                stats_.insert_probes += probes;
                return true;
            }
            if (s.psl < d) {
                // Found insertion point before an element/tombstone with cyclically larger hash
                break;
            }
            if (s.psl == d) {
                if (s.state == OCCUPIED && s.key == key) {
                    stats_.inserts++;
                    stats_.insert_probes += probes;
                    return false;  // Duplicate
                }
                if (s.state == TOMBSTONE && reuse_tomb_pos == -1) {
                    reuse_tomb_pos = pos;
                    reuse_tomb_d = d;
                }
            }
            pos = (pos + 1) & mask_;
            ++d;
        }

        // If we found a tombstone with exact same hash h, overwrite it directly (0 shifts!)
        if (reuse_tomb_pos != -1) {
            slots_[reuse_tomb_pos] = Slot{key, reuse_tomb_d, OCCUPIED, {0, 0, 0}};
            ++count_;
            stats_.inserts++;
            stats_.insert_probes += probes;
            return true;
        }

        // Phase 2: insert at pos and shift right until hitting a TOMBSTONE or EMPTY slot
        Slot carry{key, d, OCCUPIED, {0, 0, 0}};
        while (true) {
            Slot& cur = slots_[pos];
            if (cur.state == EMPTY || cur.state == TOMBSTONE) {
                cur = carry;
                ++count_;
                stats_.inserts++;
                stats_.insert_probes += probes + shifts;
                stats_.insert_shifts += shifts;
                return true;
            }
            std::swap(carry, cur);
            carry.psl++;
            pos = (pos + 1) & mask_;
            ++shifts;
            assert(shifts <= n_);
        }
    }

    // Immediate backward-shift compaction deletion (preserves ordered LP invariants
    // even if tombstones exist in the run, and creates zero new tombstones)
    bool erase_compact_core(uint64_t key) noexcept {
        uint32_t h = hash_key(key);
        uint32_t pos = h;
        uint32_t d = 0;
        uint64_t probes = 0;

        while (d < n_) {
            ++probes;
            const Slot& s = slots_[pos];
            if (s.state == EMPTY || s.psl < d) {
                stats_.deletes++;
                stats_.delete_probes += probes;
                return false;
            }
            if (s.state == OCCUPIED && s.psl == d && s.key == key) {
                uint32_t cur = pos;
                uint32_t next = (cur + 1) & mask_;
                while (slots_[next].state != EMPTY && slots_[next].psl > 0) {
                    slots_[cur] = slots_[next];
                    slots_[cur].psl--;
                    cur = next;
                    next = (next + 1) & mask_;
                    ++probes;
                }
                slots_[cur] = Slot{};
                --count_;
                stats_.deletes++;
                stats_.delete_probes += probes;
                return true;
            }
            pos = (pos + 1) & mask_;
            ++d;
        }
        stats_.deletes++;
        stats_.delete_probes += probes;
        return false;
    }

    // Standard tombstone deletion
    bool erase_tombstone_core(uint64_t key) noexcept {
        uint32_t h = hash_key(key);
        uint32_t pos = h;
        uint32_t d = 0;
        uint64_t probes = 0;

        while (d < n_) {
            ++probes;
            Slot& s = slots_[pos];
            if (s.state == EMPTY || s.psl < d) {
                stats_.deletes++;
                stats_.delete_probes += probes;
                return false;
            }
            if (s.state == OCCUPIED && s.psl == d && s.key == key) {
                s.state = TOMBSTONE;
                s.key = 0;
                --count_;
                stats_.deletes++;
                stats_.delete_probes += probes;
                return true;
            }
            pos = (pos + 1) & mask_;
            ++d;
        }
        stats_.deletes++;
        stats_.delete_probes += probes;
        return false;
    }

    // O(n) purely sequential, allocation-free global rebuild (exploits the fact
    // that live keys in an ordered LP table are already sorted in cyclic hash order).
    void global_rebuild(bool add_primitive_tombstones, uint32_t prim_step = 0) {
        stats_.rebuild_count++;
        stats_.rebuild_work += n_;

        rebuild_live_.clear();
        if (rebuild_live_.capacity() < count_) rebuild_live_.reserve(n_);

        // Find any empty slot (cluster break) so cyclic scan has at most 1 wrap point
        uint32_t empty_pos = 0;
        while (empty_pos < n_ && slots_[empty_pos].state != EMPTY) ++empty_pos;
        uint32_t scan_start = (empty_pos < n_) ? ((empty_pos + 1) & mask_) : 0;

        // 1. Sequential scan: extract live (key, home) in cyclic sorted order
        uint32_t wrap_idx = 0;
        bool has_prev = false;
        uint32_t prev_h = 0;
        for (uint32_t i = 0; i < n_; ++i) {
            uint32_t pos = (scan_start + i) & mask_;
            const Slot& s = slots_[pos];
            if (s.state == OCCUPIED) {
                uint32_t h = (pos - s.psl) & mask_;
                if (has_prev && h < prev_h) {
                    wrap_idx = static_cast<uint32_t>(rebuild_live_.size());
                }
                rebuild_live_.emplace_back(s.key, h);
                prev_h = h;
                has_prev = true;
            }
        }

        // 2. Sequentially merge sorted live keys (starting at wrap_idx) with primitive tombstones
        uint32_t m = static_cast<uint32_t>(rebuild_live_.size());
        uint32_t n_prim = (add_primitive_tombstones && prim_step > 0)
                              ? ((n_ + prim_step - 1) / prim_step)
                              : 0;
        rebuild_merged_.clear();
        if (rebuild_merged_.capacity() < m + n_prim) rebuild_merged_.reserve(n_);

        uint32_t li = 0;
        uint32_t next_prim = (n_prim > 0) ? 0 : n_;
        while (li < m || next_prim < n_) {
            uint32_t live_h = (li < m) ? rebuild_live_[(wrap_idx + li) % m].second : n_;
            if (next_prim <= live_h) {
                rebuild_merged_.push_back(Slot{0, next_prim, TOMBSTONE, {0, 0, 0}});
                next_prim += prim_step;
            } else {
                const auto& kv = rebuild_live_[(wrap_idx + li) % m];
                rebuild_merged_.push_back(Slot{kv.first, kv.second, OCCUPIED, {0, 0, 0}});
                ++li;
            }
        }

        // 3. Find safe circular starting slot via sequential min-prefix-sum of (cnt[h] - 1)
        uint32_t total = static_cast<uint32_t>(rebuild_merged_.size());
        assert(total < n_);
        int64_t bal = 0;
        int64_t min_bal = 1;
        uint32_t min_idx = n_ - 1;
        uint32_t ptr = 0;
        for (uint32_t h = 0; h < n_; ++h) {
            uint32_t cnt = 0;
            while (ptr < total && rebuild_merged_[ptr].psl == h) {
                ++cnt;
                ++ptr;
            }
            bal += static_cast<int64_t>(cnt) - 1;
            if (bal < min_bal) {
                min_bal = bal;
                min_idx = h;
            }
        }
        uint32_t start = (min_idx + 1) & mask_;

        // Find first item in rebuild_merged_ with home >= start (binary search O(log n))
        uint32_t start_item = static_cast<uint32_t>(
            std::lower_bound(rebuild_merged_.begin(), rebuild_merged_.end(), start,
                             [](const Slot& s, uint32_t val) { return s.psl < val; }) -
            rebuild_merged_.begin());

        // 4. Single-pass sequential placement with zero shifting
        std::fill(slots_.begin(), slots_.end(), Slot{});
        uint32_t cur_off = 0;
        for (uint32_t k = 0; k < total; ++k) {
            uint32_t idx = start_item + k;
            if (idx >= total) idx -= total;
            Slot item = rebuild_merged_[idx];
            uint32_t off = (item.psl - start) & mask_;
            if (cur_off < off) cur_off = off;
            uint32_t phys = (start + cur_off) & mask_;
            item.psl = cur_off - off;
            slots_[phys] = item;
            ++cur_off;
        }
    }

    uint32_t n_;
    uint32_t mask_;
    uint32_t count_ = 0;
    std::vector<Slot> slots_;
    std::vector<std::pair<uint64_t, uint32_t>> rebuild_live_;
    std::vector<Slot> rebuild_merged_;
    ProbeCounters stats_;
};

// ============================================================================
// Baseline 0: RobinHoodHT (Ordered LP, NO tombstones — immediate compaction)
// ============================================================================
class RobinHoodHT : public OrderedLPBase {
   public:
    using OrderedLPBase::OrderedLPBase;

    bool insert(uint64_t key) override { return insert_ordered_core(key); }

    bool erase(uint64_t key) override { return erase_compact_core(key); }
};

// ============================================================================
// Method 1 & 2: TombstoneOrderedHT (Ordered LP + Tombstones + Rebuild Window R)
// Set R == 0 for "never rebuild" (TombstoneHT baseline).
// ============================================================================
class TombstoneOrderedHT : public OrderedLPBase {
   public:
    TombstoneOrderedHT(uint32_t capacity_pow2, uint32_t rebuild_window_R)
        : OrderedLPBase(capacity_pow2), R_(rebuild_window_R) {}

    void set_rebuild_window(uint32_t R) noexcept { R_ = R; }

    bool insert(uint64_t key) override {
        bool ok = insert_ordered_core(key);
        if (ok && R_ > 0) {
            ++inserts_since_rebuild_;
            if (inserts_since_rebuild_ >= R_) {
                global_rebuild(false);
                inserts_since_rebuild_ = 0;
            }
        }
        return ok;
    }

    bool erase(uint64_t key) override { return erase_tombstone_core(key); }

    void force_rebuild() {
        global_rebuild(false);
        inserts_since_rebuild_ = 0;
    }

   private:
    uint32_t R_;
    uint32_t inserts_since_rebuild_ = 0;
};

// ============================================================================
// Method 3: GraveyardHT (FOCS 2021, Section 8)
// After each rebuild at load factor 1 - 1/x:
//   - Injects n / (2x) evenly spaced primitive tombstones (spacing = 2x)
//   - Schedules next rebuild after n / (4x) update operations (insert or delete)
// ============================================================================
class GraveyardHT : public OrderedLPBase {
   public:
    explicit GraveyardHT(uint32_t capacity_pow2, double activate_load = 0.0)
        : OrderedLPBase(capacity_pow2), activate_load_(activate_load) {
        schedule_next_window();
    }

    bool insert(uint64_t key) override {
        bool ok = insert_ordered_core(key);
        if (ok) on_update();
        return ok;
    }

    bool erase(uint64_t key) override {
        bool ok = erase_tombstone_core(key);
        if (ok) on_update();
        return ok;
    }

    void force_graveyard_rebuild() {
        double x = current_x();
        uint32_t step = std::max<uint32_t>(2, static_cast<uint32_t>(std::round(2.0 * x)));
        global_rebuild(true, step);
        schedule_next_window();
    }

   private:
    void schedule_next_window() {
        double x = current_x();
        uint32_t win = std::max<uint32_t>(1, static_cast<uint32_t>(std::floor(n_ / (4.0 * x))));
        ops_until_rebuild_ = win;
    }

    void on_update() {
        if (load_factor() < activate_load_) return;
        if (ops_until_rebuild_ > 0) --ops_until_rebuild_;
        if (ops_until_rebuild_ == 0) {
            force_graveyard_rebuild();
        }
    }

    double activate_load_;
    uint32_t ops_until_rebuild_ = 0;
};

// ============================================================================
// Method 4: ZombieHT (SIGMOD 2025, Section 4 & 6.3 — Deamortized GraveyardHT)
// Rebuilds a local window of size cb * x after each insert (when load >= thresh),
// keeping 1 primitive tombstone every cp * x hashes and pushing excess tombstones
// to the start of the next rebuild window (Push Tombstones).
// ============================================================================
class ZombieHT : public OrderedLPBase {
   public:
    ZombieHT(uint32_t capacity_pow2, double cp = 3.0, double cb = 1.0,
             double activate_load = 0.80)
        : OrderedLPBase(capacity_pow2),
          cp_(cp),
          cb_(cb),
          activate_load_(activate_load) {}

    bool insert(uint64_t key) override {
        bool ok = insert_ordered_core(key);
        if (ok && load_factor() >= activate_load_) {
            rebuild_next_window();
        }
        return ok;
    }

    bool erase(uint64_t key) override { return erase_tombstone_core(key); }

    void rebuild_next_window() {
        rebuild_next_window_params(cp_, cb_, true);
    }

    void rebuild_next_window_params(double cp_val, double cb_val, bool place_prim) {
        double x = current_x();
        uint32_t win = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(cb_val * x)));
        uint32_t step = std::max<uint32_t>(2, static_cast<uint32_t>(std::round(cp_val * x)));

        uint32_t s = cursor_;
        uint32_t e = std::min<uint32_t>(n_, s + win);
        rebuild_interval(s, e, step, place_prim);
        cursor_ = (e == n_) ? 0 : e;
    }

   protected:
    void rebuild_interval(uint32_t s, uint32_t e, uint32_t cp_x, bool place_prim = true) {
        uint32_t len = e - s;
        stats_.rebuild_count++;

        // Step 1: find physical start of hash range [s, e)
        uint32_t d = 0;
        while (d < n_) {
            uint32_t pos = (s + d) & mask_;
            const Slot& sl = slots_[pos];
            if (sl.state == EMPTY || sl.psl <= d) break;
            ++d;
        }
        uint32_t phys_start_d = d;

        // Step 2: collect live keys whose home is in [s, e)
        live_buf_.clear();
        while (d < n_) {
            uint32_t pos = (s + d) & mask_;
            const Slot& sl = slots_[pos];
            if (sl.state == EMPTY) {
                if (d >= len) break;
                ++d;
                continue;
            }
            int64_t h_off = static_cast<int64_t>(d) - static_cast<int64_t>(sl.psl);
            if (h_off >= static_cast<int64_t>(len)) break;
            if (sl.state == OCCUPIED) {
                live_buf_.emplace_back(sl.key, static_cast<uint32_t>(h_off));
            }
            ++d;
        }
        uint32_t phys_end_d = d;
        stats_.rebuild_work += (phys_end_d - phys_start_d) + 1;

        // Step 3: merge live keys with optional primitive tombstones at h % cp_x == 0
        merged_buf_.clear();
        if (place_prim) {
            uint32_t first_prim = ((s + cp_x - 1) / cp_x) * cp_x;
            size_t li = 0;
            uint32_t next_prim = first_prim;
            while (li < live_buf_.size() || next_prim < e) {
                uint32_t prim_off = (next_prim < e) ? (next_prim - s) : UINT32_MAX;
                uint32_t live_off = (li < live_buf_.size()) ? live_buf_[li].second : UINT32_MAX;
                if (prim_off <= live_off) {
                    merged_buf_.push_back(Slot{0, prim_off, TOMBSTONE, {0, 0, 0}});
                    next_prim += cp_x;
                } else {
                    merged_buf_.push_back(Slot{live_buf_[li].first, live_off, OCCUPIED, {0, 0, 0}});
                    ++li;
                }
            }
        } else {
            for (const auto& kv : live_buf_) {
                merged_buf_.push_back(Slot{kv.first, kv.second, OCCUPIED, {0, 0, 0}});
            }
        }

        // Step 4: clear old physical span [phys_start_d, phys_end_d) and write back
        for (uint32_t q = phys_start_d; q < phys_end_d; ++q) {
            slots_[(s + q) & mask_] = Slot{};
        }

        overflow_buf_.clear();
        uint32_t cur_d = phys_start_d;
        for (const auto& item : merged_buf_) {
            uint32_t h_off = item.psl;  // temporarily stores h_off
            uint32_t target_d = std::max(cur_d, h_off);
            if (target_d < phys_end_d) {
                Slot placed = item;
                placed.psl = target_d - h_off;
                slots_[(s + target_d) & mask_] = placed;
                cur_d = target_d + 1;
            } else {
                overflow_buf_.push_back(item);
            }
        }

        // Case A: Shrunk — place pushing tombstones at home = e for leftover slots >= e
        // only if the cluster continues at phys_end_d
        if (overflow_buf_.empty()) {
            uint32_t end_pos = (s + phys_end_d) & mask_;
            bool cluster_continues =
                (slots_[end_pos].state != EMPTY && slots_[end_pos].psl > 0);
            if (cluster_continues) {
                uint32_t push_start = std::max(cur_d, len);
                for (uint32_t q = push_start; q < phys_end_d; ++q) {
                    slots_[(s + q) & mask_] = Slot{0, q - len, TOMBSTONE, {0, 0, 0}};
                }
            }
            return;
        }

        // Case B: Grew — shift overflow items (at most ceil(cb/cp) = O(1)) right from phys_end_d
        uint32_t insert_d = phys_end_d;
        for (const auto& item : overflow_buf_) {
            uint32_t h_off = item.psl;
            uint32_t start_d = std::max(insert_d, h_off);
            uint32_t pos = (s + start_d) & mask_;
            Slot carry = item;
            carry.psl = start_d - h_off;
            uint32_t shifts = 0;
            while (true) {
                Slot& cur = slots_[pos];
                if (cur.state == EMPTY || cur.state == TOMBSTONE) {
                    cur = carry;
                    break;
                }
                std::swap(carry, cur);
                carry.psl++;
                pos = (pos + 1) & mask_;
                ++shifts;
                assert(shifts <= n_);
            }
            stats_.rebuild_work += shifts;
            insert_d = start_d + 1;
        }
    }

    double cp_;
    double cb_;
    double activate_load_;
    uint32_t cursor_ = 0;
    std::vector<std::pair<uint64_t, uint32_t>> live_buf_;
    std::vector<Slot> merged_buf_;
    std::vector<Slot> overflow_buf_;
};

// ============================================================================
// Unordered Linear Probing HT (for Exp 2B: Ordered vs Unordered comparison)
// Uses identical 16-byte Slot layout. Supports optional artificial tombstones
// on rebuild to test whether Graveyard's trick works without ordered early-exit.
// ============================================================================
class UnorderedLPHT {
   public:
    UnorderedLPHT(uint32_t capacity_pow2, bool use_artificial_tombstones,
                  double activate_load = 0.0)
        : n_(capacity_pow2),
          mask_(capacity_pow2 - 1),
          use_artificial_(use_artificial_tombstones),
          activate_load_(activate_load),
          slots_(capacity_pow2) {
        schedule_next_window();
    }

    uint32_t capacity() const noexcept { return n_; }
    uint32_t size() const noexcept { return count_; }
    double load_factor() const noexcept { return static_cast<double>(count_) / n_; }
    double current_x() const noexcept {
        uint32_t free_slots = (count_ < n_) ? (n_ - count_) : 1;
        return static_cast<double>(n_) / static_cast<double>(free_slots);
    }
    ProbeCounters& counters() noexcept { return stats_; }
    const ProbeCounters& counters() const noexcept { return stats_; }
    void reset_counters() noexcept { stats_.reset(); }

    inline uint32_t hash_key(uint64_t key) const noexcept {
        return static_cast<uint32_t>(splitmix64(key)) & mask_;
    }

    bool lookup(uint64_t key, bool count_as_negative = false) noexcept {
        uint32_t pos = hash_key(key);
        uint64_t probes = 0;
        for (uint32_t d = 0; d < n_; ++d) {
            ++probes;
            const Slot& s = slots_[pos];
            if (s.state == EMPTY) {
                if (count_as_negative) {
                    stats_.neg_lookups++;
                    stats_.neg_lookup_probes += probes;
                } else {
                    stats_.lookups++;
                    stats_.lookup_probes += probes;
                }
                return false;
            }
            if (s.state == OCCUPIED && s.key == key) {
                stats_.lookups++;
                stats_.lookup_probes += probes;
                return true;
            }
            pos = (pos + 1) & mask_;
        }
        return false;
    }

    bool insert(uint64_t key) noexcept {
        uint32_t pos = hash_key(key);
        int64_t first_tomb = -1;
        uint64_t probes = 0;
        for (uint32_t d = 0; d < n_; ++d) {
            ++probes;
            Slot& s = slots_[pos];
            if (s.state == EMPTY) {
                uint32_t target = (first_tomb != -1) ? static_cast<uint32_t>(first_tomb) : pos;
                slots_[target] = Slot{key, 0, OCCUPIED, {0, 0, 0}};
                ++count_;
                stats_.inserts++;
                stats_.insert_probes += probes;
                on_update();
                return true;
            }
            if (s.state == OCCUPIED && s.key == key) {
                stats_.inserts++;
                stats_.insert_probes += probes;
                return false;
            }
            if (s.state == TOMBSTONE && first_tomb == -1) {
                first_tomb = pos;
            }
            pos = (pos + 1) & mask_;
        }
        if (first_tomb != -1) {
            slots_[first_tomb] = Slot{key, 0, OCCUPIED, {0, 0, 0}};
            ++count_;
            stats_.inserts++;
            stats_.insert_probes += probes;
            on_update();
            return true;
        }
        return false;
    }

    bool erase(uint64_t key) noexcept {
        uint32_t pos = hash_key(key);
        uint64_t probes = 0;
        for (uint32_t d = 0; d < n_; ++d) {
            ++probes;
            Slot& s = slots_[pos];
            if (s.state == EMPTY) {
                stats_.deletes++;
                stats_.delete_probes += probes;
                return false;
            }
            if (s.state == OCCUPIED && s.key == key) {
                s.state = TOMBSTONE;
                s.key = 0;
                --count_;
                stats_.deletes++;
                stats_.delete_probes += probes;
                on_update();
                return true;
            }
            pos = (pos + 1) & mask_;
        }
        return false;
    }

    void force_rebuild() {
        stats_.rebuild_count++;
        stats_.rebuild_work += n_;
        std::vector<uint64_t> live;
        live.reserve(count_);
        for (const auto& s : slots_) {
            if (s.state == OCCUPIED) live.push_back(s.key);
        }
        std::fill(slots_.begin(), slots_.end(), Slot{});

        // Insert live keys cleanly
        for (uint64_t k : live) {
            uint32_t pos = hash_key(k);
            while (slots_[pos].state != EMPTY) pos = (pos + 1) & mask_;
            slots_[pos] = Slot{k, 0, OCCUPIED, {0, 0, 0}};
        }

        // If artificial tombstones enabled, sprinkle n/(2x) evenly spaced tombstones
        if (use_artificial_) {
            double x = current_x();
            uint32_t step = std::max<uint32_t>(2, static_cast<uint32_t>(std::round(2.0 * x)));
            for (uint32_t h = 0; h < n_; h += step) {
                uint32_t pos = h;
                while (slots_[pos].state != EMPTY) pos = (pos + 1) & mask_;
                slots_[pos] = Slot{0, 0, TOMBSTONE, {0, 0, 0}};
            }
        }
        schedule_next_window();
    }

   private:
    void schedule_next_window() {
        double x = current_x();
        ops_until_rebuild_ =
            std::max<uint32_t>(1, static_cast<uint32_t>(std::floor(n_ / (4.0 * x))));
    }

    void on_update() {
        if (load_factor() < activate_load_) return;
        if (ops_until_rebuild_ > 0) --ops_until_rebuild_;
        if (ops_until_rebuild_ == 0) force_rebuild();
    }

    uint32_t n_;
    uint32_t mask_;
    bool use_artificial_;
    double activate_load_;
    uint32_t count_ = 0;
    uint32_t ops_until_rebuild_ = 0;
    std::vector<Slot> slots_;
    ProbeCounters stats_;
};

// ============================================================================
// Improvement 2: BitmaskZombieHT
// Adds a compact 1-bit-per-slot availability bitvector (1 = EMPTY or TOMBSTONE)
// to locate the next available slot in O(1) via __builtin_ctzll (64 slots/cycle),
// followed by a branchless backward shift.
// ============================================================================
class BitmaskZombieHT : public ZombieHT {
   public:
    BitmaskZombieHT(uint32_t capacity_pow2, double cp = 3.0, double cb = 1.0,
                    double activate_load = 0.80)
        : ZombieHT(capacity_pow2, cp, cb, activate_load),
          num_words_(capacity_pow2 >> 6),
          word_mask_(num_words_ - 1),
          avail_bits_(num_words_, ~0ULL) {
        if (capacity_pow2 < 64) {
            throw std::invalid_argument("BitmaskZombieHT requires capacity >= 64");
        }
    }

    bool insert(uint64_t key) override {
        bool ok = insert_bitmask_core(key);
        if (ok && load_factor() >= activate_load_) {
            rebuild_next_window_bitmask(cp_, cb_, true);
        }
        return ok;
    }

    bool erase(uint64_t key) override { return erase_bitmask_tombstone(key); }

    bool verify_bitmask() const {
        if (!verify_invariants()) return false;
        for (uint32_t i = 0; i < n_; ++i) {
            bool bit = (avail_bits_[i >> 6] >> (i & 63)) & 1ULL;
            bool expected = (slots_[i].state != OCCUPIED);
            if (bit != expected) return false;
        }
        return true;
    }

   protected:
    inline void set_avail(uint32_t pos) noexcept {
        avail_bits_[pos >> 6] |= (1ULL << (pos & 63));
    }
    inline void clear_avail(uint32_t pos) noexcept {
        avail_bits_[pos >> 6] &= ~(1ULL << (pos & 63));
    }
    inline void sync_avail(uint32_t pos) noexcept {
        if (slots_[pos].state != OCCUPIED)
            set_avail(pos);
        else
            clear_avail(pos);
    }

    inline uint32_t find_next_avail(uint32_t start) const noexcept {
        uint32_t w = start >> 6;
        uint32_t b = start & 63;
        uint64_t word = avail_bits_[w] & (~0ULL << b);
        if (word != 0) {
            return (w << 6) + static_cast<uint32_t>(__builtin_ctzll(word));
        }
        while (true) {
            w = (w + 1) & word_mask_;
            word = avail_bits_[w];
            if (word != 0) {
                return (w << 6) + static_cast<uint32_t>(__builtin_ctzll(word));
            }
        }
    }

    bool insert_bitmask_core(uint64_t key) noexcept {
        uint32_t h = hash_key(key);
        uint32_t pos = h;
        uint32_t d = 0;
        uint64_t probes = 0;
        int64_t reuse_tomb_pos = -1;
        uint32_t reuse_tomb_d = 0;

        while (d < n_) {
            ++probes;
            const Slot& s = slots_[pos];
            if (s.state == EMPTY) {
                uint32_t target = (reuse_tomb_pos != -1) ? static_cast<uint32_t>(reuse_tomb_pos) : pos;
                uint32_t td = (reuse_tomb_pos != -1) ? reuse_tomb_d : d;
                slots_[target] = Slot{key, td, OCCUPIED, {0, 0, 0}};
                clear_avail(target);
                ++count_;
                stats_.inserts++;
                stats_.insert_probes += probes;
                return true;
            }
            if (s.psl < d) break;
            if (s.psl == d) {
                if (s.state == OCCUPIED && s.key == key) {
                    stats_.inserts++;
                    stats_.insert_probes += probes;
                    return false;
                }
                if (s.state == TOMBSTONE && reuse_tomb_pos == -1) {
                    reuse_tomb_pos = pos;
                    reuse_tomb_d = d;
                }
            }
            pos = (pos + 1) & mask_;
            ++d;
        }

        if (reuse_tomb_pos != -1) {
            uint32_t target = static_cast<uint32_t>(reuse_tomb_pos);
            slots_[target] = Slot{key, reuse_tomb_d, OCCUPIED, {0, 0, 0}};
            clear_avail(target);
            ++count_;
            stats_.inserts++;
            stats_.insert_probes += probes;
            return true;
        }

        // Fast bitscan to locate next EMPTY or TOMBSTONE (64 slots per cycle)
        uint32_t t = find_next_avail(pos);
        uint32_t shifts = (t - pos) & mask_;

        if (t >= pos) {
            // Branchless contiguous backward shift (auto-vectorizable)
            for (uint32_t p = t; p > pos; --p) {
                slots_[p] = slots_[p - 1];
                slots_[p].psl++;
            }
        } else {
            // Wrap-around backward shift
            uint32_t p = t;
            while (p != pos) {
                uint32_t prev = (p - 1) & mask_;
                slots_[p] = slots_[prev];
                slots_[p].psl++;
                p = prev;
            }
        }

        slots_[pos] = Slot{key, d, OCCUPIED, {0, 0, 0}};
        clear_avail(t);
        ++count_;
        stats_.inserts++;
        stats_.insert_probes += probes + shifts;
        stats_.insert_shifts += shifts;
        return true;
    }

    bool erase_bitmask_tombstone(uint64_t key) noexcept {
        uint32_t h = hash_key(key);
        uint32_t pos = h;
        uint32_t d = 0;
        uint64_t probes = 0;
        while (d < n_) {
            ++probes;
            Slot& s = slots_[pos];
            if (s.state == EMPTY || s.psl < d) {
                stats_.deletes++;
                stats_.delete_probes += probes;
                return false;
            }
            if (s.state == OCCUPIED && s.psl == d && s.key == key) {
                s.state = TOMBSTONE;
                s.key = 0;
                set_avail(pos);
                --count_;
                stats_.deletes++;
                stats_.delete_probes += probes;
                return true;
            }
            pos = (pos + 1) & mask_;
            ++d;
        }
        return false;
    }

    bool erase_bitmask_compact(uint64_t key) noexcept {
        uint32_t h = hash_key(key);
        uint32_t pos = h;
        uint32_t d = 0;
        uint64_t probes = 0;
        while (d < n_) {
            ++probes;
            const Slot& s = slots_[pos];
            if (s.state == EMPTY || s.psl < d) {
                stats_.deletes++;
                stats_.delete_probes += probes;
                return false;
            }
            if (s.state == OCCUPIED && s.psl == d && s.key == key) {
                uint32_t cur = pos;
                uint32_t next = (cur + 1) & mask_;
                while (slots_[next].state != EMPTY && slots_[next].psl > 0) {
                    slots_[cur] = slots_[next];
                    slots_[cur].psl--;
                    sync_avail(cur);
                    cur = next;
                    next = (next + 1) & mask_;
                    ++probes;
                }
                slots_[cur] = Slot{};
                set_avail(cur);
                --count_;
                stats_.deletes++;
                stats_.delete_probes += probes;
                return true;
            }
            pos = (pos + 1) & mask_;
            ++d;
        }
        return false;
    }

    void rebuild_next_window_bitmask(double cp_val, double cb_val, bool inject_primitives) {
        double x = current_x();
        uint32_t win = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(cb_val * x)));
        uint32_t step = inject_primitives
                            ? std::max<uint32_t>(2, static_cast<uint32_t>(std::round(cp_val * x)))
                            : (n_ + 1);  // > n => inject zero primitive tombstones (cleanup only)

        uint32_t s = cursor_;
        uint32_t e = std::min<uint32_t>(n_, s + win);
        rebuild_interval_bitmask(s, e, step);
        cursor_ = (e == n_) ? 0 : e;
    }

    void rebuild_interval_bitmask(uint32_t s, uint32_t e, uint32_t cp_x) {
        uint32_t len = e - s;
        stats_.rebuild_count++;

        uint32_t d = 0;
        while (d < n_) {
            uint32_t pos = (s + d) & mask_;
            const Slot& sl = slots_[pos];
            if (sl.state == EMPTY || sl.psl <= d) break;
            ++d;
        }
        uint32_t phys_start_d = d;

        live_buf_.clear();
        while (d < n_) {
            uint32_t pos = (s + d) & mask_;
            const Slot& sl = slots_[pos];
            if (sl.state == EMPTY) {
                if (d >= len) break;
                ++d;
                continue;
            }
            int64_t h_off = static_cast<int64_t>(d) - static_cast<int64_t>(sl.psl);
            if (h_off >= static_cast<int64_t>(len)) break;
            if (sl.state == OCCUPIED) {
                live_buf_.emplace_back(sl.key, static_cast<uint32_t>(h_off));
            }
            ++d;
        }
        uint32_t phys_end_d = d;
        stats_.rebuild_work += (phys_end_d - phys_start_d) + 1;

        merged_buf_.clear();
        uint32_t first_prim = (cp_x <= n_) ? (((s + cp_x - 1) / cp_x) * cp_x) : e;
        size_t li = 0;
        uint32_t next_prim = first_prim;
        while (li < live_buf_.size() || next_prim < e) {
            uint32_t prim_off = (next_prim < e) ? (next_prim - s) : UINT32_MAX;
            uint32_t live_off = (li < live_buf_.size()) ? live_buf_[li].second : UINT32_MAX;
            if (prim_off <= live_off) {
                merged_buf_.push_back(Slot{0, prim_off, TOMBSTONE, {0, 0, 0}});
                next_prim += cp_x;
            } else {
                merged_buf_.push_back(Slot{live_buf_[li].first, live_off, OCCUPIED, {0, 0, 0}});
                ++li;
            }
        }

        for (uint32_t q = phys_start_d; q < phys_end_d; ++q) {
            uint32_t pos = (s + q) & mask_;
            slots_[pos] = Slot{};
            set_avail(pos);
        }

        overflow_buf_.clear();
        uint32_t cur_d = phys_start_d;
        for (const auto& item : merged_buf_) {
            uint32_t h_off = item.psl;
            uint32_t target_d = std::max(cur_d, h_off);
            if (target_d < phys_end_d) {
                Slot placed = item;
                placed.psl = target_d - h_off;
                uint32_t pos = (s + target_d) & mask_;
                slots_[pos] = placed;
                if (placed.state == OCCUPIED) clear_avail(pos);
                cur_d = target_d + 1;
            } else {
                overflow_buf_.push_back(item);
            }
        }

        if (overflow_buf_.empty()) {
            uint32_t end_pos = (s + phys_end_d) & mask_;
            bool cluster_continues =
                (slots_[end_pos].state != EMPTY && slots_[end_pos].psl > 0);
            if (cluster_continues) {
                uint32_t push_start = std::max(cur_d, len);
                for (uint32_t q = push_start; q < phys_end_d; ++q) {
                    uint32_t pos = (s + q) & mask_;
                    slots_[pos] = Slot{0, q - len, TOMBSTONE, {0, 0, 0}};
                    set_avail(pos);
                }
            }
            return;
        }

        uint32_t insert_d = phys_end_d;
        for (const auto& item : overflow_buf_) {
            uint32_t h_off = item.psl;
            uint32_t start_d = std::max(insert_d, h_off);
            uint32_t pos = (s + start_d) & mask_;
            Slot carry = item;
            carry.psl = start_d - h_off;
            uint32_t shifts = 0;
            while (true) {
                Slot& cur = slots_[pos];
                if (cur.state == EMPTY || cur.state == TOMBSTONE) {
                    cur = carry;
                    sync_avail(pos);
                    break;
                }
                std::swap(carry, cur);
                sync_avail(pos);
                carry.psl++;
                pos = (pos + 1) & mask_;
                ++shifts;
                assert(shifts <= n_);
            }
            stats_.rebuild_work += shifts;
            insert_d = start_d + 1;
        }
    }

    uint32_t num_words_;
    uint32_t word_mask_;
    std::vector<uint64_t> avail_bits_;
};

// ============================================================================
// Improvement 1: AdaptiveZombieHT (Workload-Aware Load Gating + Closed-Form cp*(rho))
// - Pure ZombieHT base (zero bitmask overhead — apples-to-apples with ZombieHT_Static).
// - Monitors load factor alpha and write ratio rho over lightweight 4096-op epochs.
// - When alpha < 0.88 (or moderate load & ultra read-heavy): enters compact zero-tombstone
//   mode (immediate compaction on delete + smooth background sweep guaranteed to leave 0 tombstones).
// - When alpha >= 0.88: activates deamortized ZombieHT with analytically derived
//   optimal primitive spacing cp*(rho) = clamp(2 + sqrt(2 * gamma * (2 - rho) / rho), 2.5, 10.0)
//   (or fixed cp = 3.0 when adaptive_cp = false, for gating-only ablation).
// ============================================================================
class AdaptiveZombieHT : public ZombieHT {
   public:
    explicit AdaptiveZombieHT(uint32_t capacity_pow2, double gamma = 0.8, bool adaptive_cp = true)
        : ZombieHT(capacity_pow2, 3.0, 1.0, 0.88),
          gamma_(gamma),
          adaptive_cp_(adaptive_cp) {}

    bool lookup_tracked(uint64_t key, bool count_as_neg = false) noexcept {
        ++epoch_ops_;
        if (epoch_ops_ >= EPOCH) update_controller();
        if (!zombie_active_ && cleanup_steps_left_ > 0 && ((epoch_ops_ & 7U) == 0)) {
            advance_cleanup_step();
        }
        return lookup(key, count_as_neg);
    }

    bool insert(uint64_t key) override {
        ++epoch_ops_;
        ++epoch_updates_;
        if (epoch_ops_ >= EPOCH) update_controller();

        bool ok = insert_ordered_core(key);
        if (ok) {
            if (zombie_active_) {
                rebuild_next_window_params(cur_cp_, 1.0, true);
            } else if (cleanup_steps_left_ > 0) {
                advance_cleanup_step();
            }
        }
        return ok;
    }

    bool erase(uint64_t key) override {
        ++epoch_ops_;
        ++epoch_updates_;
        if (epoch_ops_ >= EPOCH) update_controller();

        if (!zombie_active_) {
            // Immediate compaction creates ZERO new tombstones (and preserves invariants even during cleanup!)
            bool ok = erase_compact_core(key);
            if (cleanup_steps_left_ > 0) advance_cleanup_step();
            return ok;
        }
        return erase_tombstone_core(key);
    }

    double current_cp() const noexcept { return cur_cp_; }
    bool is_zombie_active() const noexcept { return zombie_active_; }
    uint32_t cleanup_steps_remaining() const noexcept { return cleanup_steps_left_; }

   private:
    inline void advance_cleanup_step() noexcept {
        // Smoothly sweep out residual tombstones after dropping to low load (~64 slots/step, <1us, no pause)
        // Since erase() uses erase_compact_core() whenever !zombie_active_, zero new tombstones are
        // created during the sweep, so 1 full pass strictly guarantees 0 tombstones remain!
        rebuild_next_window_params(cur_cp_, 16.0, false);
        --cleanup_steps_left_;
    }

    void update_controller() noexcept {
        double rho = static_cast<double>(epoch_updates_) / static_cast<double>(epoch_ops_);
        rho_ema_ = 0.5 * rho_ema_ + 0.5 * rho;
        epoch_ops_ = 0;
        epoch_updates_ = 0;

        double lf = load_factor();
        bool should_activate = (lf >= 0.90) || (lf >= 0.88 && rho_ema_ >= 0.10);
        if (lf < 0.94 && rho_ema_ < 0.03) should_activate = false;

        if (zombie_active_ && !should_activate) {
            // Transitioning from high load -> low load: schedule 1 full smooth sweep
            double x = current_x();
            uint32_t win = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(16.0 * x)));
            cleanup_steps_left_ = (n_ + win - 1) / win + 1;
        }
        zombie_active_ = should_activate;

        if (zombie_active_) {
            cleanup_steps_left_ = 0;
            if (adaptive_cp_) {
                double r_clamped = std::max(0.01, std::min(1.0, rho_ema_));
                double cp_star = 2.0 + std::sqrt(2.0 * gamma_ * (2.0 - r_clamped) / r_clamped);
                cur_cp_ = std::max(2.5, std::min(10.0, cp_star));
            } else {
                cur_cp_ = 3.0;
            }
        }
    }

    static constexpr uint32_t EPOCH = 4096;
    double gamma_ = 0.8;
    bool adaptive_cp_ = true;
    uint32_t epoch_ops_ = 0;
    uint32_t epoch_updates_ = 0;
    double rho_ema_ = 0.25;
    double cur_cp_ = 3.0;
    bool zombie_active_ = false;
    uint32_t cleanup_steps_left_ = 0;
};

}  // namespace lp_exp
