#include "adaptive_domino.h"
#include <algorithm>

// ─── MarkovEntry ─────────────────────────────────────────────────────────────

void adaptive_domino::MarkovEntry::record(uint64_t a) {
  for (auto it = cands.begin(); it != cands.end(); ++it) {
    if (it->addr == a) {
      it->freq = std::min<uint16_t>(it->freq + 1, 255);
      Cand tmp = *it; cands.erase(it); cands.push_front(tmp);
      return;
    }
  }
  cands.push_front({a, 1});
  if ((int)cands.size() > AD_HIST_DEPTH) cands.pop_back();
}

uint64_t adaptive_domino::MarkovEntry::best() const {
  if (cands.empty()) return 0;
  const Cand* b = &cands.front();
  for (const auto& c : cands) if (c.freq > b->freq) b = &c;
  return b->addr;
}

uint64_t adaptive_domino::MarkovEntry::second() const {
  if (cands.size() < 2) return 0;
  const Cand *b1 = nullptr, *b2 = nullptr;
  for (const auto& c : cands) {
    if (!b1 || c.freq > b1->freq) { b2 = b1; b1 = &c; }
    else if (!b2 || c.freq > b2->freq) b2 = &c;
  }
  return b2 ? b2->addr : 0;
}

// ─── Helpers ─────────────────────────────────────────────────────────────────

uint64_t adaptive_domino::phash(uint64_t a, uint64_t b) {
  return (a * 0xBF58476D1CE4E5B9ULL) ^ (b * 0x94D049BB133111EBULL);
}

void adaptive_domino::lru_touch(
    std::unordered_map<uint64_t, MarkovEntry>& m,
    std::deque<uint64_t>& lru, uint64_t key)
{
  for (auto it = lru.begin(); it != lru.end(); ++it)
    if (*it == key) { lru.erase(it); break; }
  lru.push_front(key);
  // Evict LRU tail when over capacity
  while ((int)m.size() > AD_MAP_CAPACITY && !lru.empty()) {
    m.erase(lru.back());
    lru.pop_back();
  }
}

// ─── Initialize ──────────────────────────────────────────────────────────────

void adaptive_domino::prefetcher_initialize() {
  for (auto& e : pc_table) e = PCEntry{};
  markov1.clear(); markov2.clear();
  lru1.clear();    lru2.clear();
  inflight.clear();
}

// ─── Cache operate ───────────────────────────────────────────────────────────

