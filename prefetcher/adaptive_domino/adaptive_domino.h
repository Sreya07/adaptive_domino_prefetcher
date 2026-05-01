
#ifndef ADAPTIVE_DOMINO_H
#define ADAPTIVE_DOMINO_H

#include "cache.h"
#include <unordered_map>
#include <array>
#include <deque>
#include <cstdint>

static constexpr int    AD_PC_ENTRIES    = 2048;
static constexpr int    AD_HIST_DEPTH    = 4;
static constexpr int    AD_MAX_STREAM    = 3;
static constexpr int    AD_MAP_CAPACITY  = 8192;
static constexpr uint8_t AD_CONF_INIT   = 2;   // start higher so cold entries fire
static constexpr uint8_t AD_CONF_MAX    = 7;
static constexpr uint8_t AD_CONF_THRESH = 2;   // low threshold — let it learn fast
static constexpr int    AD_STRIDE_CONF_THRESH = 2;

class adaptive_domino : public champsim::modules::prefetcher {
public:
  using prefetcher::prefetcher;

  // ── Per-PC state ──────────────────────────────────────────────────────────
  struct PCEntry {
    uint64_t last_addr   = 0;
    uint64_t last2_addr  = 0;
    int64_t  stride      = 0;
    uint8_t  stride_conf = 0;
    uint8_t  conf        = AD_CONF_INIT;
  };

  // ── Markov successor table ────────────────────────────────────────────────
  struct MarkovEntry {
    struct Cand { uint64_t addr; uint16_t freq; };
    std::deque<Cand> cands;
    void   record(uint64_t a);
    uint64_t best()   const;
    uint64_t second() const;
  };

  std::array<PCEntry, AD_PC_ENTRIES>           pc_table;
  std::unordered_map<uint64_t, MarkovEntry>    markov1;   // key = prev_cl
  std::unordered_map<uint64_t, MarkovEntry>    markov2;   // key = hash(pp, p)
  std::unordered_map<uint64_t, uint32_t>       inflight;  // cl_addr → pc_idx

  std::deque<uint64_t> lru1, lru2;

  // ── ChampSim interface ────────────────────────────────────────────────────
  void prefetcher_initialize();
  void prefetcher_final_stats() {}

  uint32_t prefetcher_cache_operate(champsim::address addr,
                                    champsim::address ip,
                                    uint8_t cache_hit,
                                    bool useful_prefetch,
                                    access_type type,
                                    uint32_t metadata_in);

  uint32_t prefetcher_cache_fill(champsim::address addr,
                                 long set, long way,
                                 uint8_t prefetch,
                                 champsim::address evicted_addr,
                                 uint32_t metadata_in);

private:
  static uint64_t phash(uint64_t a, uint64_t b);
  void lru_touch(std::unordered_map<uint64_t,MarkovEntry>& m,
                 std::deque<uint64_t>& lru, uint64_t key);
};

#endif
