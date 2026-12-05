# PoseDrive Phase 2 Benchmarks

Search backends compared on the same databases: linear scan (scalar and AVX2 kernels), KD-tree and VP-tree. Every
backend returns exactly the same neighbours as brute force (verified in `Tests/posedrive_search_tests.cpp`); these
numbers are only about speed.

## How to reproduce

Build a release binary of the PoseDrive tests (a Debug build gives meaningless numbers) and run:

```bash
POSEDRIVE_BENCHMARK=1 POSEDRIVE_BENCHMARK_OUT=bench.md POSEDRIVE_BENCHMARK_QUERIES=200 <test binary> --gtest_filter='*Benchmark*'
```

`POSEDRIVE_BENCHMARK_SIZES=a,b` overrides the sample counts (default 10k, 100k, 1M). Queries are k = 8 nearest
neighbours, no tag filter, single thread.

## Machine

4 vCPU Intel Xeon @ 2.10 GHz (virtual machine, AVX2 available, shared host so expect noise), Linux, release build.

## Results

Latency is per query in microseconds. "rows evaluated" is the mean number of rows whose distance was computed.

| samples | dims | data | quant | backend | kernel | p50 us | p95 us | p99 us | rows evaluated | image MB | index build s | load ms |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 10000 | 32 | manifold | f32 | linear | scalar | 154.5 | 205.0 | 271.7 | 10000.0 | 1.4 | 0.0 | 3.1 |
| 10000 | 32 | manifold | f32 | linear | avx2 | 62.2 | 86.3 | 112.9 | 10000.0 | 1.4 | 0.0 | 3.1 |
| 10000 | 32 | manifold | f32 | kd-tree | avx2 | 177.0 | 358.5 | 481.0 | 9378.7 | 1.4 | 0.0 | 2.5 |
| 10000 | 32 | manifold | f32 | vp-tree | avx2 | 74.6 | 154.8 | 230.2 | 3942.0 | 1.5 | 0.0 | 2.7 |
| 10000 | 64 | manifold | f32 | linear | scalar | 228.0 | 279.5 | 362.6 | 10000.0 | 2.6 | 0.0 | 5.9 |
| 10000 | 64 | manifold | f32 | linear | avx2 | 124.9 | 171.2 | 343.0 | 10000.0 | 2.6 | 0.0 | 5.9 |
| 10000 | 64 | manifold | f32 | kd-tree | avx2 | 327.4 | 378.8 | 406.0 | 9983.5 | 2.6 | 0.0 | 4.5 |
| 10000 | 64 | manifold | f32 | vp-tree | avx2 | 113.6 | 176.5 | 217.9 | 4105.8 | 2.7 | 0.0 | 4.5 |
| 10000 | 64 | uniform | f32 | linear | scalar | 357.1 | 458.3 | 1153.6 | 10000.0 | 2.6 | 0.0 | 5.4 |
| 10000 | 64 | uniform | f32 | linear | avx2 | 130.6 | 177.1 | 212.7 | 10000.0 | 2.6 | 0.0 | 5.4 |
| 10000 | 64 | uniform | f32 | kd-tree | avx2 | 433.7 | 720.8 | 1340.6 | 10000.0 | 2.6 | 0.0 | 3.8 |
| 10000 | 64 | uniform | f32 | vp-tree | avx2 | 448.3 | 862.3 | 1609.1 | 9996.0 | 2.7 | 0.0 | 4.6 |
| 10000 | 64 | manifold | u8 | linear | scalar | 407.7 | 669.6 | 725.1 | 10000.0 | 0.8 | 0.0 | 1.7 |
| 10000 | 64 | manifold | u8 | linear | avx2 | 86.3 | 139.7 | 174.5 | 10000.0 | 0.8 | 0.0 | 1.7 |
| 10000 | 64 | manifold | u8 | kd-tree | avx2 | 143.6 | 257.0 | 331.9 | 9984.9 | 0.8 | 0.0 | 1.1 |
| 10000 | 64 | manifold | u8 | vp-tree | avx2 | 75.8 | 132.6 | 167.6 | 4228.4 | 0.8 | 0.0 | 1.2 |
| 100000 | 32 | manifold | f32 | linear | scalar | 1712.9 | 2365.0 | 2427.8 | 100000.0 | 13.7 | 0.0 | 31.7 |
| 100000 | 32 | manifold | f32 | linear | avx2 | 899.4 | 954.8 | 986.3 | 100000.0 | 13.7 | 0.0 | 31.7 |
| 100000 | 32 | manifold | f32 | kd-tree | avx2 | 2060.8 | 3160.3 | 3433.1 | 46826.5 | 14.2 | 0.4 | 23.9 |
| 100000 | 32 | manifold | f32 | vp-tree | avx2 | 334.1 | 632.0 | 745.0 | 7457.5 | 14.5 | 0.0 | 25.2 |
| 100000 | 64 | manifold | f32 | linear | scalar | 1937.1 | 2004.6 | 2163.7 | 100000.0 | 25.9 | 0.0 | 49.6 |
| 100000 | 64 | manifold | f32 | linear | avx2 | 1337.8 | 1473.7 | 1738.6 | 100000.0 | 25.9 | 0.0 | 49.6 |
| 100000 | 64 | manifold | f32 | kd-tree | avx2 | 2992.3 | 4221.5 | 4691.5 | 86854.4 | 26.4 | 0.8 | 40.7 |
| 100000 | 64 | manifold | f32 | vp-tree | avx2 | 358.0 | 624.5 | 804.6 | 7223.1 | 26.7 | 0.1 | 54.5 |
| 100000 | 64 | uniform | f32 | linear | scalar | 3190.8 | 5186.5 | 6184.5 | 100000.0 | 25.9 | 0.0 | 54.1 |
| 100000 | 64 | uniform | f32 | linear | avx2 | 1907.7 | 2120.3 | 2174.7 | 100000.0 | 25.9 | 0.0 | 54.1 |
| 100000 | 64 | uniform | f32 | kd-tree | avx2 | 5848.0 | 6064.4 | 6203.4 | 100000.0 | 26.4 | 0.8 | 49.6 |
| 100000 | 64 | uniform | f32 | vp-tree | avx2 | 5385.5 | 7652.1 | 10403.9 | 99997.3 | 26.7 | 0.1 | 46.9 |
| 100000 | 64 | manifold | u8 | linear | scalar | 3689.7 | 4280.5 | 4934.1 | 100000.0 | 7.6 | 0.0 | 13.6 |
| 100000 | 64 | manifold | u8 | linear | avx2 | 1059.2 | 1152.0 | 1194.7 | 100000.0 | 7.6 | 0.0 | 13.6 |
| 100000 | 64 | manifold | u8 | kd-tree | avx2 | 3838.7 | 5129.7 | 7173.3 | 86736.2 | 8.1 | 0.8 | 11.1 |
| 100000 | 64 | manifold | u8 | vp-tree | avx2 | 263.9 | 462.7 | 519.3 | 7085.4 | 8.4 | 0.1 | 11.6 |
| 1000000 | 32 | manifold | f32 | linear | scalar | 26938.7 | 39477.3 | 47430.8 | 1000000.0 | 137.3 | 0.0 | 359.8 |
| 1000000 | 32 | manifold | f32 | linear | avx2 | 17014.8 | 25013.5 | 25757.2 | 1000000.0 | 137.3 | 0.0 | 359.8 |
| 1000000 | 32 | manifold | f32 | kd-tree | avx2 | 9895.6 | 23876.6 | 37624.1 | 87389.7 | 142.1 | 7.0 | 343.3 |
| 1000000 | 32 | manifold | f32 | vp-tree | avx2 | 723.3 | 1428.5 | 1931.2 | 8566.2 | 145.0 | 1.2 | 431.2 |
| 1000000 | 64 | manifold | f32 | linear | scalar | 47529.8 | 53386.7 | 68757.4 | 1000000.0 | 259.4 | 0.0 | 656.1 |
| 1000000 | 64 | manifold | f32 | linear | avx2 | 36132.8 | 48722.3 | 53035.5 | 1000000.0 | 259.4 | 0.0 | 656.1 |
| 1000000 | 64 | manifold | f32 | kd-tree | avx2 | 33938.1 | 55059.2 | 66346.4 | 304056.7 | 264.2 | 16.7 | 628.7 |
| 1000000 | 64 | manifold | f32 | vp-tree | avx2 | 729.0 | 1394.6 | 1828.2 | 7407.3 | 267.0 | 1.2 | 711.0 |
| 1000000 | 64 | uniform | f32 | linear | scalar | 53625.3 | 70151.8 | 91641.8 | 1000000.0 | 259.4 | 0.0 | 527.4 |
| 1000000 | 64 | uniform | f32 | linear | avx2 | 37100.8 | 46016.7 | 47579.2 | 1000000.0 | 259.4 | 0.0 | 527.4 |
| 1000000 | 64 | uniform | f32 | kd-tree | avx2 | 147928.5 | 218989.9 | 241838.2 | 1000000.0 | 264.2 | 16.4 | 677.4 |
| 1000000 | 64 | uniform | f32 | vp-tree | avx2 | 145551.5 | 199671.1 | 233911.2 | 999998.1 | 267.0 | 1.7 | 812.8 |
| 1000000 | 64 | manifold | u8 | linear | scalar | 42112.3 | 48009.9 | 68646.5 | 1000000.0 | 76.3 | 0.0 | 370.4 |
| 1000000 | 64 | manifold | u8 | linear | avx2 | 19127.2 | 28650.1 | 30347.7 | 1000000.0 | 76.3 | 0.0 | 370.4 |
| 1000000 | 64 | manifold | u8 | kd-tree | avx2 | 20721.8 | 33685.4 | 43654.2 | 305548.0 | 81.1 | 11.5 | 255.4 |
| 1000000 | 64 | manifold | u8 | vp-tree | avx2 | 572.4 | 969.0 | 1085.2 | 7303.2 | 83.9 | 1.0 | 263.5 |

