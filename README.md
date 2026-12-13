# Krypton-KV

Krypton-KV is a small, single-computer database. Think of a ledger clerk who keeps recent entries on a desk and periodically files them in sorted binders. Before confirming a new entry, the clerk writes it in a durable journal. If the application stops suddenly, the next clerk can reopen the binders and replay the journal. A key identifies an entry, and writing the same key again replaces its value.

The optimized engine sustained **322,326 entries/s** in durable batches of 256 on the 65,536-entry workload. Median recovery after killing the writer was **15.762 ms**, down from **188.500 ms**. Throughput exceeded the 185,000 entries/s target. Recovery missed the 12 ms threshold by 3.762 ms.

## How I would explain it in an interview

“I built Krypton-KV to understand what a database has to do before it can safely tell an application, ‘Your write succeeded.’ Imagine a payment reconciliation tool saving a transaction under its ID. If the tool crashes after confirming a batch, it needs to find those entries again when it restarts. Krypton-KV records the batch in a durable journal before confirming it, then periodically organizes entries into sorted files for lookup. I tested that promise by killing the writer, reopening the database in another process, and comparing every value.”

A concrete use is an embedded store for a reconciliation worker on one machine. The worker can save transaction IDs and processing status together in one batch and look them up after a restart. The application supplies the accounting rules and coordinates external actions.

## Record Room frontend

On Windows with Python 3.9 or later, extract the project and run `python serve.py` from the directory containing `krypton.exe`. Open http://127.0.0.1:8765/ to connect to the C++ engine.

Save a key and value on the **Write** tab, then switch to **Read** to look up the same key. Writes persist in the `studio-data` folder across server restarts. Pass `--db PATH` to open another database. The console accepts UTF-8 text keys up to 1 KiB and values up to 64 KiB.

The **Benchmarks** page shows measurements from the release benchmark. **Walkthrough** plays an 18-second walkthrough of batch journaling, KST2 flushing, and crash recovery (plus a 60fps interactive `intro.html` opener). Opening `frontend/index.html` directly or using the hosted browser demo stores demo records in that browser.

## Run on Windows

The included x64 executable and the commands below use the Windows storage backend. To rebuild, use a C++20 MinGW-w64 GCC toolchain. Python 3 is needed only for the benchmark driver. Run PowerShell in the project directory.

```powershell
g++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -static main.cpp -lcabinet -o krypton.exe
.\krypton.exe put ledger txn-0001 "USD 42.50"
.\krypton.exe get ledger txn-0001
```

The last command prints `USD 42.50`. A missing key gives exit code 2. An operation error gives exit code 1. The library accepts binary strings, including empty keys and values. The CLI accepts text arguments.

```cpp
#include "krypton.hpp"

int main() {
    krypton::Engine ledger("ledger");
    ledger.put_batch({{"txn-0002/debit", "USD 10.00"},
                      {"txn-0002/credit", "USD 10.00"}});
    auto debit = ledger.get("txn-0002/debit");  // std::optional<std::string>
}
```

## How writes and recovery work

1. **Journal before acknowledgement.** Each batch forms one write-ahead log (WAL) frame. Its header contains a magic/version, a little-endian payload length, a CRC32 of the payload, and a CRC32 of the preceding header fields. The payload encodes length-prefixed key/value pairs. Batches of at least 4 KiB use Windows XPRESS compression when it saves space. The frame checksum covers the stored payload, including its uncompressed length. Older, uncompressed WAL frames remain readable. The engine calls `fflush` and `_commit` before publishing the values to its in-memory skip list and returning success. A batch can contain up to 64 MiB of encoded row data. A crash between persistence and acknowledgement can leave an unacknowledged batch visible.
2. **Sorted disk tables.** The skip list keeps recent keys in order. Once the WAL reaches 4 MiB in uncompressed frame bytes, the engine writes the latest value for each buffered key to a temporary sorted string table (SST), writes an end marker, synchronizes it, and publishes it with a write-through rename. Only then does it truncate and synchronize the WAL. If both copies survive, replaying the same overwrites gives the same values.
3. **Reads and compaction.** Reads check memory first, then disk tables from newest to oldest. Each table has a Bloom filter, a compact summary that can rule out a missing key. New tables group sorted rows into blocks of roughly 32 KiB and store the Bloom filter in a checksummed frame. A possible match triggers a binary search over the first key of each block, then a search within that block. The reader caches one block per table. When a flush encounters seven or more existing tables, it merges them with the memtable and publishes the replacement before removing old files.
4. **Startup.** Open validates all table block checksums, restores persisted Bloom filters, and builds a sparse block index while a second execution path replays complete WAL batches. Both finish before open returns. Original tables are readable through the legacy per-row index path and migrate during compaction. An incomplete final WAL frame is truncated. A full frame with a bad checksum makes open fail. An unpublished temporary file is ignored. A Windows file lock permits a single open engine per directory. Serialize calls to that engine within your application.

