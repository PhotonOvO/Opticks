"""Verify Metal 4 commit feedback against an uninstrumented fixture replay."""
import json
from pathlib import Path
import re
import sys

LINE = re.compile(r"\[FrontierCommit\] queue=(\d+) generation=(\d+) value=(\d+) gpu_ms=(\d+\.\d+) code=0 domain=none")


def check(log):
    seen = set()
    times = []
    for line in log.splitlines():
        if "[FrontierCommit]" not in line:
            continue
        match = LINE.fullmatch(line)
        if not match or match.groups()[:3] in seen or int(match[3]) == 0:
            raise ValueError(line)
        seen.add(match.groups()[:3])
        times.append(float(match[4]))
    if len(times) < 17 or not 0 < max(times) < float("inf"):
        raise ValueError("missing GPU feedback")
    return len(seen)


def verify(base, traced):
    logs = [p.relative_to(base) for p in base.rglob("render.log")]
    if not logs or (base/"fixtures.json").read_bytes() != (traced/"fixtures.json").read_bytes():
        raise ValueError("fixture regression")
    counts = {str(p): check((traced/p).read_text()) for p in logs}
    sample = (traced/logs[0]).read_text()
    for invalid in ("", sample + "\n" + sample,
                    sample.replace("code=0 domain=none", "code=1 domain=MTL4CommandQueueErrorDomain", 1)):
        try:
            check(invalid)
        except ValueError:
            continue
        raise AssertionError("invalid trace accepted")
    return dict(submissions=sum(counts.values()), logs=counts, negative_tests=3)


if __name__ == "__main__":
    print(json.dumps(verify(*map(Path, sys.argv[1:])), indent=2))
