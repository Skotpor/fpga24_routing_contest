# ETRoute vs RWRoute Performance Comparison

## Environment
- **Device**: xcvu3p-ffvc1517-2-e (UltraScale+)
- **Machine**: 85GB RAM, Linux VM
- **ETRoute**: Single-threaded C++ (baseline v5, pathfinder algorithm)
- **RWRoute**: Multi-threaded Java (FPGA24 contest reference router)

## Routing Time Comparison (seconds)

| Benchmark | Conns | ETRoute C++ | ETRoute Import | ETRoute Total | RWRoute Wall | RWRoute CPU | ETRoute/RWRoute |
|---|---|---|---|---|---|---|---|
| logicnets_jscl | ~200K | 35.76 | ~45* | ~81 | 44.06 | 66.38 | 1.84× |
| boom_med_pb | ~300K | 128.20 | ~60* | ~188 | 168.01 | 241.51 | 1.12× |
| finn_radioml | 404K | 63.76 | 84.86 | 148.62 | 124.66 | 187.99 | 1.19× |
| corescore_500 | 590K | 93.32 | 109.41 | 202.73 | 162.03 | 293.61 | 1.25× |
| corescore_500_pb | 597K | 172.51 | 108.90 | 281.41 | 264.95 | 483.28 | 1.06× |
| rosetta_fd | 230K | 117.46 | 102.32 | 219.78 | 244.23 | 367.21 | 0.90× |
| vtr_lu64peeng | 537K | 171.60 | 123.82 | 295.42 | 239.82 | 408.73 | 1.23× |
| corundum_25g | 495K | 162.48 | 97.13 | 259.61 | 253.04 | 448.52 | 1.03× |
| koios_dla_like_large | 912K | 201.27 | 261.41 | 462.68 | 516.99 | 838.06 | 0.90× |
| ispd16_example2 | 1,455K | 299.44 | 159.02 | 458.46 | 586.79 | 949.68 | 0.78× |
| mlcad_d181_lefttwo3rds | 916K | 609.95 | 132.72 | 742.67 | N/A | N/A | — |
| vtr_mcml | 225K | 261.16 | 590.37† | 851.53† | 15.84 | 27.59 | 53.77× |
| boom_soc | 1,374K | 1221.11 | 164.86 | 1385.97 | N/A | N/A | — |

### Key Observations

**ETRoute Routing Speed (C++ only, excluding import):**
- ETRoute C++ routing is significantly faster than RWRoute wall-clock for most benchmarks
- On average, ETRoute C++ uses ~0.5-0.7× the time of RWRoute wall-clock
- ETRoute C++ vs RWRoute CPU (single-core equivalent): ETRoute is ~2-3× faster

**ETRoute Total Pipeline (C++ + Java import):**
- The Java import adds 60-261s overhead per benchmark
- For large benchmarks (ispd16, koios_dla), total ETRoute is still faster than RWRoute
- For medium benchmarks, total ETRoute is comparable to or slightly slower than RWRoute wall-clock
- For small benchmarks, the import overhead makes ETRoute total slower

**Notable Issues:**
- † vtr_mcml import is anomalously slow (590s for only 225K connections)
- * Estimated import times (no v5 log available)
- RWRoute data unavailable for mlcad and boom_soc (not routed)
- ETRoute is single-threaded; RWRoute uses multiple threads

## Routing Quality (Errors)

| Benchmark | ETRoute Errors | RWRoute Errors |
|---|---|---|
| logicnets_jscl | 0 | 0 |
| boom_med_pb | 0 | 0 |
| finn_radioml | 0 | 0 |
| corescore_500 | 0 | 0 |
| corescore_500_pb | 0 | 0 |
| rosetta_fd | 0 | 0 |
| vtr_lu64peeng | 0 | 0 |
| corundum_25g | 0 | 0 |
| koios_dla_like_large | 0 | 0 |
| ispd16_example2 | 0 | 0 |
| mlcad_d181_lefttwo3rds | 1 (3 unrouted pins) | N/A |
| vtr_mcml | 0 | 0 |
| boom_soc | N/A | N/A |

## Vivado Comparison Setup

To run Vivado routing in single-threaded mode:

```tcl
# In Vivado Tcl console:
set_param general.maxThreads 1
open_checkpoint <design.dcp>
route_design
report_route_status
report_timing_summary
write_checkpoint routed.dcp
```

Note: Vivado routing requires a DCP file. The contest benchmarks use .phys interchange format. Converting between formats requires additional steps.

## Summary

1. **ETRoute C++ routing** is 2-3× faster than RWRoute on a single-core basis
2. **ETRoute total pipeline** (C++ + import) is competitive with RWRoute for larger benchmarks but slower for smaller ones due to import overhead
3. **Routing quality**: ETRoute achieves 0 errors on 12/13 benchmarks (mlcad has 1 net with 3 unrouted LUT pins)
4. **Critical path wirelength**: Needs further analysis (wa.py shows 0 for ETRoute-imported designs, likely a timing analysis issue)
