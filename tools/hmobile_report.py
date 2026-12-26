"""Check a single HMobileSoak CSV using actual presented intervals."""
import argparse
import csv
import math
from bisect import bisect_left


def p99(values):
    return sorted(values)[math.ceil(len(values) * .99) - 1] if values else None


def report(path, fixed_1080p=False, short=False, input_720p=False, sustained=False, *, prefix_seconds=None):
    if prefix_seconds is not None and (short or prefix_seconds not in (120, 600)):
        raise ValueError("Invalid soak prefix")
    if sustained and not input_720p:
        raise ValueError("--sustained requires --720p")
    times, gpu, cpu, memory, thermal = [], [], [], [], []
    pass_samples = {
        "DepthPrepass": ("depth_gpu_ms", []),
        "DepthPyramid": ("pyramid_gpu_ms", []),
        "Culling": ("cull_gpu_ms", []),
        "TileDeferred": ("tile_gpu_ms", []),
        "FlaxDDGI": ("ddgi_gpu_ms", []),
    }
    probe_settings = set()
    metal_memory = []
    lifetime_peak = 0.0
    geometry_modes = set()
    lighting_modes = set()
    actor_frames = 0
    undisplayed = None
    first_slots = {}
    dropped = 0
    serials = set()
    extents = set()
    modes = set()
    builds = refits = uploaded = traces = resolved = 0
    with open(path, encoding="utf-8", newline="") as stream:
        reader = csv.DictReader(stream)
        if sustained:
            required = {"dropped_total", "skinned_actor", "production_lighting", "meshlets",
                        "compact_scene", "opaque_hiz", "probe_budget", "multi_bounce", "tile_gpu_ms"}
            missing = required.difference(reader.fieldnames or [])
            if missing:
                raise ValueError("Missing telemetry: " + ", ".join(sorted(missing)))
        for row in reader:
            if not times and "undisplayed" in row:
                undisplayed = int(row["undisplayed"])
            t, ms, span, mib = (float(row[k]) for k in
                               ("present_s", "record_ms", "gpu_span_ms", "footprint_mib"))
            if not all(map(math.isfinite, (t, ms, span, mib))) or (times and t <= times[-1]):
                raise ValueError("Invalid or out-of-order telemetry")
            dropped = max(dropped, int(row.get("dropped_total", 0)))
            if "probe_budget" in row and "multi_bounce" in row:
                probe_settings.add((int(row["probe_budget"]), int(row["multi_bounce"])))
            if "production_lighting" in row:
                lighting_modes.add("specialized" if int(row["production_lighting"]) else "diagnostic")
            if "meshlets" in row:
                mode = "meshlets" if int(row["meshlets"]) else "object bounds"
                if int(row.get("opaque_hiz", 0)):
                    mode += " + opaque Hi-Z"
                geometry_modes.add(mode + (" (compact)" if int(row.get("compact_scene", 0)) else ""))
            lifetime_peak = max(lifetime_peak, float(row.get("lifetime_peak_mib", 0)))
            actor_frames += int(row.get("skinned_actor", 0))
            times.append(t)
            cpu.append(ms)
            memory.append(mib)
            if "metal_allocated_mib" in row:
                metal_memory.append(float(row["metal_allocated_mib"]))
            thermal.append(int(row["thermal"]))
            modes.add(tuple(int(row[k]) for k in ("tile", "metalfx", "dynamic", "motion_node")))
            builds += int(row["tlas_builds"])
            refits += int(row["tlas_refits"])
            uploaded += int(row["rt_instance_bytes"])
            traces += int(row["probe_trace"])
            resolved += int(row["metalfx_written"])
            extents.add(tuple(int(row[k]) for k in
                              ("render_width", "render_height", "display_width", "display_height")))
            serial = int(row["profile_serial"])
            if span > 0 and serial > 0 and serial not in serials:
                if serial <= 3 and "cull_gpu_ms" in row and "tile_gpu_ms" in row:
                    first_slots[serial] = (float(row["cull_gpu_ms"]), float(row["tile_gpu_ms"]))
                serials.add(serial)
                gpu.append(span)
                for key, samples in pass_samples.values():
                    value = float(row.get(key, 0))
                    if math.isfinite(value) and value > 0:
                        samples.append(value)
    if len(times) < 2:
        raise ValueError("No measurable presentation intervals")
    dt = [b - a for a, b in zip(times, times[1:])]
    elapsed = times[-1] - times[0]
    tail = min(len(times)-2, bisect_left(times, times[-1]-600))
    worst = sorted(dt, reverse=True)[:math.ceil(.01 * len(dt))]
    fps = len(dt) / elapsed
    low = len(worst) / sum(worst)
    end_fps = (len(dt)-tail) / (times[-1]-times[tail])
    slow = sum(d > 1/30 + 1e-6 for d in dt) / len(dt)
    coverage = len(gpu) / len(times)
    if len(modes) != 1:
        raise ValueError("Multiple configurations in one run")
    tile, metalfx, dynamic, node = modes.pop()
    print(f"Tile {tile}, MetalFX {metalfx}, adaptive {dynamic}, node {node}, "
          f"DDGI dispatch {traces/len(times):.2%}, MetalFX writes {resolved}")
    print(f"TLAS builds {builds}, refits {refits}, instance uploads {uploaded} bytes")
    print("Internal and display extents:", sorted(extents)[:8])
    window = "prefix" if prefix_seconds else "short run" if short else "last 10 min"
    print(f"{elapsed:.3f}s, {len(dt)} intervals, avg {fps:.3f}, {window} {end_fps:.3f}, "
          f"1% low {low:.3f}, >33.33 ms {slow:.4%}")
    # Keep startup stalls in all acceptance checks, but locate the worst interval.
    worst_index = dt.index(max(dt))
    print(f"Longest interval {dt[worst_index]*1000:.3f} ms at "
          f"{times[worst_index]-times[0]:.3f}s, final footprint {memory[-1]:.1f} MiB")
    print(f"GPU span P99 {p99(gpu)} ms ({coverage:.2%} coverage), "
          f"record P99 {p99(cpu):.3f} ms, thermal max {max(thermal)}, "
          f"footprint peak {max(memory):.1f} MiB, change {memory[-1]-memory[0]:+.1f} MiB")
    if lifetime_peak > 0:
        print(f"Process lifetime peak including load {lifetime_peak:.1f} MiB")
    start = bisect_left(times, times[0] + 5)
    if start < len(memory) and min(memory[start:]) > 0:
        high = max(memory[start:])
        print(f"Sampled footprint after 5 s, max {high:.1f} MiB, "
              f"headroom to 1 GiB {1024-high:+.1f} MiB")
    if metal_memory:
        print(f"Metal allocations (overlap with footprint) peak {max(metal_memory):.1f} MiB, "
              f"final {metal_memory[-1]:.1f} MiB")
    if lighting_modes:
        print("Lighting:", ", ".join(sorted(lighting_modes)))
    if geometry_modes:
        print("Geometry:", ", ".join(sorted(geometry_modes)))
    if actor_frames:
        print(f"Skinned actor poses: {actor_frames}/{len(times)}")
    if probe_settings:
        print("DDGI (probe budget, multi-bounce):", sorted(probe_settings))
    for label, (_, samples) in pass_samples.items():
        if samples:
            print(f"{label} GPU mean {sum(samples)/len(samples):.3f} ms, "
                  f"P99 {p99(samples):.3f} ms ({len(samples)/len(times):.2%} coverage)")
    if undisplayed is not None:
        print(f"Undisplayed drawables before first presentation: {undisplayed}")
    for serial, (culling, tile_ms) in sorted(first_slots.items()):
        print(f"GPU submission {serial}: Culling {culling:.4f} ms, TileDeferred {tile_ms:.4f} ms")
    print(f"Dropped drawables after first presentation: {dropped}")
    checks = {
        "presentation": dropped == 0,
        "duration": elapsed >= (prefix_seconds or (30 if short else 3600)),
        "ddgi": traces >= .99 * len(times),
        "reconstruction": resolved == metalfx * len(times),
        "tlas": builds == 1 and (refits == 0 if node < 0 else refits >= .95 * len(times)),
        "resolution": all(w > 0 and h > 0 and x >= .55*w-1 and y >= .55*h-1
                          for x, y, w, h in extents),
        "average": fps >= 59.5,
        "tail": end_fps >= 59.5,
        "low": low >= 58,
        "stalls": slow < .0001,
        "thermal": min(thermal) >= 0 and max(thermal) < 3,
        "gpu": coverage >= .99 and p99(gpu) <= 16,
        "memory": min(memory) > 0 and max(memory) <= 2048,
    }
    if fixed_1080p or input_720p:
        expected = (1280, 720) if input_720p else (1440, 810)
        checks["fixed_1080p"] = (tile, metalfx, dynamic) == (1, 1, 0) and extents == {
            (*expected, 1920, 1080)}
    if sustained:
        # Slide one presentation at a time, including startup and the final frame.
        worst_span = max((times[i] - times[i-600] for i in range(600, len(times))), default=None)
        minimum = 600 / worst_span if worst_span else 0
        print(f"Minimum over 600 consecutive intervals: {minimum:.3f} FPS")
        checks.update(
            rolling=minimum >= 59.5,
            runtime_memory=start < len(memory) and max(memory[start:]) < 1024,
            actor=actor_frames == len(times),
            lighting=lighting_modes == {"specialized"},
            geometry=geometry_modes == {"object bounds (compact)"},
            probes=probe_settings == {(32, 1)},
            tile_coverage=len(pass_samples["TileDeferred"][1]) >= .99 * len(times),
        )
    failures = [key for key, ok in checks.items() if not ok]
    passed = "SHORT PASS (30s only)" if short else "PASS (numeric checks only)"
    if prefix_seconds:
        passed = f"PREFIX PASS ({prefix_seconds}s only)"
    print("FAIL: " + ", ".join(failures) if failures else passed)
    return int(bool(failures))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv")
    scale = parser.add_mutually_exclusive_group()
    scale.add_argument("--720p", action="store_true", dest="input_720p",
                       help="Require fixed 1280x720 input and 1920x1080 Tile MetalFX output")
    scale.add_argument("--fixed-1080p", action="store_true",
                        help="Require fixed 1440x810 input and 1920x1080 Tile MetalFX output")
    parser.add_argument("--short", action="store_true", help="30-second screening only, never a soak pass")
    parser.add_argument("--sustained", action="store_true",
                        help="Check HMobile quality flags, rolling FPS and runtime footprint with --720p")
    args = parser.parse_args()
    try:
        raise SystemExit(report(args.csv, args.fixed_1080p, args.short, args.input_720p, args.sustained))
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.error(str(error))
