# Adaptive Confidence-Filtered Domino Temporal Prefetcher

**Course Project — Computer System Architecture (MTech)**
**Authors:** Sreya Kokkiligadda (CS25M259), Aravind Byredla (CS25M101)

## Overview

This repository contains our implementation of the **Domino Temporal Data Prefetcher** (HPCA 2018) and our proposed **Adaptive Domino** prefetcher in the ChampSim simulator. The Adaptive Domino extends the original Domino by adding a per-PC confidence filtering mechanism that improves prefetch accuracy and reduces bandwidth waste on irregular workloads.

## Reference Paper

> M. Bakhshalipour, P. Lotfi-Kamran, H. Sarbazi-Azad,
> "Domino Temporal Data Prefetcher,"
> *IEEE International Symposium on High-Performance Computer Architecture (HPCA)*, 2018.
> [DOI: 10.1109/HPCA.2018.00021](https://doi.org/10.1109/HPCA.2018.00021)

## Our Contribution: Adaptive Domino

The original Domino prefetcher uses temporal correlation but issues prefetches indiscriminately for every memory access. We propose an **adaptive confidence-filtering layer** on top of Domino:

- **Per-PC 3-bit saturating counter** (2048 entries, 768 bytes total overhead)
- `conf == 0` → **SUPPRESS**: PC consistently mispredicts → save bandwidth
- `conf == 1` → **LOW**: 1-address lookup only (conservative)
- `conf >= 2` → **HIGH**: full 2-address lookup with degree-4 replay

This eliminates wasteful prefetches on streaming workloads (e.g., libquantum) while preserving high coverage on temporally-correlated workloads (e.g., bwaves, milc).

## Repository Structure

```
.
├── prefetcher/
│   ├── domino/                      # SOTA baseline (paper-faithful implementation)
│   │   ├── domino.h
│   │   └── domino.cc
│   └── adaptive_domino/             # Our adaptive contribution
│       ├── adaptive_domino.h
│       └── adaptive_domino.cc
├── configs/
│   ├── domino.json                  # ChampSim config for Domino
│   └── adaptive_domino.json         # ChampSim config for Adaptive Domino
├── results/
│   └── results_long_summary.csv     # Final experimental results
└── README.md
```

## Simulator and Traces

- **Simulator:** [ChampSim](https://github.com/ChampSim/ChampSim) (commit master)
- **Traces:** [SPEC CPU2006 ChampSim traces (Stony Brook DPC3)](https://dpc3.compas.cs.stonybrook.edu/champsim-traces/speccpu/)

### Traces Used

| Benchmark | Type | Why selected |
|---|---|---|
| 429.mcf | Pointer-chasing graph | Temporal prefetching ideal target |
| 433.milc | Lattice QCD physics | Repetitive access patterns |
| 410.bwaves | Fluid dynamics | Temporal + streaming mix |
| 462.libquantum | Quantum simulation | Tests confidence suppression |
| 470.lbm | Fluid dynamics | Mixed regular/irregular |

## Build Instructions

1. Clone ChampSim:
   ```bash
   git clone https://github.com/ChampSim/ChampSim.git
   cd ChampSim
   ```

2. Copy our prefetcher and config files into ChampSim:
   ```bash
   cp -r <this-repo>/prefetcher/domino           prefetcher/
   cp -r <this-repo>/prefetcher/adaptive_domino  prefetcher/
   cp <this-repo>/configs/domino.json            configs/
   cp <this-repo>/configs/adaptive_domino.json   configs/
   ```

3. Build:
   ```bash
   # Build Domino
   ./config.sh configs/domino.json
   make -j$(nproc)
   cp bin/champsim bin/champsim_domino

   # Build Adaptive Domino
   ./config.sh configs/adaptive_domino.json
   make -j$(nproc)
   cp bin/champsim bin/champsim_adaptive_domino
   ```

4. Download a trace (e.g., 410.bwaves) and run:
   ```bash
   ./bin/champsim_adaptive_domino \
     --warmup-instructions 10000000 \
     --simulation-instructions 50000000 \
     traces/410.bwaves-1963B.champsimtrace.xz
   ```

## Key Implementation Details

### Domino (SOTA baseline)

- **Global History Buffer (GHB):** 65536 entries, circular log of miss addresses
- **Enhanced Index Table (EIT):** 8192 super-entries, indexed by single address
  - Each super-entry holds up to 8 (next_addr, GHB_pointer) pairs
  - Statistical update sampling: 1-in-8 (matches paper §III-B)
- **PointBuf:** Replay buffer for active stream
- **Two-phase lookup:**
  1. 1-address: `EIT[curr_addr].most_recent_pointer` → fill PointBuf
  2. 2-address: `EIT[prev_addr].find(curr_addr)` → exact stream
- **Prefetch degree:** 4

### Adaptive Domino (our contribution)

All Domino structures, plus:

- **Confidence Table:** 2048 PC entries, 3-bit saturating counters (init=2)
- **Confidence gate** before EIT lookup:
  ```cpp
  if (conf[pc_idx] == 0) return;            // suppress
  if (conf[pc_idx] >= 2) try 2-addr;        // high confidence
  else try 1-addr only;                      // low confidence
  ```
- **Feedback:**
  - Useful prefetch hit → `conf++` (saturate at 7)
  - Mismatched stream → `conf--` (floor at 0)

## Experimental Setup

| Parameter | Value |
|---|---|
| Simulator | ChampSim 4.0 |
| ISA | x86-64 |
| Cores | 1 core, 4 GHz |
| L1D | 64 KB |
| L2 | 256 KB |
| LLC | 2 MB |
| DRAM | 16 GB |
| Warmup | 10M instructions |
| Simulation | 50M instructions |

## Results Summary

Adaptive Domino achieves:
- **75.46% prefetch accuracy** on bwaves (vs. 5.78% Next Line, 33.30% ip_stride)
- **63.9% accuracy** on lbm
- **12.78% accuracy** on milc
- **7.17% prefetch accuracy** on mcf
- **6.01% useless prefetches** on libquantum (suppression mechanism active)
- Significant bandwidth reduction vs. naive prefetchers

Detailed results in `results/results_long_summary.csv`.
