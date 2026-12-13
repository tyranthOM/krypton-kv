# Krypton-KV

Krypton-KV is a single-node C++20 embedded key-value storage engine built on a write-ahead log (WAL), an arena-allocated skip list memtable, and blocked sorted string tables (SSTables) with persisted Bloom filters.

- **Live Demo (Browser Mode):** https://krypton-kv.vercel.app
- **Interactive 60fps Walkthrough:** https://krypton-kv.vercel.app/intro

## Overview

A batch passed to `put_batch()` is framed with header and payload CRC32 checksums, optionally compressed with Windows XPRESS (`>= 4 KiB`), and flushed to disk (`fflush` + `_commit`) before updating memory or returning success. Once the uncompressed WAL reaches `4 MiB`, the skip list flushes into `32 KiB` sorted `KST2` blocks with a sparse fence-key index and a 7-probe Bloom filter, published via write-through rename (`MoveFileExW`). On restart, the engine validates SSTable blocks in parallel with replaying the WAL and truncates any incomplete final WAL frame.

**Use case:** Single-machine embedded persistence for reconciliation workers or local state engines that need atomic batch durability and fast crash recovery.

## Run on Windows

Rebuild with a C++20 MinGW-w64 GCC toolchain:

```powershell
g++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -static main.cpp -lcabinet -o krypton.exe
.\krypton.exe put ledger txn-0001 "USD 42.50"
.\krypton.exe get ledger txn-0001
```

The `get` command prints `USD 42.50`. Missing keys exit with code `2`; errors exit with code `1`.

```cpp
#include "krypton.hpp"

int main() {
    krypton::Engine ledger("ledger");
    ledger.put_batch({{"txn-0002/debit", "USD 10.00"},
                      {"txn-0002/credit", "USD 10.00"}});
    auto debit = ledger.get("txn-0002/debit");  // std::optional<std::string>
}
```

### Local Web Console

With Python 3.9+ in the project directory containing `krypton.exe`:

```powershell
python serve.py
```

Open http://127.0.0.1:8765/ to write and read records through the C++ engine (`studio-data/`), inspect benchmarks, and watch the write-path walkthrough. When opened statically on Vercel, writes persist locally in browser `localStorage`.

## How Writes and Recovery Work

1. **Journal before acknowledgement:** Each batch forms one WAL frame (`KKV1` uncompressed or `KKZ1` XPRESS-compressed) carrying a little-endian length, payload CRC32, and header CRC32. `fflush` and `_commit` complete before entries enter the skip list.
2. **Sorted disk tables (`KST2`):** At `4 MiB` of uncompressed WAL frames, buffered keys flush into `32 KiB` sorted blocks plus a persisted 7-probe Bloom filter frame, published via `MoveFileExW(..., MOVEFILE_WRITE_THROUGH)` before truncating the WAL.
3. **Reads and compaction:** Reads check the skip list first, then SSTables from newest to oldest using the Bloom filter, binary search over block fence keys, and a single-block cache. When a flush sees seven or more tables, it merges them into a single table before removing old files.
4. **Startup:** `Engine` validates all table block checksums and builds sparse block indexes via `std::async` in parallel with WAL replay. Incomplete tail frames are truncated (`_chsize_s`); corrupt complete frames fail closed. An exclusive `LOCK` file limits each directory to one open engine.

## Benchmarks

**Environment:** AMD Ryzen 7 7435HS, Windows NT 10.0 build 26300, MSYS2 UCRT64 GCC 16.1.0, x64 `-O2 -DNDEBUG` release build. Each trial used a fresh directory with sequential 16-byte transaction IDs and deterministic 64-byte values under warm OS file cache.

| Workload | Baseline entries/s | Optimized entries/s | Baseline recovery | Optimized recovery |
|---|---:|---:|---:|---:|
| 65,536 rows, 256 per commit | 134,675 | **322,326** | 188.500 ms | **15.762 ms** |
| 2,048 rows, one per commit | 2,001 | **2,131** | 20.000 ms | **13.972 ms** |

Each cell is the median of five trials. Batched write throughput improved **2.39x** (exceeding the 185,000 entries/s target), and median recovery time dropped **91.6%** (3.762 ms above the 12 ms target).

| Optimized trial | Batched entries/s | Batched open (ms) | Individual entries/s | Individual open (ms) |
|---:|---:|---:|---:|---:|
| 1 | 320,794 | 15.762 | 2,040 | 15.411 |
| 2 | 318,352 | 19.090 | 2,112 | 13.972 |
| 3 | 322,326 | 14.748 | 2,131 | 11.559 |
| 4 | 338,455 | 15.490 | 2,154 | 15.006 |
| 5 | 352,735 | 16.133 | 2,246 | 11.144 |

**Key optimizations:** Replaced per-row SSTable indexing (47,872 records on restart) with `32 KiB` blocked `KST2` tables + persisted Bloom filters, moved skip list allocations onto `std::pmr::monotonic_buffer_resource` with per-level tail pointers, and switched `crc32` to 8-byte slicing-by-8 IEEE lookup. XPRESS compressed the 17,664-row remaining WAL from 1,555,536 bytes to 158,461 bytes.

### Reproduce Benchmarks & Tests

```powershell
python benchmark.py .\krypton.exe --rows 65536 --batch 256 --trials 5
python benchmark.py .\krypton.exe --rows 2048 --batch 1 --trials 5
g++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -static test.cpp -lcabinet -o krypton-test.exe
.\krypton-test.exe (Join-Path $env:TEMP ([guid]::NewGuid().ToString()))
```

`test.cpp` verifies CRC32 (`0xcbf43926`), exclusive locks, overwrites across multiple compactions, binary/empty values, SSTable corruption detection, compressed WAL replay, torn compressed frames, mixed legacy/KST2 compaction, and every single nonempty incomplete byte prefix of a final WAL frame.