uint32_t adaptive_domino::prefetcher_cache_operate(
    champsim::address addr,
    champsim::address ip,
    uint8_t  cache_hit,
    bool     useful_prefetch,
    access_type type,
    uint32_t metadata_in)
{
  // ── Accept LOAD and PREFETCH accesses (do NOT filter PREFETCH out) ────────
  if (type != access_type::LOAD && type != access_type::PREFETCH)
    return metadata_in;

  uint64_t cl   = addr.to<uint64_t>() >> 6;
  uint64_t ipv  = ip.to<uint64_t>();
  uint32_t pidx = (uint32_t)(ipv % AD_PC_ENTRIES);
  PCEntry& pce  = pc_table[pidx];

  // ── Confidence reward on hit ──────────────────────────────────────────────
  if (cache_hit) {
    if (useful_prefetch)
      pce.conf = std::min<uint8_t>(pce.conf + 2, AD_CONF_MAX);
    return metadata_in;  // no learning on hits — keep table clean
  }

  // ══ MISS path ════════════════════════════════════════════════════════════

  uint64_t prev  = pce.last_addr;
  uint64_t prev2 = pce.last2_addr;

  // ── Stride update ─────────────────────────────────────────────────────────
  if (prev != 0) {
    int64_t s = (int64_t)cl - (int64_t)prev;
    if (s == pce.stride && s != 0)
      pce.stride_conf = std::min<uint8_t>(pce.stride_conf + 1, AD_CONF_MAX);
    else {
      pce.stride      = s;
      pce.stride_conf = 0;
    }
  }

  // ── Markov updates ────────────────────────────────────────────────────────
  if (prev != 0) {
    markov1[prev].record(cl);
    lru_touch(markov1, lru1, prev);
  }
  if (prev != 0 && prev2 != 0) {
    uint64_t k2 = phash(prev2, prev);
    markov2[k2].record(cl);
    lru_touch(markov2, lru2, k2);
  }

  // ── Prefetch decision ─────────────────────────────────────────────────────
  if (pce.conf >= AD_CONF_THRESH) {
    int issued = 0;

    // Priority 1 — Markov2 (context-sensitive, highest precision)
    if (prev != 0 && prev2 != 0) {
      uint64_t k2 = phash(prev2, prev);
      auto it = markov2.find(k2);
      if (it != markov2.end()) {
        uint64_t c1 = it->second.best();
        if (c1 && c1 != cl) {
          // fill_this_level = false → prefetch to LLC, pulled into L2C on demand
          // fill_this_level = true  → fill directly into L2C
          // For L2C prefetcher: use true so it actually fills L2
          if (prefetch_line(champsim::address{c1 << 6}, true, metadata_in)) {
            inflight[c1] = pidx;
            issued++;
          }
        }
        if (issued < AD_MAX_STREAM && pce.conf >= AD_CONF_MAX - 1) {
          uint64_t c2 = it->second.second();
          if (c2 && c2 != cl && c2 != it->second.best()) {
            if (prefetch_line(champsim::address{c2 << 6}, true, metadata_in)) {
              inflight[c2] = pidx;
              issued++;
            }
          }
        }
      }
    }

    // Priority 2 — Markov1 fallback
    if (issued == 0) {
      auto it = markov1.find(cl);
      if (it != markov1.end()) {
        uint64_t c1 = it->second.best();
        if (c1 && c1 != cl) {
          if (prefetch_line(champsim::address{c1 << 6}, true, metadata_in)) {
            inflight[c1] = pidx;
            issued++;
          }
        }
        // Optionally prefetch second candidate
        if (issued < AD_MAX_STREAM && pce.conf >= AD_CONF_MAX - 2) {
          uint64_t c2 = it->second.second();
          if (c2 && c2 != cl && c2 != c1) {
            if (prefetch_line(champsim::address{c2 << 6}, true, metadata_in)) {
              inflight[c2] = pidx;
              issued++;
            }
          }
        }
      }
    }

    // Priority 3 — Stride (bwaves has dominant stride patterns)
    if (issued == 0 && pce.stride_conf >= AD_STRIDE_CONF_THRESH && pce.stride != 0) {
      for (int d = 1; d <= AD_MAX_STREAM && issued < AD_MAX_STREAM; d++) {
        uint64_t sc = (uint64_t)((int64_t)cl + pce.stride * d);
        if (prefetch_line(champsim::address{sc << 6}, true, metadata_in)) {
          inflight[sc] = pidx;
          issued++;
        }
      }
    }

    // ── Mild confidence decay after miss to avoid over-trusting stale entries
    if (pce.conf > AD_CONF_INIT)
      pce.conf--;

  } else {
    // Below threshold: still try stride if strongly confirmed
    if (pce.stride_conf >= AD_STRIDE_CONF_THRESH + 1 && pce.stride != 0) {
      uint64_t sc = (uint64_t)((int64_t)cl + pce.stride);
      if (prefetch_line(champsim::address{sc << 6}, true, metadata_in))
        inflight[sc] = pidx;
    }
    // Build confidence up
    pce.conf = std::min<uint8_t>(pce.conf + 1, AD_CONF_THRESH);
  }

  // ── History update ────────────────────────────────────────────────────────
  pce.last2_addr = prev;
  pce.last_addr  = cl;

  // ── Trim inflight map ─────────────────────────────────────────────────────
  if (inflight.size() > 2048) {
    int trim = 512;
    for (auto it = inflight.begin(); it != inflight.end() && trim-- > 0; )
      it = inflight.erase(it);
  }

  return metadata_in;
}

// ─── Cache fill ───────────────────────────────────────────────────────────────

uint32_t adaptive_domino::prefetcher_cache_fill(
    champsim::address addr,
    long set, long way,
    uint8_t prefetch,
    champsim::address evicted_addr,
    uint32_t metadata_in)
{
  if (!prefetch) return metadata_in;

  uint64_t cl = addr.to<uint64_t>() >> 6;
  auto it = inflight.find(cl);
  if (it != inflight.end()) {
    uint32_t pidx = it->second;
    // Prefetch was filled → reward the issuing PC
    pc_table[pidx].conf = std::min<uint8_t>(pc_table[pidx].conf + 1, AD_CONF_MAX);
    inflight.erase(it);
  }
  return metadata_in;
}


