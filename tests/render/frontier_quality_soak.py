"""Supplement the joint Atlas soak with queue coverage and segmented RSS evidence."""
from collections import defaultdict
import json
import os
import time
from pathlib import Path
import sys

import numpy as np

from frontier_lab import require, run_viewer, validation_errors
from frontier_queue_trace import LINE
from frontier_soak import MAX_DRIFT, OPTIONS, audit, memory_trend
from frontier_preview import digest


def coverage(lines, wall_seconds):
    # Atlas has no sparse mapping-only signals. Callbacks may arrive out of order.
    queues = defaultdict(set)
    longest = defaultdict(float)
    invalid = []
    renewals = []
    clocks = []
    blocks = []
    for line in lines:
        if "[FrontierCommit]" in line:
            match = LINE.fullmatch(line.rstrip())
            require(match is not None, line)
            queue, generation, value, duration = match.groups()
            key = (queue, generation)
            token = int(value)
            require(token > 0 and token not in queues[key], "invalid submission token")
            queues[key].add(token)
            ms = float(duration)
            if ms > wall_seconds * 1000:
                invalid.append(dict(queue=queue, generation=generation, value=token, raw_ms=ms))
            else:
                longest[key] = max(longest[key], ms)
        elif line.startswith("[FrontierTimestampRenew]"):
            renewals.append(int(line.split("writes=")[1]))
        elif line.startswith("[FrontierClock]"):
            clocks.append(line.strip())
        elif line.startswith("[FrontierBench]"):
            blocks.append(dict(field.split("=",1) for field in line.split()[1:]))
    require(len(queues) >= 2 and len(blocks) >= 5, "incomplete joint trace")
    result = {}
    for key, values in queues.items():
        require(len(values) == max(values) and 0 < longest[key] < float("inf"),
                "missing commit feedback")
        result["/".join(key)] = dict(count=len(values), max_ms=longest[key])
    frames = [int(block["frames"]) for block in blocks]
    require(frames == list(range(120, frames[-1]+1, 120)), "lost benchmark block")
    report = dict(queues=result, impossible_timings=invalid, frames=frames[-1], segments=[])
    for chunk in np.array_split(blocks, 5):
        report["segments"].append(dict(
            start=int(chunk[0]["frames"]), end=int(chunk[-1]["frames"]),
            **{key:memory_trend([int(x[key]) for x in chunk]) for key in MAX_DRIFT}))
    report["clock_diagnostics"] = clocks
    if renewals:
        report["renewals"] = dict(count=len(renewals), low=min(renewals), high=max(renewals))
    return report


def check_renewals(report):
    # Joint Sponza records many timestamps per graph, across multiple slots.
    # Allow the last graph to cross the threshold before the allocator resets.
    renewals = report.get("renewals", {})
    require(renewals.get("count", 0) >= max(2,report["frames"]//4096)
            and 4096 <= renewals["low"] <= renewals["high"] < 8192,
            "timestamp buffers not retired within the joint workload bound")


def record_api(viewer, archive, root):
    root.mkdir(parents=True, exist_ok=False)
    command = [str(viewer), str(archive/"sponza.fscene"), "--scene-camera",
               "--geometry", str(archive/"sponza.fvg"), "--geometry-cut", "stream",
               "--extent", "960x540", "--benchmark-seconds", "3600",
               "--output", str(root/"image.png"), "--hdr", str(root/"image.pfm")]
    command.extend(f"{k}={v}" for k,v in OPTIONS.items())
    env = dict(os.environ, MGIP_STRICT_HDR="1", MGIP_FRONTIER_SOAK="1",
               MGIP_FRONTIER_STREAM_TRACE="1", MGIP_FRONTIER_DENOISER="metalfx",
               MGIP_FRONTIER_QUEUE_TRACE="1", MTL_DEBUG_LAYER="1")
    files = {str(path):digest(path) for path in (viewer, archive/"sponza.fscene", archive/"sponza.fvg")}
    (root/"request.json").write_text(json.dumps(dict(command=command, files=files),indent=2))
    start = time.monotonic()
    run_viewer(command, root, env, 3900)
    elapsed = time.monotonic()-start
    report = verify_api(root, 3600)
    require(elapsed >= report["result"]["seconds"], "invalid wall time")
    report["wall_seconds"] = elapsed
    return report


def verify_api(root, seconds=30):
    log = (root/"render.log").read_text()
    issues = validation_errors(log, {"MTL_DEBUG_LAYER": "1"})
    require(not issues, str(issues[:3]))
    meta = json.loads((root/"image.pfm.json").read_text())
    result = audit(log, meta, seconds, joint=True)
    require(result["backend"] == "metal" and not result["errors"], "failed API validation run")
    report = coverage(log.splitlines(), result["seconds"] + 1)
    check_renewals(report)
    report["result"] = result
    report["log_sha256"] = digest(root/"render.log")
    return report


def verify(root):
    log = root/"render.log"
    soak = json.loads((root/"soak.json").read_text())
    request = json.loads((root/"request.json").read_text())
    require(soak["complete_hour"] and not soak["errors"], "failed hour")
    require("vt_storage=Atlas" in request["command"] and soak["seconds"] >= 3600,
            "expected joint Atlas hour")
    require(all(digest(root/name)==value for name,value in soak["files"].items()),
            "soak artifacts changed")
    with log.open() as stream:
        report = coverage(stream, soak["wall_seconds"])
    require(report["frames"] == soak["frames"], "incomplete feedback log")
    check_renewals(report)
    report["soak_sha256"] = digest(root/"soak.json")
    return report


if __name__ == "__main__":
    if sys.argv[1] == "--record-api-hour":
        data = record_api(*map(Path, sys.argv[2:]))
    else:
        check = verify_api if sys.argv[2:] == ["--api"] else verify
        data = check(Path(sys.argv[1]))
    print(json.dumps(data, indent=2))
