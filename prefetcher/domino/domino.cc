

#include "domino.h"

void domino::prefetcher_initialize() {
    ghb.assign(DOM_GHB_SIZE, 0);
    ghb_head = 0; ghb_size = 0;
    eit.clear(); pointbuf.clear();
    first_addr = 0; last_addr = 0; last_ghb_ptr = 0;
}

uint32_t domino::prefetcher_cache_operate(champsim::address addr, champsim::address ip, uint8_t cache_hit, 
                                         bool useful_prefetch, access_type type, uint32_t metadata_in) {
    if (type != access_type::LOAD) return metadata_in;

    uint64_t line_addr = addr.to<uint64_t>() >> 6;
    
    // In ChampSim, cache_hit tells us if the demand was satisfied. 
    // useful_prefetch (in this context) indicates if that hit was on a prefetched line.
    bool pf_hit = (cache_hit != 0) && useful_prefetch;
    bool demand_miss = (cache_hit == 0);

    if (pf_hit || demand_miss) {
        replay(line_addr, pf_hit);
        if (demand_miss) record(line_addr);
    }

    return metadata_in;
}

void domino::replay(uint64_t line_addr, bool is_prefetch_hit) {
    if (is_prefetch_hit) {
        // If we hit a prefetch, pop the used one and keep going
        if (!pointbuf.empty() && pointbuf.front() == line_addr)
            pointbuf.pop_front();
            
        issue_from_pointbuf();
        
        // Context-aware refill: If we hit a prefetch, this address is now our 'first_addr'
        first_addr = line_addr;
        return;
    }
    find_new_stream(line_addr);
}

void domino::find_new_stream(uint64_t line_addr) {
    // Phase 2: Attempt 2-Address Correlation (A -> B)
    if (first_addr != 0) {
        auto it = eit.find(first_addr);
        if (it != eit.end() && it->second.valid) {
            uint32_t ptr = it->second.find(line_addr);
            if (ptr != UINT32_MAX) {
                fill_pointbuf_from_ghb(ptr);
                issue_from_pointbuf();
                first_addr = line_addr;
                return;
            }
        }
    }

    // Phase 1: Fallback to Single Address Search (A -> ?)
    first_addr = line_addr;
    auto it = eit.find(line_addr);
    if (it != eit.end() && it->second.valid) {
        fill_pointbuf_from_ghb(it->second.most_recent_ptr);
        issue_from_pointbuf();
    }
}

void domino::record(uint64_t line_addr) {
    uint32_t current_ghb_ptr = ghb_append(line_addr);

    // Train the EIT: "When we saw last_addr, line_addr followed it."
    if (last_addr != 0) {
        eit_insert(last_addr, line_addr, last_ghb_ptr);
    }

    last_addr = line_addr;
    last_ghb_ptr = current_ghb_ptr;
}

void domino::fill_pointbuf_from_ghb(uint32_t base_ptr) {
    pointbuf.clear();
    // We start at offset 1 to prefetch the SUCCESSORS of the trigger address
    for (uint32_t i = 1; i <= DOM_POINTBUF_MAX; i++) {
        uint64_t a = ghb_read(base_ptr, i);
        if (a == 0) break;
        pointbuf.push_back(a);
    }
}

void domino::issue_from_pointbuf() {
    size_t issued = 0;
    while (!pointbuf.empty() && issued < DOM_PREFETCH_DEG) {
        uint64_t pf_line = pointbuf.front();
        pointbuf.pop_front();

        // Use 'true' for fill_this_level to ensure the L1 tracks it
        if (prefetch_line(champsim::address{pf_line << 6}, true, 0)) {
            issued++;
        }
    }
}

uint32_t domino::ghb_append(uint64_t addr) {
    uint32_t idx = ghb_head;
    ghb[idx] = addr;
    ghb_head = (ghb_head + 1) % DOM_GHB_SIZE;
    if (ghb_size < DOM_GHB_SIZE) ghb_size++;
    return idx;
}

uint64_t domino::ghb_read(uint32_t base_idx, uint32_t offset) {
    if (ghb_size == 0) return 0;
    uint32_t target = (base_idx + offset) % DOM_GHB_SIZE;
    
    // Circular buffer validity check
    uint32_t oldest = (ghb_head + DOM_GHB_SIZE - ghb_size) % DOM_GHB_SIZE;
    bool is_valid = (oldest < ghb_head) ? (target >= oldest && target < ghb_head) 
                                        : (target >= oldest || target < ghb_head);
    return is_valid ? ghb[target] : 0;
}

void domino::eit_insert(uint64_t tag, uint64_t next_addr, uint32_t tag_ghb_ptr) {
    auto it = eit.find(tag);
    if (it == eit.end()) {
        if (eit.size() >= DOM_EIT_SIZE) eit.erase(eit.begin());
        eit[tag] = DominoEITEntry{};
        it = eit.find(tag);
        it->second.valid = true;
    }
    it->second.update(next_addr, tag_ghb_ptr);
}

uint32_t domino::prefetcher_cache_fill(champsim::address addr, long set, long way, uint8_t prefetch, 
                                      champsim::address evicted_addr, uint32_t metadata_in) {
    return metadata_in;
}