// #include "adaptive_domino.h"
// #include <algorithm>
// #include <iostream>

// using namespace std;

// // ─── METRICS ─────────────────────────────────────
// uint64_t total_prefetches = 0;
// uint64_t useful_prefetches = 0;


// // ─── MarkovEntry ─────────────────────────────────────────────────────────────

// void adaptive_domino::MarkovEntry::record(uint64_t a) {
//   for (auto it = cands.begin(); it != cands.end(); ++it) {
//     if (it->addr == a) {
//       it->freq = std::min<uint16_t>(it->freq + 1, 255);
//       Cand tmp = *it; cands.erase(it); cands.push_front(tmp);
//       return;
//     }
//   }
//   cands.push_front({a, 1});
//   if ((int)cands.size() > AD_HIST_DEPTH) cands.pop_back();
// }

// uint64_t adaptive_domino::MarkovEntry::best() const {
//   if (cands.empty()) return 0;
//   const Cand* b = &cands.front();
//   for (const auto& c : cands) if (c.freq > b->freq) b = &c;
//   return b->addr;
// }

// uint64_t adaptive_domino::MarkovEntry::second() const {
//   if (cands.size() < 2) return 0;
//   const Cand *b1 = nullptr, *b2 = nullptr;
//   for (const auto& c : cands) {
//     if (!b1 || c.freq > b1->freq) { b2 = b1; b1 = &c; }
//     else if (!b2 || c.freq > b2->freq) b2 = &c;
//   }
//   return b2 ? b2->addr : 0;
// }


// // ─── Helpers ─────────────────────────────────────────────────────────────────

// uint64_t adaptive_domino::phash(uint64_t a, uint64_t b) {
//   return (a * 0xBF58476D1CE4E5B9ULL) ^ (b * 0x94D049BB133111EBULL);
// }

// void adaptive_domino::lru_touch(
//     std::unordered_map<uint64_t, MarkovEntry>& m,
//     std::deque<uint64_t>& lru, uint64_t key)
// {
//   for (auto it = lru.begin(); it != lru.end(); ++it)
//     if (*it == key) { lru.erase(it); break; }
//   lru.push_front(key);

//   while ((int)m.size() > AD_MAP_CAPACITY && !lru.empty()) {
//     m.erase(lru.back());
//     lru.pop_back();
//   }
// }


// // ─── Initialize ──────────────────────────────────────────────────────────────

// void adaptive_domino::prefetcher_initialize() {
//   for (auto& e : pc_table) e = PCEntry{};
//   markov1.clear(); markov2.clear();
//   lru1.clear();    lru2.clear();
//   inflight.clear();

//   // reset metrics
//   total_prefetches = 0;
//   useful_prefetches = 0;
// }


// // ─── Cache operate ───────────────────────────────────────────────────────────

// uint32_t adaptive_domino::prefetcher_cache_operate(
//     champsim::address addr,
//     champsim::address ip,
//     uint8_t  cache_hit,
//     bool     useful_prefetch,
//     access_type type,
//     uint32_t metadata_in)
// {
//   if (type != access_type::LOAD && type != access_type::PREFETCH)
//     return metadata_in;

//   uint64_t cl   = addr.to<uint64_t>() >> 6;
//   uint64_t ipv  = ip.to<uint64_t>();
//   uint32_t pidx = (uint32_t)(ipv % AD_PC_ENTRIES);
//   PCEntry& pce  = pc_table[pidx];

//   // ✅ USEFUL PREFETCH COUNT
//   if (cache_hit) {
//     if (useful_prefetch) {
//       pce.conf = std::min<uint8_t>(pce.conf + 2, AD_CONF_MAX);
//       useful_prefetches++;   // ⭐ ADDED
//     }
//     return metadata_in;
//   }

//   // MISS PATH
//   uint64_t prev  = pce.last_addr;
//   uint64_t prev2 = pce.last2_addr;

