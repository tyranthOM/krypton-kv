# Krypton-KV

Krypton-KV is a cross-platform (Windows + Linux/POSIX) C++20 embedded key-value storage engine built on a write-ahead log (WAL), an arena-allocated skip list memtable, and blocked sorted string tables (SSTables) with persisted Bloom filters.

- **Live Demo (Vercel):** https://krypton-kv.vercel.app
- **Interactive 60fps Walkthrough:** https://krypton-kv.vercel.app/intro
- **Render Blueprint (Linux C++20 + Docker Backend):** https://dashboard.render.com/blueprint/new?repo=https://github.com/tyranthOM/krypton-kv

## Overview

A batch passed to `put_batch()` is framed with header and payload CRC32 checksums, optionally compressed (`>= 4 KiB` frames via Windows XPRESS on Win32 or `zlib` on POSIX), and flushed to disk (`_commit` on Windows, `fsync` on POSIX) before updating memory or returning success. Once the uncompressed WAL reaches `4 MiB`, the skip list flushes into `32 KiB` sorted `KST2` blocks with a sparse fence-key index and a 7-probe Bloom filter, published via atomic write-through rename (`MoveFileExW` on Windows, `rename(2)` + directory `fsync` on POSIX). On restart, the engine validates SSTable blocks in parallel with replaying the WAL and truncates any incomplete final WAL frame.

**Use case:** Single-machine embedded persistence for reconciliation workers, containerized microservices, or local state engines that need atomic batch durability and fast crash recovery.

## Run Locally (Windows & Linux)

Rebuild on Windows with a C++20 MinGW-w64 GCC toolchain:

```powershell
g++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -static main.cpp -lcabinet -o krypton.exe
.\krypton.exe put ledger txn-0001 "USD 42.50"
.\krypton.exe get ledger txn-0001
```

Rebuild on Linux / POSIX with `g++` and `zlib1g-dev`:

```bash
g++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -pthread main.cpp -lz -o krypton
./krypton put ledger txn-0001 "USD 42.50"
./krypton get ledger txn-0001
```

Or run the full Linux container (compiles C++20, runs all durability tests, and starts the web API):

```bash
docker build -t krypton-kv .
docker run --rm -p 8765:8765 krypton-kv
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

### Python Package (`pip install`)

Krypton-KV includes native C++20 Python bindings (`python/krypton_py.cpp` + `pyproject.toml`). Install directly from GitHub or locally inside a virtual environment:

```powershell
python -m venv .venv
.\.venv\Scripts\pip install git+https://github.com/tyranthOM/krypton-kv.git
```

```python
import krypton_kv

with krypton_kv.Engine("ledger") as db:
    db.put("txn-0001", "USD 42.50")
    db.put_batch([("txn-0002", "USD 10.00"), ("txn-0003", "USD 25.00")])
    print(db.get("txn-0001"))       # "USD 42.50"
    print(db.get_bytes("txn-0002")) # b"USD 10.00"
    print(db.replayed)              # WAL entries replayed on open
```

To publish releases to PyPI automatically via GitHub Actions (`.github/workflows/pypi.yml`), configure **Trusted Publishing** for repository `tyranthOM/krypton-kv` (environment `pypi`, workflow `pypi.yml`) on `https://pypi.org/manage/account/publishing/`, then tag a release (`git tag v0.1.0 && git push origin v0.1.0`).

### Web Console & Render Deployment

With Python 3.9+ in the project directory containing `krypton.exe` (Windows) or `krypton` (Linux):

```powershell
python serve.py
```

Open http://127.0.0.1:8765/ to write and read records through the C++ engine (`studio-data/`), inspect benchmarks, and watch the write-path walkthrough. `serve.py` also exposes `/api/health` and CORS headers for `https://krypton-kv.vercel.app` when deployed via `render.yaml` (`Dockerfile`). When opened statically on Vercel without an attached backend URL (`?api=...`), writes persist locally in browser `localStorage`.

## How Writes and Recovery Work

1. **Journal before acknowledgement:** Each batch forms one WAL frame (`KKV1` uncompressed or `KKZ1` compressed via Win32 XPRESS / POSIX `zlib`) carrying a little-endian length, payload CRC32, and header CRC32. Durable flush (`_commit` on Windows, `fsync` on POSIX) completes before entries enter the skip list.
2. **Sorted disk tables (`KST2`):** At `4 MiB` of uncompressed WAL frames, buffered keys flush into `32 KiB` sorted blocks plus a persisted 7-probe Bloom filter frame, published via `MoveFileExW(..., MOVEFILE_WRITE_THROUGH)` on Windows or `rename(2)` + directory `fsync` on POSIX before truncating the WAL.
3. **Reads and compaction:** Reads check the skip list first, then SSTables from newest to oldest using the Bloom filter, binary search over block fence keys, and a single-block cache. When a flush sees seven or more tables, it merges them into a single table before removing old files.
4. **Startup:** `Engine` validates all table block checksums and builds sparse block indexes via `std::async` in parallel with WAL replay. Incomplete tail frames are truncated (`_chsize_s` / `ftruncate`); corrupt complete frames fail closed. An exclusive `LOCK` file (`CreateFileW` on Windows, `flock(LOCK_EX | LOCK_NB)` on POSIX) limits each directory to one open engine.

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

**Linux Container (`python:3.12-slim`, Debian 13, GCC 14.2.0 `-O2 -DNDEBUG`, 3 trials, `--rows 65536 --batch 256`):**
- Median batched write throughput: **97,547 entries/s** (`wal_bytes`: 96,690 compressed via `zlib`)
- Median crash recovery time (17,664 WAL entries + 1 `KST2` table): **6.785 ms**

### Reproduce Benchmarks & Tests

```powershell
# Windows
python benchmark.py .\krypton.exe --rows 65536 --batch 256 --trials 5
python benchmark.py .\krypton.exe --rows 2048 --batch 1 --trials 5
g++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -static test.cpp -lcabinet -o krypton-test.exe
.\krypton-test.exe (Join-Path $env:TEMP ([guid]::NewGuid().ToString()))
```

```bash
# Linux / POSIX
g++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -pthread test.cpp -lz -o krypton-test
./krypton-test /tmp/krypton-test-db
python3 benchmark.py ./krypton --rows 65536 --batch 256 --trials 3
```

`test.cpp` verifies CRC32 (`0xcbf43926`), exclusive locks, overwrites across multiple compactions, binary/empty values, SSTable corruption detection, compressed WAL replay, torn compressed frames, mixed legacy/KST2 compaction, and every single nonempty incomplete byte prefix of a final WAL frame.

## License

Released under the MIT License. See [LICENSE](./LICENSE).
