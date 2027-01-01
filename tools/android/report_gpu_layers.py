"""Generate a standalone HTML comparison of Opticks GPU layer captures."""
import argparse
import json
from html import escape
from pathlib import Path

CSS = """
body{max-width:1250px;margin:auto;background:#f4f6fa;color:#16273d;font:15px/1.65 system-ui;padding:3vw}
h1{font-size:30px;line-height:1.3}h2{margin-top:2em}h3{margin-top:1.6em}
section{background:white;border:1px solid #d8e1ee;border-radius:12px;padding:0 2em 2em;margin:1em 0}
div{overflow:auto}table{width:100%;border-collapse:collapse;font:14px/1.5 system-ui;font-variant-numeric:tabular-nums}
td,th{padding:.5em .65em;white-space:nowrap;text-align:right;border-bottom:1px solid #d9e1ea}
td:first-child,th:first-child{text-align:left}th{background:#edf4f9}p,small{color:#53677f}
b,a{color:#006c66}summary{cursor:pointer;font-weight:600;padding:12px 0}
nav{display:flex;gap:18px;flex-wrap:wrap}nav a{font-weight:600}
aside{background:#163149;color:#fff;padding:18px 22px;border-radius:12px;margin:14px 0}
aside b{color:#72dfc4}aside small{color:#bbd6ef}
@media(max-width:600px){section{padding:0 12px 12px}h1{font-size:24px}h2{margin-top:1em}body{font-size:14px}}
"""


def e(value):
    if isinstance(value, float):
        return f"{value:,.3f}"
    return escape(str(value)) if value is not None else "—"


def labels(counts):
    return "、".join(f"{e(k)} × {v}" for k, v in counts.items()) or "—"


def table(headers, rows):
    head = "".join(f"<th>{e(h)}</th>" for h in headers)
    body = "".join("<tr>" + "".join(f"<td>{e(v)}</td>" for v in row) + "</tr>" for row in rows)
    return f"<div><table><thead><tr>{head}</tr></thead><tbody>{body}</tbody></table></div>"


def timings(rows):
    return table(["项目", "样本数", "P50", "P95", "P99", "均值"],
                 ([name, v["n"], *(v.get(p) for p in ("p50", "p95", "p99", "mean"))]
                  for name, v in rows))


def peak_table(l4):
    keys = ["CSMShadow", "Culling", "TileDeferred", "AOPass", "TAAResolvePass"]
    return table(["帧号", "GPU", "呈现间隔", *keys],
                 ([frame["frame_id"], frame["gpu_ms"], frame["present_ms"],
                   *(frame["pass_ms"].get(k) for k in keys)] for frame in l4["slowest_frames"]))


def counter_tables(data):
    metrics = data["metrics"]
    period = data["period_ms"]
    status = {"zero_only": "全零，待验证", "unavailable": "暂不可用", "invalid": "数据异常",
              "definition_warning": "定义警告，仅看趋势", "fallback_clock": "最高频率回退",
              "measured": "有读数"}
    priority = ("LRZ Pixels Killed", "% LRZ Busy", "LRZ Prims Killed", "% Vertex Fetch Stall",
                "% Texture Fetch Stall", "% Stalled on System Memory", "% Shaders Busy",
                "% Shaders Stalled", "% Wave Context Occupancy", "% Shader ALU Capacity Utilized",
                "Read Total (Bytes/sec)", "Write Total (Bytes/sec)", "Vertex Memory Read (Bytes/Second)",
                "Texture Memory Read BW (Bytes/Second)", "SP Memory Read (Bytes/Second)")

    def row(name):
        metric = metrics[name]
        scale = 1
        label = name
        if name.endswith(("(Bytes/sec)", "(Bytes/Second)")):
            scale = 1e9
            label = name.rsplit(" (", 1)[0] + " · GB/s"
        elif name in ("LRZ Pixels Killed", "LRZ Prims Killed"):
            label += f" / {period} ms"
        return [metric["id"], label, metric["n"], metric.get("rejected", 0),
                *(metric[k] / scale if k in metric else None for k in ("p50", "p95")),
                status[metric["status"]]]

    headers = ["ID", "指标", "有效窗口", "异常窗口", "P50", "P95", "状态"]
    warnings = " ".join(data["warnings"])
    return (f"<h4>{e(data['version'])} · 全设备实时采样 · 镜头 {e(data['pose'])} s</h4>"
            f"<p>分组采集 {len(metrics)} 项，其中 {data['nonzero']} 项有非零读数。每 {period} ms 采样，"
            "每组排除首个窗口。数据包含其他进程和全部 Pass，不能单独归因于 Opaque MDI。"
            "各项百分比的分母不同。带宽统计只覆盖 GPU 侧。</p>"
            f"<p>{e(warnings)}</p>"
            + table(headers, (row(k) for k in priority if k in metrics))
            + "<details><summary>全部硬件指标</summary>"
            + table(headers, (row(k) for k in sorted(metrics, key=lambda k: metrics[k]["id"])))
            + "</details>")