This prototype offers point lookups and atomic batches of overwrites. It does not implement accounting rules, append-only enforcement, transaction isolation between clients, or replication. Startup reads all table blocks, and full compaction holds the merged data in memory. Large databases will need a different index-loading and compaction strategy. Durability depends on the local filesystem and device honoring flush requests.

## Measured results

**Environment.** AMD Ryzen 7 7435HS, Windows NT 10.0 build 26300, MSYS2 UCRT64 GCC 16.1.0, x64 release build with the flags above. Each trial used a fresh local directory. The benchmark generated sequential 16-byte transaction IDs and deterministic 64-byte values. The OS file cache remained warm across the writer-to-reader handoff.

| Workload | Baseline entries/s | Optimized entries/s | Baseline recovery | Optimized recovery |
|---|---:|---:|---:|---:|
| 65,536 rows, 256 per commit | 134,675 | **322,326** | 188.500 ms | **15.762 ms** |
| 2,048 rows, one per commit | 2,001 | **2,131** | 20.000 ms | **13.972 ms** |

Each cell is the median of five trials. The baseline is the previously recorded build on this machine. On batched writes the optimized build was 2.39 times as fast, and median open time fell by 91.6%. No batched trial reopened in under 12 ms.

| Optimized trial | Batched entries/s | Batched open (ms) | Individual entries/s | Individual open (ms) |
|---:|---:|---:|---:|---:|
| 1 | 320,794 | 15.762 | 2,040 | 15.411 |
| 2 | 318,352 | 19.090 | 2,112 | 13.972 |
| 3 | 322,326 | 14.748 | 2,131 | 11.559 |
| 4 | 338,455 | 15.490 | 2,154 | 15.006 |
| 5 | 352,735 | 16.133 | 2,246 | 11.144 |

**What changed.** The old build read and indexed 47,872 individual table records on each restart. The new block format uses one index entry per block and persists the Bloom filter. The skip list uses an arena for nodes, keys, and values, and keeps a tail pointer at each level so ordered inserts avoid searching from the head. The CRC implementation processes eight bytes at a time with the same IEEE polynomial.

**What recovery had to read.** Both batched builds ended with 47,872 rows in one table and 17,664 rows in the WAL. Compression reduced that WAL from 1,555,536 to 158,461 bytes. The generated values have repeated characters and compress well. The individual-write workload ended with 2,048 rows in a 212,992-byte uncompressed WAL and no table in both builds. Profiling showed that acquiring the Windows WAL file handle alone could take around 10 ms or more. Replaying rows and validating tables still had to finish before the constructor returned.

**Timing boundaries.** Write timing starts after opening the empty engine and includes record generation, checksums, all durable commits, memtable updates, and any threshold-triggered flush. Neither workload reached compaction. After the final successful batch, the driver forcibly terminates the live writer and launches a fresh process. Recovery timing covers the engine constructor through readiness for reads, including table validation and index reconstruction. Process launch and the subsequent full key/value verification are outside the timer. All ten trials recovered every expected value. These trials exercise application-process failure. Physical power loss and cold-cache startup were untested.

## Reproduce

```powershell
python benchmark.py .\krypton.exe --rows 65536 --batch 256 --trials 5
python benchmark.py .\krypton.exe --rows 2048 --batch 1 --trials 5
g++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -static test.cpp -lcabinet -o krypton-test.exe
.\krypton-test.exe (Join-Path $env:TEMP ([guid]::NewGuid().ToString()))
```

The driver creates and removes a fresh temporary database per trial and checks every recovered value. The test executable keeps its newly created test directory for inspection. It checks a standard CRC32 reference vector, exclusive access, overwrites through multiple compactions, missing keys, binary and empty values, corruption detection, and every possible nonempty incomplete prefix of a final WAL batch. Each truncation case also exercises a subsequent durable write. Additional regression checks cover compressed replay, a torn compressed batch, out-of-order inserts and lookups across block boundaries, checksum damage in a table block or its persisted filter, and compaction of legacy and new tables together.
