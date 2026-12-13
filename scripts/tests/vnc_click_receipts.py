"""Verify independent remote mouse and displayed-pixel receipts, using unrounded nanoseconds."""

import argparse
import json
import math
from pathlib import Path
import statistics


def evaluate(trials, expected, limit_ms):
    if not expected or not math.isfinite(limit_ms) or limit_ms <= 0:
        raise ValueError("a positive sample count and latency limit are required")
    before, colour = -1, None
    delays = []
    for trial in trials:
        start = trial.get("hostDownNs", trial.get("earlyNs", trial.get("earliestNs")))
        remote = trial["serverDownNs"]
        seen = trial["visibleNs"]
        current = trial.get("colour", trial.get("color"))
        if not isinstance(start, int) or not before < start <= remote <= seen:
            raise ValueError("missing or out-of-order input, server, or visible receipt")
        if current not in ("G", "M") or current == colour:
            raise ValueError("the independent remote colour did not alternate")
        if "lateNs" in trial and not start <= trial["lateNs"] <= start + 5_000_000:
            raise ValueError("unbounded clock offset")
        delays.append((seen - start) / 1_000_000)
        before, colour = seen, current
    ordered = sorted(delays)
    if not ordered:
        raise ValueError("no visible receipts")
    over = sum(t > limit_ms for t in ordered)
    return dict(
        expected=expected,
        observed=len(ordered),
        overLimit=over,
        limitMs=limit_ms,
        medianMs=round(statistics.median(ordered), 3),
        p95Ms=round(ordered[math.ceil(0.95 * len(ordered)) - 1], 3),
        maxMs=round(ordered[-1], 3),
        passed=len(ordered) == expected and over == 0,
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("observations", type=Path)
    parser.add_argument("--count", type=int, required=True)
    parser.add_argument("--limit-ms", type=float, default=200)
    args = parser.parse_args()
    result = evaluate(json.loads(args.observations.read_text()), args.count, args.limit_ms)
    print(json.dumps(result, ensure_ascii=False))
    if not result["passed"]:
        raise SystemExit(1)
