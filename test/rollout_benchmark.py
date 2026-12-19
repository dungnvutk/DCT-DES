"""Reproducible synthetic dispatch comparison. Requires a built digital_twin.
Usage: python test/rollout_benchmark.py path/to/digital_twin [--csv results.csv]
All policies receive identical maps, initial demand, incidents and horizons.
"""
import argparse
import csv
import json
import random
import statistics
import subprocess
import tempfile
import time
from pathlib import Path


def grid(n, step):
    return (
        [[[x * step, y * step], [(x + 1) * step, y * step]] for x in range(n - 1) for y in range(n)]
        + [[[x * step, y * step], [x * step, (y + 1) * step]] for x in range(n) for y in range(n - 1)]
    )


def cases():
    """Twelve heterogeneous small maps plus the standard 144-patient grid."""
    for case in range(12):
        rng = random.Random(87421 + case)
        n, step = 6, 10
        coords = [(x * step, y * step) for x in range(n) for y in range(n)]
        locations = rng.sample(coords, 7)
        hs = [dict(position=p, ambulances=rng.randint(1, 3), capacity=rng.randint(6, 22),
                   medical_teams=rng.randint(1, 3), operating_rooms=rng.randint(1, 2))
              for p in locations[:3]]
        sites = [dict(position=p, immediate=rng.randint(2, 9), delayed=rng.randint(2, 9))
                 for p in locations[3:]]
        horizon = rng.randint(15, 45)
        events = []
        if case % 3 == 2:
            events = [
                dict(kind="failure", time=3, id=1, duration=4),
                dict(kind="discover", time=5, id=1, injury=2, immediate=2, delayed=2),
                dict(kind="close", time=7, id=1, duration=5),
            ]
        yield f"grid-{case + 1:02}", {
            "map": {"scale": .1, "roads": grid(n, step)}, "horizon": horizon, "curve": 1 + case % 3,
            "ambulance_capacity": 1 + case % 3, "ccps": sites, "hospitals": hs, "events": events,
            "research": {"seed": 100 + case, "hospital_resources": True, "speed_kmh": 35,
                         "loading_minutes": 1, "unloading_minutes": 1, "triage_minutes": 1,
                         "treatment_minutes": 4, "recovery_minutes": 5, "speed_cv": .1 if case % 2 else 0,
                         "solver_time_limit_seconds": .25},
        }
    n = 42
    yield "grid-144", {
        "map": {"scale": .02, "roads": grid(n, 4)}, "curve": 2, "horizon": 180,
        "ambulance_capacity": 1,
        "ccps": [{"position": [(n - 3 - i * 2) * 4, (n - 3 - i) * 4], "immediate": 12, "delayed": 12}
                 for i in range(6)],
        "hospitals": [{"position": [i * 8, i * 4], "ambulances": 3, "capacity": 30} for i in range(5)],
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("binary", type=Path)
    ap.add_argument("--csv", type=Path)
    ap.add_argument("--dct-limit", type=float, default=.25)
    ap.add_argument("--mode", choices=["dynamic", "research", "both"], default="both")
    args = ap.parse_args()
    binary = args.binary.resolve()
    rows = []
    with tempfile.TemporaryDirectory() as directory:
        task = Path(directory) / "task.json"
        for case, scenario in cases():
            for mode in (["dynamic", "research"] if args.mode == "both" else [args.mode]):
                if case == "grid-144" and mode == "research":
                    continue
                policies = (["Greedy Survival", "Immediate-first", "Advanced DCT", "Reinforcement Learning", "Adaptive Rollout"]
                            if mode == "dynamic" else
                            ["Greedy Survival", "Batch MILP", "Advanced DCT (Lookahead)", "Adaptive Rollout", "Reinforcement Learning"])
                for name in policies:
                    request = dict(scenario, policy=name, summary_only=True, playback=False, details=False,
                                   dct_time_limit_seconds=args.dct_limit)
                    if mode == "research":
                        request["research"] = dict(request["research"], solver_time_limit_seconds=args.dct_limit)
                    task.write_text(json.dumps(request), encoding="utf-8")
                    start = time.perf_counter()
                    result = json.loads(subprocess.check_output([str(binary), "--" + mode, str(task)]))
                    seconds = time.perf_counter() - start
                    metric = result[name]["final"] if mode == "dynamic" else result["metrics"]
                    rl = (result[name] if mode == "dynamic" else result).get("rl", {})
                    row = dict(case=case, mode=mode, policy=name, score=metric["score"],
                               arrived=metric["admitted" if mode == "dynamic" else "arrived"], seconds=seconds,
                               training_episodes=rl.get("training_episodes"), learned_states=rl.get("learned_states"),
                               training_seconds=metric.get("training_seconds"))
                    rows.append(row)
                    print(f"{mode:8} {case:8} {name:24} {row['score']:8.4f} {row['arrived']:4.0f} {seconds:8.4f}s", flush=True)
    for mode in sorted(set(r["mode"] for r in rows)):
        group = [r for r in rows if r["mode"] == mode]
        rollout = {r["case"]: r for r in group if r["policy"] == "Adaptive Rollout"}
        for name in dict.fromkeys(r["policy"] for r in group):
            subset = [r for r in group if r["policy"] == name]
            diff = [rollout[r["case"]]["score"] - r["score"] for r in subset]
            print(f"{mode} {name}: mean score={statistics.mean(r['score'] for r in subset):.4f}, "
                  f"median seconds={statistics.median(r['seconds'] for r in subset):.4f}, "
                  f"rollout W/T/L={sum(d > 1e-6 for d in diff)}/{sum(abs(d) <= 1e-6 for d in diff)}/{sum(d < -1e-6 for d in diff)}, "
                  f"mean rollout difference={statistics.mean(diff):+.4f}")
    if args.csv:
        with args.csv.open("w", newline="", encoding="utf-8") as stream:
            writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
            writer.writeheader()
            writer.writerows(rows)


if __name__ == "__main__":
    main()