One search call over 8 samples (call overhead plus a trivial scan), nanoseconds: p50 171.0, p95 203.0, p99 287.0.

## Reading the results

- The AVX2 kernel is about 1.5x to 4x faster than the scalar kernel; the gain is largest for u8 rows.
- On manifold-like data (poses that lie near a low-dimensional surface, as real motion does) the VP-tree wins by a
  wide margin at 100k and above: at 1M samples it is about 24x to 50x faster than the AVX2 linear scan.
- On uniform random data in 64 dimensions both trees evaluate nearly every row and lose to the linear scan (about 4x
  slower at 1M). This is the expected curse of dimensionality.
- The KD-tree is never the best choice in this data set. It is kept because the builder picks by measurement, not by
  assumption, and other databases may differ.
- At 10k samples the linear AVX2 scan and the VP-tree are close; the choice is made per database at build time.
- Index build time at 1M samples is 1 to 2 seconds for the VP-tree and 7 to 17 seconds for the KD-tree.

## Caveats

- The data is synthetic. The repository holds no motion capture or authored clips, so a benchmark over a database
  built from real clips was not possible here. The builder-made path is covered by tests, not by timings.
- The manifold data is a model of real motion, not real motion. Real databases may sit anywhere between the manifold
  and uniform rows above.
- Only AVX2 and the scalar fallback were run. The NEON kernel compiles for aarch64 but has not been executed on
  hardware.