def opaque_comparison(reports):
    rows = []
    for report in reports:
        hw = report["L3"].get("sdpcli")
        work = report["L2"]["scopes"].get("OpaqueMDI")
        if not hw or not work:
            continue
        def median(name, scale=1):
            metric = hw["metrics"].get(name, {})
            if metric.get("status") == "measured":
                return metric["p50"] / scale
            return None
        event = report["L3"]["turnip"].get("event_ms", {}).get("fragmentOpaqueMain", {})
        rows.append([hw["pose"], report["L4"]["gpu_ms"]["p95"], event.get("p50"),
                     work["vs"]["p50"] / 1e6, work["fs"]["p50"] / 1e6,
                     median("% Vertex Fetch Stall"), median("Vertex Memory Read (Bytes/Second)", 1e9),
                     median("LRZ Pixels Killed", 1e6), hw["period_ms"]])
    if not rows:
        return ""
    return ("<h2>Opaque MDI 与全设备负载</h2>"
            + table(["镜头 (s)", "整帧 P95 (ms)", "MDI P50 (ms)", "MDI VS (百万)", "MDI FS (百万)",
                     "顶点等待 %", "顶点读 GB/s", "LRZ 剔除像素 (百万)", "窗口 ms"], rows)
            + "<p>VS、FS 为 Opaque MDI 每采样帧的调用量中位数。最后四列来自独立的全设备采集轮，"
              "LRZ 计数按采样窗口累计。对比同镜头下的版本时，请保持窗口长度一致。</p>")


def section(report, number):
    l1, l2, l3, l4 = (report[f"L{i}"] for i in range(1, 5))
    tu, kgsl = l3["turnip"], l3["kgsl"]
    device = l1.get("device") or []
    exe = l1.get("executables", {})
    event = tu.get("event_ms", {})
    match = tu.get("shader_matches", {})
    title = f"镜头 {report['pose']} s" if "pose" in report else f"采集 {number+1}"
    text = [f"<section id='run{number}'><h2>{e(title)}</h2><p>{e(' · '.join(device[1:3]))}</p>",
            "<h3>L4　整帧与呈现间隔 · ms</h3>",
            timings([("整帧 GPU", l4["gpu_ms"]), ("呈现间隔", l4["present_ms"])]),
            f"<p>GPU 超过 16.67 ms 共 {l4['gpu_over_budget']} 帧。呈现间隔超过 25 ms 共 "
            f"{l4['present_over_25ms']} 次，缺失间隔 {l4['missing_intervals']} 个。"
            + ("计时来自独立运行。" if "timing" in report["sources"] else "与诊断共用同一轮计时。") + "</p>"]
    if l4.get("slowest_frames"):
        text += ["<details><summary>最慢帧与同帧阶段时间 · ms</summary>", peak_table(l4), "</details>"]
    passes = sorted(l4["pass_ms"].items(), key=lambda item: -item[1]["mean"])
    text += ["<details><summary>全部 Pass 和慢帧分布</summary>", timings(passes),
             "<p>仅看整帧 GPU 耗时达到 P95 的帧</p>", timings(l4["pass_at_slow_frames_ms"].items()), "</details>",
             "<h3>L3　硬件计数器与驱动事件</h3>",
             f"<p>KGSL <b>{e(kgsl['status'])}</b>　SP 槽位 {e(kgsl.get('sp_slots'))}　"
             f"阶段 {e(kgsl.get('stage'))}　errno {e(kgsl.get('errno'))}</p>"]
    if kgsl["status"] == "permission_denied":
        text.append("<p>KGSL 直接读取被拒绝。官方 CLI 的采集结果单独验证。</p>")
    if "sdpcli" in l3:
        text.append(counter_tables(l3["sdpcli"]))
    if kgsl.get("device_wide_delta"):
        text += ["<p>独立探测窗口中的全设备增量，包含其他进程。</p>",
                 table(["计数器", "增量"], kgsl["device_wide_delta"].items())]
    if tu:
        text += [f"<p>Turnip 主渲染过程 {labels(tu['modes'])}，缺失 {tu['missing']}。"
                 f"驱动选择依据 {labels(tu['mode_reasons'])}。<br>布局 {labels(tu['layout'])}。"
                 f"LRZ 关闭原因 {labels(tu['lrz_disable'])}。"
                 f"结束状态 {labels(tu.get('lrz_status', {}))}，"
                 f"关闭时的 draw 计数 {labels(tu.get('lrz_disabled_at_draw', {}))}。"
                 f"<br>SYSMEM 绘制顺序 {labels(tu.get('draw_orders', {}))}。</p>",
                 "<p>以下时长来自 GPU 事件，单位为 ms。每条绘制包含完整的图形管线工作。"
                 "嵌套事件存在重叠，分位数不能相加。着色器按 ISA 哈希匹配。</p>"]
        order = sorted(event, key=lambda k: -event[k]["mean"])
        text.append(table(["事件 / 片元或计算入口", "样本", "P50", "P95", "P99", "VS", "FS / CS"],
                          ([k, event[k]["n"], event[k]["p50"], event[k]["p95"], event[k]["p99"],
                            ", ".join(match.get(k+".VS", [])), ", ".join(match.get(k, []))] for k in order)))
    text += ["<h3>L2　工作量 · 每个采样帧的中位数</h3>",
             f"<p>周期 {l2['period']} 帧，预计采样 {l2['expected']} 帧，读取失败 {l2['read_errors']} 帧。"
             "FS 调用包含执行后被丢弃的片元，不能直接当作可见像素数。</p>"]
    keys = ("ia_vertices", "ia_primitives", "vs", "clip_in", "clip_out", "fs", "cs")
    text.append(table(["范围", "样本", "IA 顶点", "IA 图元", "VS", "裁剪输入", "裁剪输出", "FS", "CS"],
                      ([k, v["fs"]["n"], *(f"{v[key]['p50']:,.1f}".removesuffix(".0") for key in keys)]
                       for k, v in l2["scopes"].items())))
    text += [f"<h3>L1　编译产物 · {len(exe)} 个 Executable</h3>",
             f"<p>导出错误 {len(l1.get('errors', []))} 条。Wave 是编译器并发上限。"
             "SS 和 SY 是驱动静态估算的等待周期。STP、LDP 是私有内存指令数。</p>"]
    fields = ("Registers used", "Max Waves Per Core", "Instruction Count", "Estimated cycles stalled on SS",
              "Estimated cycles stalled on SY", "STP Count", "LDP Count")
    def isa_rows(items):
        return table(["ID", "入口", "阶段", "子组", "寄存器", "Wave", "指令", "SS", "SY", "STP", "LDP"],
                     ([k, v["entry"], v["stage"], v["subgroup"], *(v["stats"].get(f) for f in fields)]
                      for k, v in items))
    active = {i for group in match.values() for i in group}
    text += [isa_rows((k, v) for k, v in exe.items() if k in active),
             "<details><summary>全部可执行程序</summary>", isa_rows(exe.items()), "</details></section>"]
    return "".join(text)


