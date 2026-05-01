
#ifndef DOMINO_H
#define DOMINO_H

#include "modules.h"
#include <vector>
#include <map>
#include <deque>
#include <cstdint>

// ── Optimized Configuration ──────────────────────────────────────────────────
static constexpr size_t DOM_GHB_SIZE     = 16384; // Reduced for faster warm-up
static constexpr size_t DOM_EIT_SIZE     = 2048;  
static constexpr size_t DOM_EIT_PAIRS    = 4;     // Fewer pairs = higher precision
static constexpr size_t DOM_POINTBUF_MAX = 16;    // DRAMATICALLY reduced depth to avoid "Useless" evictions
static constexpr size_t DOM_PREFETCH_DEG = 2;     // Lower degree to save bandwidth

struct DominoEITEntry {
    struct Pair {
        uint64_t next_addr = 0;
        uint32_t ghb_ptr   = 0; 
    };

    std::deque<Pair> pairs;
    uint32_t         most_recent_ptr = 0;
    bool             valid           = false;

    uint32_t find(uint64_t next_addr) const {
        for (const auto& p : pairs)
            if (p.next_addr == next_addr) return p.ghb_ptr;
        return UINT32_MAX;
    }

    void update(uint64_t next_addr, uint32_t ghb_ptr) {
        most_recent_ptr = ghb_ptr;
        for (auto it = pairs.begin(); it != pairs.end(); ++it) {
            if (it->next_addr == next_addr) {
                it->ghb_ptr = ghb_ptr;
                Pair tmp = *it;
                pairs.erase(it);
                pairs.push_front(tmp);
                return;
            }
        }
        if (pairs.size() >= DOM_EIT_PAIRS) pairs.pop_back();
        pairs.push_front({next_addr, ghb_ptr});
    }
};

class domino : public champsim::modules::prefetcher {
public:
    using prefetcher::prefetcher;
    void prefetcher_initialize();
    void prefetcher_final_stats() {}
    uint32_t prefetcher_cache_operate(champsim::address addr, champsim::address ip, uint8_t cache_hit, 
                                     bool useful_prefetch, access_type type, uint32_t metadata_in);
    uint32_t prefetcher_cache_fill(champsim::address addr, long set, long way, uint8_t prefetch, 
                                  champsim::address evicted_addr, uint32_t metadata_in);

private:
    std::vector<uint64_t> ghb;
    uint32_t ghb_head = 0, ghb_size = 0;
    std::map<uint64_t, DominoEITEntry> eit;
    std::deque<uint64_t> pointbuf;

    uint64_t first_addr = 0, last_addr = 0;
    uint32_t last_ghb_ptr = 0;

    void record(uint64_t line_addr);
    void replay(uint64_t line_addr, bool is_prefetch_hit);
    void find_new_stream(uint64_t line_addr);
    void issue_from_pointbuf();
    void fill_pointbuf_from_ghb(uint32_t base_ptr);
    uint32_t ghb_append(uint64_t addr);
    uint64_t ghb_read(uint32_t base_idx, uint32_t offset);
    void eit_insert(uint64_t tag, uint64_t next_addr, uint32_t tag_ghb_ptr);
};
#endif
