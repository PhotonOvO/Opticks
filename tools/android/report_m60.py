"""Audit one captured Android run without replacing the original SurfaceFlinger result."""
import argparse
import csv
import json
import math
import re
from bisect import bisect_left
from pathlib import Path

from m60 import correlate, frame_metrics, match_timestamp, save, score


def distribution(values):
    values = sorted(values)
    if not values:
        return {"samples": 0}
    return {"samples": len(values),
            **{f"p{p}": values[math.ceil(p / 100 * len(values)) - 1] for p in (50, 95, 99)}}


def audit(root, duration, period, destination):
    raw = (root / "renderer.log").read_text(encoding="utf-8", errors="replace")
    if (root / "timings.log").exists():
        raw += "\n" + (root / "timings.log").read_text(encoding="utf-8")
    with (root / "present.csv").open(newline="") as f:
        surface = [int(row["actual_present_ns"]) for row in csv.DictReader(f)]
    if not surface:
        raise ValueError("No compositor timestamps")
    pairs = [(int(i), int(t)) for i, t in re.findall(r"present_id=(\d+) actual_ns=(\d+)", raw) if int(t)]
    pairs.sort(key=lambda pair: pair[1])
    times = [t for _, t in pairs]
    start = match_timestamp(times, surface[0], period)
    if start is None:
        raise ValueError("No matching application timestamp at the start")
    end = bisect_left(times, times[start] + duration * 10**9)
    if end == len(times):
        raise ValueError("Incomplete application timestamp interval")
    pairs = pairs[start:end + 1]
    times = times[start:end + 1]
    ids = [i for i, _ in pairs]
    if any(b != a + 1 for a, b in zip(ids, ids[1:])):
        raise ValueError("Application IDs contain a gap, reset or duplicate")
    if any(a >= b for a, b in zip(surface, surface[1:])):
        raise ValueError("Non-monotonic compositor timestamps")
    last = match_timestamp(surface, times[-1], period)
    observed = surface[:last + 1 if last is not None else bisect_left(surface, times[-1])]
    matches = correlate(observed, raw, period)
    if matches["matched"] != len(observed):
        raise ValueError("Unmatched compositor timestamp")
    if len(observed) == len(ids) and not matches["complete"]:
        raise ValueError("Non-consecutive matched presentation IDs")
    result = score(times, period, duration)
    first_end = bisect_left(times, times[0] + min(300, duration) * 10**9)
    result["first_5m"] = first_end * 1e9 / (times[first_end] - times[0])
    result["change_5m_fps"] = result["last_5m"] - result["first_5m"]
    result.update(duration=duration, source="VK_GOOGLE_display_timing", first_id=ids[0], last_id=ids[-1],
                  surface_matches=matches["matched"], surface_coverage=matches["matched"] / len(ids),
                  validation_off="validation=0" in raw and "validation=1" not in raw,
                  renderer_errors=len(re.findall("validation ERROR|Android rendering failed|timing query result=", raw)))
    destination.mkdir(parents=True, exist_ok=False)
    result["metrics"] = frame_metrics(destination, times, raw, period)
    with (destination / "windows.csv").open("x", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(["start_s", "fps", "p99_ms", "max_ms"])
        for second in range(duration - 59):
            left = bisect_left(times, times[0] + second * 10**9)
            right = bisect_left(times, times[0] + (second + 60) * 10**9)
            if right == left:
                writer.writerow([second, 0, None, None])
                continue
            gaps = sorted((times[i + 1] - times[i]) / 1e6 for i in range(left, right))
            writer.writerow([second, (right - left) * 1e9 / (times[right] - times[left]),
                             gaps[math.ceil(.99 * len(gaps)) - 1], gaps[-1]])
    # Only include samples in this interval. The GPU profile refers to a retired
    # slot and cannot be joined by the order in which log messages arrive.
    frames = {int(f) for i, f in re.findall(r"serial=(\d+) frame_id=(\d+)", raw) if ids[0] <= int(i) <= ids[-1]}
    passes = {}
    for frame, name, cpu, gpu in re.findall(r"profile=(\d+) pass=(\S+) cpu_ms=([0-9.]+) gpu_ms=([0-9.-]+)", raw):
        if int(frame) not in frames:
            continue
        entry = passes.setdefault(name, {"cpu_ms": [], "gpu_ms": []})
        entry["cpu_ms"].append(float(cpu))
        if float(gpu) >= 0:
            entry["gpu_ms"].append(float(gpu))
    # Paired boundary samples from retired pools. Never add them to the
    # regular pass totals: a tiler may defer work across a subpass boundary.
    samples = {int(f): (float(g), float(l), int(n or 1)) for f, g, l, n in re.findall(
        r"phase_frame=(\d+) pass=TileDeferred surface_ms=([0-9.]+) lighting_ms=([0-9.]+)(?: repeats=(\d+))?", raw)
        if int(f) in frames}
    phases = [(g, l) for g, l, n in samples.values() if n == 1]
    doubled = {f for f, (_, _, n) in samples.items() if n == 2}
    counts = {int(f): (int(g), int(l)) for f, g, l in re.findall(
        r"fragment_frame=(\d+) surface=(\d+) lighting=(\d+)", raw)
        if int(f) in frames and int(l) > 0}
    estimates = []
    for f in sorted(doubled):
        if not all(i in samples and i in counts for i in (f-1, f, f+1)):
            continue
        if samples[f-1][2] != 1 or samples[f+1][2] != 1:
            continue
        if abs(counts[f][1] / (counts[f-1][1] + counts[f+1][1]) - 1) > .02:
            continue
        normal = (sum(samples[f-1][:2]) + sum(samples[f+1][:2])) * .5
        marginal = sum(samples[f][:2]) - normal
        estimates.append((normal - marginal, marginal))
    if estimates:
        result["tile_estimate_ms"] = {
            "Surface and shared": distribution([g for g, _ in estimates]),
            "Lighting marginal": distribution([l for _, l in estimates]),
        }
    if phases:
        result["tile_boundary_ms"] = {
            "GBuffer": distribution([g for g, _ in phases]),
            "Deferred Lighting": distribution([l for _, l in phases]),
            "Paired total": distribution([g+l for g, l in phases]),
        }
    fragments = [pair for f, pair in counts.items() if f not in doubled]
    if fragments:
        result["fragment_invocations"] = {
            "surface": distribution([g for g, _ in fragments]),
            "lighting": distribution([l for _, l in fragments]),
            "ratio": distribution([g/l for g, l in fragments]),
        }
    # Each counter covers the preceding 300 records. Only count whole windows.
    windows = []
    for rendered, requested, frame in re.findall(
            r"csm rendered=(\d+) requested=(\d+) end=(\d+)", raw):
        if all(i in frames for i in range(int(frame) - 299, int(frame) + 1)):
            windows.append((int(rendered), int(requested)))
    result["csm_samples"] = dict(rendered=sum(x for x, _ in windows),
                                 requested=sum(y for _, y in windows))
    result["samples_by_pass"] = {name: {k: distribution(v) for k, v in entry.items()}
                                 for name, entry in passes.items()}
    with (destination / "culling.csv").open("x", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(["frame_id", "total", "visible", "frustum", "occlusion", "lod", "saved_indices",
                         "actors", "actor_visible"])
        actor_samples = []
        for row in re.findall(r"profile=(\d+) cull total=(\d+) visible=(\d+) frustum=(\d+) occlusion=(\d+)"
                              r"(?: lod=(\d+) saved_indices=(\d+))?(?: actors=(\d+) actor_visible=(\d+))?", raw):
            if int(row[0]) in frames:
                writer.writerow(row)
                if row[7]:
                    actor_samples.append((int(row[7]), int(row[8])))
        if actor_samples:
            result["actor_samples"] = dict(count=len(actor_samples),
                                           present=sum(n > 0 for n, _ in actor_samples),
                                           visible=sum(v > 0 for _, v in actor_samples))
    thermal = (root / "thermal.txt").read_text(encoding="utf-8", errors="replace")
    result["thermal_status"] = [int(t) for t in re.findall(r"Thermal Status:\s*(\d+)", thermal)]
    result["battery_celsius"] = [int(t) / 10 for t in re.findall(r"(?m)^\s*temperature:\s*(-?\d+)", thermal)]
    result["pss_kib"] = [int(x) for x in re.findall(r"TOTAL PSS:\s*(\d+)", thermal)]
    result["graphics_kib"] = [int(x) for x in re.findall(r"(?m)^\s*Graphics:\s*(\d+)", thermal)]
    result["render_extents"] = sorted({size for frame, size in re.findall(
        r"frame=(\d+) elapsed=[0-9.]+ render=(\d+x\d+)", raw) if ids[0] <= int(frame) <= ids[-1]})
    modes = set(re.findall(r"resolve=(sgsr2|taau) vectors=(\w+) visualize=([01])", raw))
    if len(modes) > 1:
        raise ValueError("Multiple resolve modes in one capture")
    if modes:
        mode, vectors, visualize = modes.pop()
        if visualize != "0":
            raise ValueError("Motion visualization is not a normal playback capture")
        result["temporal_resolve"] = mode
        result["motion_format"] = vectors
    result["late_frames"] = round(result["late_ratio"] * (len(ids) - 1))
    result["installed"] = json.loads((root / "installed.json").read_text(encoding="utf-8"))
    save(destination / "audit.json", result)
    with (destination / "report.md").open("x", encoding="utf-8") as f:
        def line(text=""):
            print(text, file=f)

        line("# M60 呈现时间复核")
        if windows:
            sample = result["csm_samples"]
            line()
            line(f"完整的 300 帧窗口内，CSM 重绘 {sample['rendered']} / {sample['requested']} 层。")
        line()
        line(f"采集时长 {duration} 秒。设备记录的呈现 ID 从 {ids[0]} 到 {ids[-1]}。"
             f"合成器匹配 {matches['matched']} / {len(ids)}。")
        line()
        line(f"APK SHA-256 为 \x60{result['installed'].get('sha256', '未知')}\x60。")
        line()
        line("| 统计量 | 实测 |")
        line("| --- | ---: |")
        line(f"| 平均 FPS | {result['fps']:.3f} |")
        line(f"| 最慢 1% 帧的等效 FPS | {result['one_percent_low']:.3f} |")
        if duration >= 1200:
            line(f"| 首 10 分钟 FPS | {result['first_10m']:.3f} |")
            line(f"| 尾 10 分钟 FPS | {result['last_10m']:.3f} |")
        if duration >= 300:
            line(f"| 首 5 分钟 FPS | {result['first_5m']:.3f} |")
            line(f"| 尾 5 分钟 FPS | {result['last_5m']:.3f} |")
        line(f"| 最差 60 秒 FPS | {result['worst_60s']:.3f} |")
        line(f"| 最差窗口开始秒数 | {result['worst_start_s']} |")
        line(f"| P99 帧间隔 ms | {result['p99_ms']:.3f} |")
        line(f"| 最长间隔 ms | {result['max_ms']:.3f} |")
        line(f"| 超过 1.5 个目标周期 | {result['late_frames']} 帧（{result['late_ratio']:.5%}） |")
        line()
        if "temporal_resolve" in result:
            line(f"时域重建 {result['temporal_resolve']}，运动向量 {result['motion_format']}。")
            line()
        if result["render_extents"]:
            line("采样到的内部分辨率为 " + "、".join(result["render_extents"]) + "。")
            line()
        if "actor_samples" in result:
            actor = result["actor_samples"]
            line(f"角色进入剔除流程 {actor['present']} / {actor['count']} 次，"
                 f"其中 {actor['visible']} 次在视野内且未被遮挡剔除。")
            line()
        for key, label in (("thermal_status", "系统热状态"), ("battery_celsius", "电池温度（℃）"),
                           ("pss_kib", "应用 PSS（KiB）"), ("graphics_kib", "Graphics（KiB）")):
            values = result[key]
            if values:
                line(f"- {label}首样本 {values[0]}，末样本 {values[-1]}，峰值 {max(values)}")
        line()
        line("## 计时分布")
        line()
        line("CPU 记录耗时包含帧槽与显示等待。GPU 跨度取首尾有效查询时间差。"
             "通道行使用周期采样，融合的局部阶段合并计时。")
        line()
        line("| 指标（ms） | 样本数 | P50 | P95 | P99 |")
        line("| --- | ---: | ---: | ---: | ---: |")
        for name, metric in result["metrics"].items():
            if metric["count"]:
                line(f"| {name} | {metric['count']} | {metric['p50']:.3f} | {metric['p95']:.3f} | {metric['p99']:.3f} |")
        for name, entry in result["samples_by_pass"].items():
            metric = entry["gpu_ms"]
            if metric["samples"]:
                line(f"| GPU {name} | {metric['samples']} | {metric['p50']:.3f} | {metric['p95']:.3f} | {metric['p99']:.3f} |")
        line()
        if "tile_boundary_ms" in result:
            line("## Tile Deferred 子通道时间戳")
            line()
            line("移动 GPU 可延迟或分块执行。边界时间仅供诊断，不能当作两个阶段的独占耗时。")
            line()
            line("| 区间（ms） | 样本数 | P50 | P95 | P99 |")
            line("| --- | ---: | ---: | ---: | ---: |")
            for name, m in result["tile_boundary_ms"].items():
                line(f"| {name} | {m['samples']} | {m['p50']:.3f} | {m['p95']:.3f} | {m['p99']:.3f} |")
            line()
        if "tile_estimate_ms" in result:
            line("## 相邻帧光照重放估算")
            line()
            line("以下为诊断模式。以相邻单次绘制的均值为参照，减去重放增加的成本后仍含共享开销。")
            for name, m in result["tile_estimate_ms"].items():
                line(f"- {name} P50 {m['p50']:.3f} ms，P95 {m['p95']:.3f} ms，共 {m['samples']} 组。")
            line()
        if "fragment_invocations" in result:
            counts = result["fragment_invocations"]
            line(f"片元调用中位数为 GBuffer {counts['surface']['p50']:.0f}，全屏光照 {counts['lighting']['p50']:.0f}。"
                 f"逐帧比值中位数 {counts['ratio']['p50']:.3f}，P95 为 {counts['ratio']['p95']:.3f}。"
                 "比值包含覆盖率、辅助调用及裁剪影响，不能直接换算 Early-Z 拒绝率。")
            line()
        line("此表只复核该次运行。热状态、逐帧记录、滑动窗口和可见性样本见同目录证据。"
             "需另行核查画质、恢复行为、驱动带宽计数器和重复运行。")

    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("capture", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--seconds", type=int, default=3600)
    parser.add_argument("--period-ns", type=int, required=True)
    args = parser.parse_args()
    report = audit(args.capture, args.seconds, args.period_ns, args.destination)
    print({k: report[k] for k in ("source", "duration", "frames", "fps", "worst_60s", "p99_ms", "surface_coverage")})
