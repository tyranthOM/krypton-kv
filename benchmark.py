"""Run fresh durable-write trials, kill each writer, then verify every value."""
import argparse
from pathlib import Path
import statistics
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("exe", type=Path)
parser.add_argument("--rows", type=int, default=65536)
parser.add_argument("--batch", type=int, default=256)
parser.add_argument("--trials", type=int, default=5)
parser.add_argument("--workdir", type=Path, default=Path.cwd())
args = parser.parse_args()
exe = str(args.exe.resolve())
rates, opens = [], []
print("trial,rows,batch,write_s,entries_per_s,open_ms,replayed,sst_count,wal_bytes", flush=True)
for trial in range(1, args.trials + 1):
    with tempfile.TemporaryDirectory(dir=args.workdir) as db:
        writer = subprocess.Popen([exe, "bench-write", db, str(args.rows), str(args.batch)],
                                  stdout=subprocess.PIPE, text=True)
        try:
            duration = float(writer.stdout.readline())
        finally:
            writer.kill()
            writer.wait()
            writer.stdout.close()
        output = subprocess.check_output([exe, "bench-open", db, str(args.rows)], text=True)
        seconds, replayed = output.split()
        rates.append(args.rows / duration)
        opens.append(float(seconds) * 1000)
        print(f"{trial},{args.rows},{args.batch},{duration},{rates[-1]:.0f},{opens[-1]:.3f},"
              f"{replayed},{len(list(Path(db).glob('*.sst')))},{(Path(db)/'active.wal').stat().st_size}",
              flush=True)
print(f"median {statistics.median(rates):.0f} entries/s, {statistics.median(opens):.3f} ms")