//   if (prev != 0) {
//     int64_t s = (int64_t)cl - (int64_t)prev;
//     if (s == pce.stride && s != 0)
//       pce.stride_conf = std::min<uint8_t>(pce.stride_conf + 1, AD_CONF_MAX);
//     else {
//       pce.stride = s;
//       pce.stride_conf = 0;
//     }
//   }

//   if (prev != 0) {
//     markov1[prev].record(cl);
//     lru_touch(markov1, lru1, prev);
//   }

//   if (prev != 0 && prev2 != 0) {
//     uint64_t k2 = phash(prev2, prev);
//     markov2[k2].record(cl);
//     lru_touch(markov2, lru2, k2);
//   }

//   // PREFETCH DECISION
//   if (pce.conf >= AD_CONF_THRESH) {
//     int issued = 0;

//     // Markov2
//     if (prev != 0 && prev2 != 0) {
//       uint64_t k2 = phash(prev2, prev);
//       auto it = markov2.find(k2);
//       if (it != markov2.end()) {
//         uint64_t c1 = it->second.best();
//         if (c1 && c1 != cl) {
//           if (prefetch_line(champsim::address{c1 << 6}, true, metadata_in)) {
//             inflight[c1] = pidx;
//             issued++;
//             total_prefetches++;   // ⭐ ADDED
//           }
//         }
//       }
//     }

//     // Markov1
//     if (issued == 0) {
//       auto it = markov1.find(cl);
//       if (it != markov1.end()) {
//         uint64_t c1 = it->second.best();
//         if (c1 && c1 != cl) {
//           if (prefetch_line(champsim::address{c1 << 6}, true, metadata_in)) {
//             inflight[c1] = pidx;
//             issued++;
//             total_prefetches++;   // ⭐ ADDED
//           }
//         }
//       }
//     }

//     // Stride
//     if (issued == 0 && pce.stride_conf >= AD_STRIDE_CONF_THRESH && pce.stride != 0) {
//       uint64_t sc = (uint64_t)((int64_t)cl + pce.stride);
//       if (prefetch_line(champsim::address{sc << 6}, true, metadata_in)) {
//         inflight[sc] = pidx;
//         total_prefetches++;   // ⭐ ADDED
//       }
//     }

//     if (pce.conf > AD_CONF_INIT)
//       pce.conf--;

//   } else {
//     if (pce.stride_conf >= AD_STRIDE_CONF_THRESH + 1 && pce.stride != 0) {
//       uint64_t sc = (uint64_t)((int64_t)cl + pce.stride);
//       if (prefetch_line(champsim::address{sc << 6}, true, metadata_in)) {
//         inflight[sc] = pidx;
//         total_prefetches++;   // ⭐ ADDED
//       }
//     }
//     pce.conf = std::min<uint8_t>(pce.conf + 1, AD_CONF_THRESH);
//   }

//   pce.last2_addr = prev;
//   pce.last_addr  = cl;

//   return metadata_in;
// }


// // ─── Cache fill ───────────────────────────────────────────────────────────────

// uint32_t adaptive_domino::prefetcher_cache_fill(
//     champsim::address addr,
//     long set, long way,
//     uint8_t prefetch,
//     champsim::address evicted_addr,
//     uint32_t metadata_in)
// {
//   if (!prefetch) return metadata_in;

//   uint64_t cl = addr.to<uint64_t>() >> 6;
//   auto it = inflight.find(cl);

//   if (it != inflight.end()) {
//     uint32_t pidx = it->second;
//     pc_table[pidx].conf = std::min<uint8_t>(pc_table[pidx].conf + 1, AD_CONF_MAX);
//     inflight.erase(it);
//   }

//   return metadata_in;
// }


// // ─── FINAL STATS ─────────────────────────────────────────────────────────────

// void adaptive_domino::prefetcher_final_stats() {
//   cout << "\n==== PREFETCHER STATS ====\n";
//   cout << "Total Prefetches: " << total_prefetches << endl;
//   cout << "Useful Prefetches: " << useful_prefetches << endl;

//   double acc = 0.0;
//   if (total_prefetches > 0)
//     acc = (double)useful_prefetches / total_prefetches * 100;

//   cout << "Prefetch Accuracy: " << acc << "%" << endl;
// }