def render(reports):
    head = ("<!doctype html><html lang='zh-CN'><meta charset='utf-8'>"
            "<meta name='viewport' content='width=device-width,initial-scale=1'>"
            f"<title>Opticks · GPU 分析</title><style>{CSS}</style><body>"
            "<small>OPTICKS　/　MOBILE RENDERER</small><h1>GPU 工作量与整帧性能</h1>")
    rows, links, cards = [], [], []
    for i, report in enumerate(reports):
        l4 = report["L4"]
        t = report["L3"]["turnip"].get("event_ms", {})
        draws = ("fragmentOpaqueMain", "fragmentMdiMain", "grassBlades", "grassSurface", "fragmentHdrMain")
        label = f"{report['pose']} s" if "pose" in report else f"采集 {i+1}"
        links.append(f"<a href='#run{i}'>{e(label)} 详细数据 ↓</a>")
        names = ("不透明 MDI", "镂空 MDI", "草叶计算", "草地合成", "光照")
        times = [(t[k]["p50"], name) for k, name in zip(draws, names) if k in t]
        if len(times) == len(draws):
            value, name = max(times)
            margin = 1000/60 - l4["gpu_ms"]["p95"]
            cards.append(f"<div>{e(label)}　最耗时的主路径事件为 <b>{name}　{value:.2f} ms</b>"
                         f"　<small>GPU P95 距 60 FPS 预算余量 {margin:+.2f} ms</small></div>")
        rows.append([report.get("pose"), l4["gpu_ms"]["p95"], l4["gpu_ms"]["p99"],
                     l4["present_ms"].get("p95"), *(t.get(k, {}).get("p50") for k in draws)])
    overview = table(["镜头 (s)", "GPU P95", "GPU P99", "呈现 P95", "不透明", "镂空", "草叶计算", "草地合成", "光照"], rows)
    highlight = ("<aside>" + "".join(cards) + "</aside>") if cards else ""
    return (head + "<nav>" + "".join(links) + "</nav>" + highlight
            + "<p>单位为 ms。最右五列为单次绘制或调度的 P50，来自 Turnip 追踪。</p>"
            + overview + opaque_comparison(reports)
            + "".join(section(r, i) for i, r in enumerate(reports)) + "</body></html>")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reports", nargs="+", type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    args.out.write_text(render([json.loads(p.read_text(encoding="utf-8")) for p in args.reports]), encoding="utf-8")
