"""Compare the P12 and P20 Verilator logs without rounding the cycle ratio."""
from pathlib import Path
import sys


def read_log(filename, phase):
    results = {}
    config = {}
    for line in Path(filename).read_text().splitlines():
        if line.startswith(("V0 seed=", "V1 seed=")):
            config = dict(item.split("=") for item in line.split()[1:])
        if not line.startswith(phase + " PASS "):
            continue
        name = line.split()[2]
        if name in results or config.get("workload") != name or config.get("mode") != "bench":
            raise ValueError(f"Unexpected workload in {filename}: {line}")
        results[name] = config | dict(item.split("=") for item in line.split() if "=" in item)
    return results


def compare(before, after):
    if before.keys() != after.keys() or len(before) != 5:
        raise ValueError("Expected all five workloads in both logs")
    print("workload    V0 cycles   V1 cycles    req/cycle V0 -> V1     throughput     hits under miss")
    for name, old in before.items():
        new = after[name]
        for key in ("seed", "count", "hits", "writes"):
            if old[key] != new[key]:
                raise ValueError(f"{name} differs in {key}")
        gain = int(old["cycles"]) / int(new["cycles"]) - 1
        print(f"{name:10} {old['cycles']:>10}  {new['cycles']:>10}    "
              f"{old['req/cycle']} -> {new['req/cycle']}    {gain:>+9.2%}     {new['under']:>10}")


if __name__ == "__main__":
    compare(read_log(sys.argv[1], "P12"), read_log(sys.argv[2], "P20"))