- Single thread only. Scaling across threads comes from the engine scheduler and was not measured.
- Timings were taken on a shared virtual machine; treat differences under about 20 percent as noise.

## Half-float rows (added after the first run)

AVX2 now reads half-float rows directly through F16C instead of decoding each row into a scratch buffer first. One
extra run at 100k samples, 64 dimensions, manifold data, same machine and method as above:

| samples | dims | data | quant | backend | kernel | p50 us | p95 us | p99 us | rows evaluated |
|---|---|---|---|---|---|---|---|---|---|
| 100000 | 64 | manifold | f16 | linear | scalar | 21254.2 | 21552.9 | 25011.0 | 100000.0 |
| 100000 | 64 | manifold | f16 | linear | avx2 | 945.1 | 995.6 | 1009.3 | 100000.0 |
| 100000 | 64 | manifold | f16 | kd-tree | avx2 | 3937.1 | 6580.9 | 8337.5 | 86837.1 |
| 100000 | 64 | manifold | f16 | vp-tree | avx2 | 358.4 | 600.8 | 733.5 | 7323.3 |

The scalar f16 row is slow because it decodes every value in software; the AVX2 figure is 22x faster than that. The
older AVX2 path for f16 (decode to scratch, then the f32 kernel) was not re-measured, so no claim is made against it.
The NEON build still decodes f16 rows to scratch (the half-float intrinsics are unstable in stable Rust); that path is
untested on hardware.
