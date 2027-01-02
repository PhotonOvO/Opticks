# Android GPU 分层采集

这套工具面向 MobileRenderer 的 Bistro 短测。每个镜头默认分三次启动。可选的第四轮单独采集硬件指标，避免将导出、逐绘制查询和硬件采样开销记入验收用的整帧分布。普通启动无需打开这些选项。

| 层级 | 来源 | 结果和限制 |
| --- | --- | --- |
| L1 | `VK_KHR_pipeline_executable_properties`、可选的 `VK_EXT_pipeline_creation_feedback` | `isa/raw/index.tsv` 记录绑定关系、创建反馈、可执行程序和统计。附带 SPIR-V、NIR、IR3 汇编。SS/SY 是静态依赖估算，Wave 是编译器计算的上限。 |
| L2 | `VK_QUERY_TYPE_PIPELINE_STATISTICS` | 记录 IA 顶点、IA 图元、VS、裁剪输入输出、FS 和 CS 调用。TileDeferred 拆分草地计算、不透明 MDI、镂空 MDI、草地合成、光照。其他 Pass 独立统计。 |
| L3 | Snapdragon Profiler CLI、KGSL 公开 ioctl 和 Mesa u_trace | 单独记录全设备计数器、KGSL 直接读取结果、驱动事件与分块模式。主渲染过程记录 LRZ 关闭时的绘制计数和结束状态。 |
| L4 | GPU Timestamp 和 `VK_GOOGLE_display_timing` | 独立计时轮记录 GPU 跨度、每个 Pass 的时长和呈现间隔。按整帧 P95 筛选慢帧，再用相同帧号取各 Pass 的分布。 |

## 真机短测

采集器使用 Python 3.12 以上、adb、安卓主用户、已有的 Opticks GPU Test 独立调试包 `com.opticks.turnip` 和驱动启动器 `dev.opticks.gpulauncher`。在启动器选好 Turnip 后回到桌面。固定原生 1280×720、SGSR2、60 m 软件草地、开启抖动、关闭自适应缩放和角色动画。采集期间临时切到 60 Hz，正常退出或异常退出都会尝试恢复原设置。USB 断开或强制终止脚本后需核对设备状态。使用新的输出目录。

```powershell
python tools/android/capture_gpu_layers.py --serial $serial --out $out/pose0 --pose 0 --frames 720 --period 10 --kgsl $out/kgsl.json
python tools/android/capture_gpu_layers.py --serial $serial --out $out/pose117 --pose 117 --frames 720 --period 10 --kgsl $out/kgsl.json
python tools/android/report_gpu_layers.py $out/pose0/layers.json $out/pose117/layers.json --out $out/index.html
```

未运行下面的探测时省略 `--kgsl`。每个镜头保存独立的 ISA、detail 和 timing 目录及 `layers.json`、`index.html`。两次运行之间只匹配相同镜头下的分布。Turnip 事件中的着色器标识与 IR3 汇编头的 BLAKE3 匹配。同一二进制可对应多个 pipeline，工具保留所有候选。仅把六附件主渲染过程识别为当前 TileDeferred 布局，改变附件数后应更新识别规则。

### 跨启动画质对照

对照两种构建前，先在同一 APK 上独立启动多次，固定 117 秒镜头、关闭抖动，保留每次截图。单次亮度接近不能排除 IBL 初始化异常。恢复常规抖动后再测移动路线。

Adreno 725 上曾观测到同包、同相机、相同环境贴图在不同启动中产生不同的漫反射辐照度，镜面预过滤的部分 mip 留有大块黑色。排查时分别展开环境原图、辐照度和各级镜面反射，逐层比较相同方向。Android TileDeferred 在初始化阶段的 DFG、辐照度与各级预过滤 dispatch 之间加了计算同步。该同步不在逐帧渲染路径上。

### 完整移动路线

```powershell
python tools/android/capture_gpu_layers.py --serial $serial --out $out/motion --route
```

`--route` 只启动一次独立计时，按实际时间移动相机，角色随场景时间播放。默认预热 120 帧后测 7200 帧，在 60 Hz 下约为一圈。可用 `--frames` 选择 180 到 7200 帧。实际播放时间以日志为准。硬件采样和固定机位另跑。

检查 `motion/route/data.json` 中的 `L4.slowest_frames`，它列出整帧 GPU 耗时最长的十帧，含同一帧号的阶段耗时和呈现间隔。缺失的呈现间隔为 null，不会用前后帧插值。结合 `frame.log` 和 `log.txt` 中的静态 CSM 刷新计数排查低频尖峰。GPU 超预算与呈现掉帧分开统计。

### 对齐移动镜头的计时、工作量和硬件采样

启用 `MGIP_FRAME_TRACE` 的移动回放包支持 `--route-start 0..119`。偏移从场景时钟开始计入，包含加载尾段和预热。相机、角色和草地使用同一个时间，帧间步长仍由设备决定。保持固定镜头和没有设置偏移的常规路线不变。要记录从零开始的逐帧时钟，显式传入 `--route-start 0`。

先用正常 Turnip 版分别运行计时和统计。两次都从第 100 秒开始，便于比较第 110 秒前后的负载变化。

```powershell
python tools/android/capture_gpu_layers.py --serial $serial --out $out/time --route-start 100 --frames 1020
python tools/android/capture_gpu_layers.py --serial $serial --out $out/work --route-start 100 --frames 1020 --workload --period 1
python tools/android/route_pressure.py $out/time/route --frames 1020
python tools/android/route_pressure.py $out/work/route --frames 1020
```

第三轮需要下文的时钟跟踪版 Turnip、本地 QProfiler 采样器和哈希匹配的 ISA 索引。等待硬件采样启动的时间更长，可以稍早开始。使用原始 Opaque 绘制顺序且关闭轮换实验。

```powershell
python tools/android/capture_qp.py --serial $serial --out $out/hardware --sampler "$out/sample_qprofiler" --sdk "$sdk" --route-start 99 --count 10800
python tools/android/route_pressure.py $out/hardware --isa "$out/isa/raw/index.tsv"
```

每次运行分别生成 `route_frames.csv` 和 `route_info.json`。用 `phase` 比较同一路段，跨 120 秒时保留连续的 `elapsed`。不同轮次的帧号不可直接相连。仅用独立计时轮的整帧数据验收。统计轮的空行字段表示没有查询结果。硬件轮的 `*_net_ms` 仅扣除已观测的切出，`command_switch_ms` 包含整个命令缓冲区内观测到的切出。硬件列仅汇总完全落在 Opaque 内、且该绘制没有已知切出的读数，每帧取中位数。可按 `spread_mhz` 和实测频率进一步筛选。

`switch_min_ms` 和 `switch_max_ms` 给出整帧 GPU 计时窗口中已观察切出的上下界。`cmd_gap_ms` 是相邻顶层跟踪事件之间扣除已知切出的时间总和。事件内部仍可能存在依赖等待，不能用这个值推导 GPU 空闲率。

一次硬件采集默认要求一个连续的时钟区间。若时钟不连续，检查原始提交和采样记录，排除异常点和邻近读数。可以重复传入 `--reads 起始索引 结束索引` 指定分开的有效区间，索引从 0 开始且两端都包括。各区间独立校验，第一个读数仅作为基准。记录各区间的范围及排除原因，禁止跨区间推断缺失帧。

### 用普通 Turnip 和单项频率读数复核调频

同一回放还可以单独运行一轮频率诊断。使用开启 `MGIP_FRAME_TRACE` 的 APK、本地 QProfiler 采样器与 SDK。此轮关闭 Turnip 跟踪、ISA 导出和管线统计，仍有硬件采样开销，整帧验收另跑。下面的命令从第 102 秒开始，跳过 120 帧预热。采样线程随首批帧启动，读数覆盖范围以分析结果为准。

```powershell
python tools/android/capture_qp.py --serial $serial --out $out/clock --sampler "$out/sample_qprofiler" --sdk "$sdk" --route-start 102 --clock-frames 960 --us 2000 --count 8150
python tools/android/clock_route.py $out/clock --frames 960 --out $out/clock-analysis
```

`debug.mgip.clock_bounds=1` 仅在本轮临时启用。提交前与查询回读后各记一次 `CLOCK_BOOTTIME`，按帧号和提交令牌配对。两个时刻可以跨越多帧，不能当成 GPU 开始和结束时间。分析输出保留全部选中帧，包含频率无法判断的帧。

* `clock_status=stable` 要求覆盖整个外部区间的读数极差不超过 3 MHz。区间超过 100 ms、单次采样跨度超过 6 ms、数据缺失或出现零读数时单独标记。采样均值无法排除更短的频率变化。
* `median_status=bounded` 表示将实测 GPU 时长放到这个区间的所有可能位置，完整落入其中的读数中位数极差不超过 3 MHz。允许时长上下浮动 100 μs，读数两侧各留 30 μs，每种位置至少 3 个完整读数。这仅约束读数中位数，可能包含调频、空闲和其他上下文的工作。按两轮中位数范围分组时同时报告总帧数、可配对数和无法分类的帧数。

### 将 GPU 切出和 Android 系统合成对齐

在 QProfiler 硬件轮加入 `--perfetto-ms` 同步录制系统图形事件。此参数只改变诊断轮。普通帧率验收继续单独运行，避免采样干扰。下面的命令针对预旋转直写包，有独立 Present 的版本使用 `--post`。

```powershell
python tools/android/capture_qp.py --serial $serial --out $out/surface --sampler "$out/sample_qprofiler" --sdk $sdk --route-start 103 --count 9600 --perfetto-ms 17500
python tools/android/route_pressure.py $out/surface --isa $index --direct-post
python tools/android/surface_switches.py $out/surface --processor $traceProcessor --window 109 120 --tail-radius-ms 200 --out $out/surface/matches.json
```

`$traceProcessor` 指向支持 `query --format csv` 的 Perfetto trace_processor_shell。保留同一轮的 `trace.pftrace`、`log.txt`、`trace.txt`、`qp.csv` 和 route_pressure 的输出。脚本重新核对 KGSL 提交与命令序号，要求单个连续时钟区间，仅选择时间窗与应用图层事件共同覆盖的完整命令。没有完整覆盖的帧不能作为无切出的样本。

一次匹配需要同一渲染线程上的应用图层、flush、提交和唯一的完成栅栏标记。只有切出起止加上时钟误差余量都落在提交至栅栏完成之间，才计入对应的显示合成或区域采样。结果中 `aligned` 是原始时钟，`minus8` 和 `plus8` 将相同切出区间平移 8 ms 作为对照。跨命令边界的切出不参与匹配，所以完整事件总时长与逐帧已知切出下界可能不同。

匹配只证明时间重叠。系统可能使用不同的跟踪标签，缺失图层或栅栏信息时不能判断请求者。无匹配也可能是证据不完整，可同时检查 `region_draws`、`windows`、`display_frames_by_gpu_composition` 和原始轨迹。

### 同一 APK 的系统栏对照

在 Android 11 以上，给 `build_m60.ps1` 增加 `-ImmersivePlayback` 可选用 `com.opticks.playback.PlaybackActivity`，默认构建依旧使用 `android.app.NativeActivity`。前者继承 NativeActivity，窗口获得焦点时请求隐藏系统栏，允许从屏幕边缘滑动短暂显示。此开关只影响回放应用窗口，不改变系统设置。该打包选项本身不提供 Turnip。

在使用相同 Activity 的独立 Turnip 测试包中，`capture_gpu_layers.py` 和 `capture_qp.py` 都可以用 `--playback-bars default` 保留原始窗口行为，用 `--playback-bars hidden` 开启全屏。两次运行使用同一个 APK。未传参数时仍启动普通 NativeActivity。将此处的命令用于已集成驱动选择的测试包，原生 Android 回放的手动启动方法见 M60.md。

```powershell
python tools/android/capture_gpu_layers.py --serial $serial --out $out/window0 --playback-bars default --route-start 102 --frames 960
python tools/android/capture_gpu_layers.py --serial $serial --out $out/window1 --playback-bars hidden --route-start 102 --frames 960
python tools/android/capture_gpu_layers.py --serial $serial --out $out/window2 --playback-bars scene --route-start 102 --frames 960
```

`scene` 只用于分离系统合成开销。它沿用沉浸模式，让 16:9 的 SurfaceView 接收 Vulkan 输出，静态父窗口保留黑边。比较 `default` 与 `hidden` 可以检查系统栏的影响，比较 `hidden` 与 `scene` 可以检查分层的影响。两个采集脚本都支持该参数。测试包需要包含新版 PlaybackActivity。采集会检查 1280 × 720 缓冲和唯一的 BLAST 子图层，并保存 `scene-layers.txt`。分屏、小窗或系统图层命名不同可能导致检查失败。

Perfetto 分析的 `summary.layers` 把 `region` 和 `display` 分别按窗口、子图层或两者共同参与绘制计数。后缀 `window` 代表父窗口，`surface` 代表游戏子图层，`both` 表示两者都参与了同一次绘制。未分层时窗口本身承载游戏画面。即使区域采样只读取静态窗口，系统仍可能每帧用 GPU 合成游戏画面。请同时核对有效画面首尾行，缩放器对黑边交界的过滤可能不同。

核对窗口、实际交换链尺寸、视口、输出方向和场景截图。系统栏是否隐藏不等于系统停止采样图层。需要结合 Perfetto 的 DrawLayer 记录、区域采样次数、切出区间和独立计时结果判定。

### 60 Hz 提交时刻实验

用含逐绘制切出快照的 Turnip 采集时，`surface_switches.py` 会在同一时钟区间内对照逐绘制和仅 RenderPass 末端两套记录。`draw_only` 列出只有逐绘制快照能保留的切出，`draw_only_ms` 汇总时长。它们已经包含在总切出时间内。仅有 RenderPass 快照的包无法验证这一差异。

可选的 `--tail-radius-ms 200` 在共同覆盖的帧中计算 GPU P95。每个达到 P95 的帧与附近低于 P95 的帧配对，要求两帧命令各有至少两次频率读数，合并频率极差不超过 3 MHz。先选相机时间最接近的帧对，每帧最多使用一次。没有切出或没有 Opaque 内部读数的帧同样可以入选。

`summary.tail_controls.pairs` 记录慢帧和对照帧编号。`region_hits` 分别统计两侧有多少帧发生过与区域采样窗口匹配的切出。`mean_delta_ms` 是慢帧减对照帧的配对均值，`gpu = switch + residual`。只把 `region`、`display`、`unmatched` 和 `ambiguous` 计入切出，`region_minus8` 与 `region_plus8` 是人为平移 8 ms 的对照。时间窗口吻合只表明存在关联，不能由此确认是哪一个 GPU 上下文抢占了应用。先检查 `trace_issues`、有效配对数量和快照粒度，再跨轮次比较。

在带 `MGIP_FRAME_TRACE` 的 Android 播放包中，`--submit-phase-us` 选择相对屏幕刷新的提交偏移，单位为微秒。默认值 0 关闭实验。下面的 8100 是本机实验值，其他设备要先测量显示合成窗口。

```powershell
python tools/android/capture_gpu_layers.py --serial $serial --out $out/normal --route-start 102 --frames 960
python tools/android/capture_gpu_layers.py --serial $serial --out $out/phased --route-start 102 --frames 960 --submit-phase-us 8100
```

播放器使用最近的实际呈现时间预测下一帧的显示时刻，把 CPU 提交安排在预计显示前三个刷新周期加指定偏移的位置。连续四次呈现间隔接近 60 Hz 后才允许等待。反馈缺失、过期、错过截止时刻或刷新率变化时直接提交。等待发生在主帧提交之前，单次请求最多 16 ms。手动运行可设置 `debug.mgip.submit_phase_us` 后重启应用，采集工具会自动恢复原值。

在 `frame.log` 中，`submit_phase` 后面依次是帧号、预计的呈现 ID、配置值、等待前时刻、目标时刻和等待后时刻。三个时刻均使用单调时钟纳秒，目标为 0 表示直接提交。预热后一次也没有实际安排等待的实验会报告错误。检查 `submit_phase.json` 中的有效次数、等待时间和唤醒偏差。用反向次序重复实验，检查整帧 GPU P95、P99、超预算帧与实际呈现间隔。单独给 `capture_qp.py` 传同一选项并配合 `--perfetto-ms`，用来核对频率和系统合成。

给 `surface_switches.py` 加 `--wsi-csv wsi.csv`，用同一份 Perfetto 跟踪的 NativeActivity 取图和排队记录、Turnip 命令时间戳与实际呈现 ID 核对提交时序。对第 i 帧，以下相位均相对第 i−3 帧的实测呈现时刻，单位 ms。仅当连续三个呈现间隔都在 16.2–17.1 ms 内时输出。负值表示事件发生得更早，缺帧或刷新节奏改变时相位留空。

| 字段 | 含义 |
| --- | --- |
| `acquire_end_phase_ms`、`gpu_start_phase_ms` | 取图返回与 GPU 命令开始的相位，适用于所有模式 |
| `ready_phase_ms`、`target_phase_ms`、`wake_phase_ms` | 提交前检查、计划唤醒、等待结束的相位，仅在启用提交实验时提供。直接提交没有计划唤醒时刻 |
| `wake_to_gpu_ms` | 等待结束到 GPU 命令开始的总间隔，包含后续 CPU 工作及排队 |
| `present_interval_ms`、`gpu_end_to_display_ms` | 相邻呈现间隔与命令结束到本帧显示的时间，后者不能当成端到端输入延迟 |

比较 `ready_phase_ms` 与设定的微秒偏移时先换算单位。相位以实测呈现时间为基准，运行时目标按当时可用的历史反馈预测，两者可能有偏差。分别统计进入等待的比例、GPU 实际开始时刻和独立计时轮的整帧尾部，避免把计划提交时间当成 GPU 开始执行的时间。

BLAST 可能在辅助线程上异步记录缓冲区帧号。WSI 分析只使用同一 Vulkan 线程上能完整关联的取图、排队和帧号，跳过只有辅助线程标记的帧。仍然拒绝重复帧号及多个候选 Vulkan 线程。核对 `summary.wsi_frames` 和 `summary.frames`，不要用前者筛掉独立计时中的慢帧。

#### 直接记录渲染线程耗时

普通播放包开启 `MGIP_FRAME_TRACE` 后，可独立记录 CPU 时间，不需要启用 Turnip 逐绘制跟踪或 Perfetto。

```powershell
python tools/android/capture_gpu_layers.py --serial $serial --out $out/cpu --route-start 105 --frames 960 --cpu-wsi --submit-phase-us 6200
```

去掉 `--submit-phase-us` 可测量即时提交。仅在命令指定 `--cpu-wsi` 时设置 `debug.mgip.cpu_wsi=1`，结束时恢复原值。输出在 `route/cpu_wsi.csv`。每一行用帧号关联 GPU 时间与呈现间隔，跳过预热。缺失帧、重复 ID、时钟倒退、提交等待超出记录边界或不匹配的呈现 ID 均无法通过校验。

每帧记录八个时间点。依次为播放帧开始、进入及退出取图、准备检查提交相位、进入及退出帧提交、进入及退出呈现。每次同时记录单调时钟和当前线程 CPU 时钟，呈现返回后写一行 `cpu_wsi`。表中 `acquire_ms` 和 `present_ms` 对应 Vulkan 调用，`submit_ms` 包含命令缓冲结束和队列提交，`pacing_ms` 包含相位判断、等待及该条日志的记录时间。前后帧之间单列 `between_ms`。各段的 `*_cpu_ms` 是该线程实际占用 CPU 的时间。两种时钟分开采样，极短的间隔存在计时误差。

墙钟时间减线程 CPU 时间可提示阻塞、睡眠或线程未获调度，不能直接归为 GPU 抢占。取图与上一帧的 GPU 工作可能重叠。最终仍用未启用 `--cpu-wsi` 的独立计时验证整帧收益。

### 软件草地的可见性缓冲布局

Android 的 `tilelod` 和 `tilehizlod` 回放配置可在现有构建参数上加 `-GrassBlocks`，对应 `-DMGIP_GRASS_BLOCKS=ON`。默认关闭。相机、密度、风动、投影、深度编码和覆盖率计算不变。

开启后每 8×4 个像素占 32 个连续的 32 位字，按块内行优先排列。宽和高分别向上补齐到 8 和 4 的整数倍，1280×720 无额外存储。清零从包含首个有效扫描行的块行开始，草叶写入和合成仍使用真实边界。扫描线的次轴区间只在进入像素循环前裁一次。计算着色器和合成着色器共用 `grassBlockIndex`。

先运行 `grass_visibility_tests` 检查边界块、地址唯一性和清零起点。真机对照时同时看 `grassClear_net_ms`、`grassBlades_net_ms`、`grassSurface_net_ms` 与整帧分位数。比较原始草地数据需按各自的布局还原相同坐标的 32 位可见性字，只检查合成裁剪区域。回读、硬件采样及正常计时应分开运行。

### 对照两次独立运行的频率和等待

给两个硬件目录分别生成路线数据。标准 M60 后处理布局可以带 `--post`，按跟踪中的 16 个事件校验 AO 到交换链复制的顺序，并记录通道内观察到的切出。其他布局去掉此参数。两次使用相同设备、场景、分辨率、相机路线和采样指标，分别提供匹配实际执行程序的 ISA 索引。

```powershell
python tools/android/route_pressure.py $baseline --isa $baselineIndex --post
python tools/android/route_pressure.py $candidate --isa $candidateIndex --post
python tools/android/compare_route_pressure.py $baseline $candidate --window 109 120 --out $out/compare
```

`pairs.csv` 记录原始帧号、相机时间、频率与候选版减去基线的差值。`comparison.json` 中的三个集合按以下条件逐步筛选。

1. `matched` 在同一圈内取左闭右开的场景时间段，双方互为最近帧，时间差不超过 `--lag-ms`，默认 8.333 毫秒。每帧最多配对一次。先配对再看计数器，防止用不同时刻的镜头补足同频样本。
2. `same_frequency` 要求每个命令缓冲区至少有两次有效采样。两帧合并的最低和最高观测频率均为正且相差不超过 `--spread-mhz`，默认 3 MHz。`command_spread_mhz` 覆盖命令内所有合格读数，`spread_mhz` 仅覆盖 Opaque 内的读数。采样间隙仍可能有频率变化。
3. `opaque_counters` 还要求两侧都有完整落在 Opaque 内的读数且均未观察到该阶段切出。每个指标单独报告样本量，缺测不补零。`decreases` 统计候选值更小的次数，吞吐量等指标需按单位解读。

另将频率不同的样本分类。如果两帧各自都稳定且两个频率区间相隔超过容差，按候选版高低归入 `higher_frequency` 或 `lower_frequency`。缺测、区间不稳定或无法判定的帧归入 `unclassified`。两次运行可能受温度、时序或调频策略影响，不能只凭分组证明因果关系。

`tail.csv` 和 `comparison.json` 的 `tail` 按同一批配对帧复核整帧 P95、P99。`pairs.csv` 保留双方的 `gpu_ms` 与慢帧标记。某侧时长达到该侧全部配对帧的 P95 就计入慢帧，包含并列项。`entered_tail` 是只有候选版进入慢帧的对数，`left_tail` 反之。另列的组内 P95 只描述该组，不能直接相加。

工具按四个互斥频率组逐组把基线帧时长换成同机位候选帧时长，每次都重新对全部配对帧排序。对所有替换顺序取平均边际差值（Shapley 值），得到 `p95_contribution_ms` 与 `p99_contribution_ms`。每列之和等于对应整帧分位数的候选减基线差值，负数表示缩短。空组贡献为零，组内分位数留空。该分解使用真实整帧时间，说明哪些样本改变了排序，无法单独证明调频的因果效应。带计数器的结果只作诊断，验收仍用独立计时。

`gpu_residual_ms` 为整帧时间减去已知切出下界，仍包括其他等待。`other_residual_ms` 再减去 Opaque 净时长。`tail_ms` 是最后一次光照绘制结束到主通道结束的间隔，`tail_switch_ms` 和 `tail_net_ms` 分别为该间隔与已知切出的交集和剩余部分。比较前检查各集合的镜头覆盖，不能把同频子集当成整圈，也不能用跟踪轮的分位数替代普通版验收。

### 检查慢帧复现间隔

```powershell
python tools/android/route_tail.py $timing --frames 960 --window 109 120 --out $out/timing_tail.json
python tools/android/route_tail.py $hardware --window 109 120 --out $out/counter_tail.json
```

第一条读取普通计时日志，第二条使用 `route_pressure.py --isa ... --post` 的输出。选取单圈内左闭右开的相机区间，分别计算各轮自己的 P95。`recurrence` 统计相隔 1 到 24 帧、同一指标两次达到 P95 的次数。只计入目标帧号存在的起始慢帧，保留分母和实际相机时间间隔的中位数。没有切出时的零值不算切出事件。

`pairs` 将每个整帧 GPU 慢帧与前后默认 270 毫秒内低于 P95 的帧比较，至少需要五帧对照。每个慢帧权重相同，可以用 `--radius-ms` 检查窗口大小对结果的影响。硬件轮的 `mean_delta_ms` 将平均超出时间分为已知切出下界、主通道各部分、后处理及剩余部分。这里的差异可能包含频率、镜头和等待的变化，不能直接折算成优化收益。

诊断驱动若只在 RenderPass 结束时记录一对最近的切出和恢复时间，同一通道中更早的一次可能被覆盖。即使 `opaque_switch_ms` 为零，也要在同一时钟下交叉检查 Perfetto 和 GPU 跟踪，再区分几何开销与执行等待。

分析器也能解析诊断版 Turnip 的 `end_draw p0Away=..., p0Back=...`。两项使用 19.2 MHz 计数器，必须满足切出早于恢复、恢复不晚于该次绘制的 GPU 时间戳。重复读数只计一次，硬件采样仍须通过 RenderPass 的时钟校验。旧跟踪无需转换。若两次切出之间没有有效快照，仍可能漏记，因此结果始终是观测下界。

### 复查 Opaque 片元速率突增

用 `route_pressure.py --isa ... --post` 或 `--direct-post` 重新生成硬件轮的帧表。除原有帧内中位数外，`opaque_peak_fragments_per_second` 保留完整落在 Opaque 内的最高片元速率。采集需包含 `Fragments Shaded / Second`。没有区间或 Opaque 已观测到切出时不填峰值。

```powershell
python tools/android/route_tail.py $hardware --window 110 120 --radius-ms 250 --opaque-peak-mfps 1000 --out $out/peaks.json
```

阈值以每秒百万片元为单位。上例的 1,000 是特定镜头的排查参数，先检查当前场景正常速率的分布。耗时对照使用同一圈前后 250 ms 内的至少四个邻帧，每对的两帧均需至少两次有效读数，合并频率跨度不超过 3 MHz。对照按镜头时间和频率选取，含慢帧。分别计算 Opaque 净耗时和整帧相对邻帧中位数的差。

`opaque_peaks` 单列阈值两侧的帧数、主通道尾部发生切出的帧数、耗时差和未入选原因。速率突增可能由场景本身或其他 GPU 工作引起，保留在整帧排名和原始计数统计里。需要结合逐绘制快照、Perfetto 时间线和相同镜头的管线统计判断来源。

拆解慢帧时，`post` 只计后处理各组首尾命令标记之间扣除可见切出的时间。Pass 时间戳与标记的边界差可能包含已统计的切出，因此边界的剩余开销归入 `outside`。原始 Pass 时间和整帧分位数保持不变。缺少全部边界字段的旧数据沿用原先的 Pass 统计口径。

## 采集 Adreno 硬件指标

将 `$cli` 指向已解压的 Snapdragon Profiler CLI **Android** 目录，其中包含 `sdpcli` 和配套的 `libsysmon*.so`。这些文件由使用者从高通获得，不随代码分发。已在 2026.8 版验证。采集器通过 ADB 临时部署到独立目录，退出时清理，不安装分析 Layer。省略 `--sdpcli` 可保持三轮流程。

```powershell
python tools/android/capture_gpu_layers.py --serial $serial --out $out/pose0 --pose 0 --frames 720 --period 10 --sdpcli "$cli"
```

- 全部指标一起打开时，部分计数器可能返回占位零值。第四轮按 `sdpcli r l -v` 返回的名称分组，使用本机 ID 依次采集几何、着色、纹理带宽和存储指标。未知指标另列一组。每组 36 个 100 ms 窗口，舍弃首个窗口，`--period` 只影响 L2。
- `counters/` 保存指标目录、分组帧号范围、原始 CSV、QProfiler 日志以及独立的帧记录。帧号范围包含 CLI 启停时间。每组前后检查应用前台状态、进程号与帧号进度。完整性检查拒绝缺行、缺列和重复列。
- `layers.json` 中的 `L3.sdpcli` 保留 CLI 原始单位。HTML 把带宽转换为十进制 GB/s。超出范围或非有限的窗口单独计数，硬件采集器提示不可监测时不计算分位数。全零、定义异常、最高频率回退单独标记。Trace 初始化警告与 Realtime 结果同时保留。
- LRZ Pixels Killed 是整个窗口的全设备计数。不能从中单独推导 Opaque MDI 的剔除率。对照 L2 的 VS、FS 调用量、L3 中的 SYSMEM 绘制顺序及 LRZ 关闭位置，最后以独立计时轮的整帧 GPU P95 和呈现间隔验证。LRZ 结束状态不能说明此前每个绘制的状态。

## 在其他构建中使用

- 主线的 `MGIP_FRAME_TRACE` Android 构建包含 L1 和 L4，`MGIP_TILE_DEFERRED` 同时启用 L2 入口。主线使用自身 Vulkan 加载路径。独立测试包另有启动器桥接。编译主线不会自动打包 Turnip。
- 在可调试应用的私有目录 `files/isa-mode` 写入 `capture` 或 `timing` 后冷启动。前者在扩展可用时导出，后者仅记录时间和创建反馈。对应的 TAAU 模式为 `taau` 和 `taau-timing`。导出位置通常为 `files/isa-<pid>/`。进程号复用时保留旧目录，另建带六位随机后缀的目录。采集脚本根据本次 `OpticksISA` 日志中的 `dir` 和 `active=1` 取回结果，采集结束删除 mode 文件。
- `debug.mgip.stats` 为 1 到 600 的采样周期。默认 0 使用原来的低频片元统计。完整统计按帧槽分配，在对应提交完成后非阻塞读取。不可用的行不计入分布，未执行的 Pass 无样本。配置与生效情况写入 `pipeline_statistics` 行。
- 驱动追踪轮使用 `debug.mesa.gpu.traces=print`、`debug.mesa.tu.gpu.tracepoint=+draw` 及私有文件路径 `debug.mesa.gpu.tracefile`。按成对 GPU 时间戳求差，打印顺序可能与时间顺序不同。绘制事件包含顶点处理、光栅、片元等阶段。GMEM 下单次绘制可能按 tile 重复，需检查样本数。
- `trace_stats` 的 `render_paths` 按主通道的渲染模式、驱动记录的绘制次数和选择原因分组。`draw_count` 表示驱动记录的绘制调用数，一次 MDI 内可有多个子绘制。`draw_events`、`binning_passes` 和 `tile_passes` 分别统计每帧的绘制事件、分箱和分块执行次数。`render_pass_ms` 已包含这些事件，不能把子区间再次相加。
- 对照实验需要先确认两档是否走同一渲染路径。例如一次测试从 4 次绘制增加到 5 次时，Turnip 从 SYSMEM 切换到 GMEM，跟踪记录了 1 次分箱、14 次分块和 75 个绘制事件。即使提交的几何完全一致，管线统计也可能改变。按设备和驱动版本核对实际跟踪，避免假定固定阈值。
- `concurrent_binning_disable_reasons` 按路径统计主通道起点的 `cbDisableReason`。`unreported` 表示跟踪不含这个字段，`unspecified` 表示字段为空。两者都不能证明发生了并行执行。部分 Turnip 版本会在顶点或图元查询期间关闭并发分箱。用同一 APK 分别采集带查询与不带查询的跟踪，再关闭两者测整帧。
- 在支持并发分箱的驱动上，分箱事件可能早于主通道的起点。`event_ms.concurrent_binning_ib` 和 `event_ms.concurrent_binning_barrier` 统计同一命令缓冲中的事件，不归到某个具体通道。`binning_passes` 只统计主通道区间内的普通分箱。比较两种模式时单看 `render_pass_ms` 可能漏掉前移的开销。
- `python tools/android/capture_gpu_layers.py --serial SERIAL --out D:/captures/rp111 --pose 111 --trace-only` 单独采集 180 帧驱动跟踪，关闭工作量查询，输出 `traceOnly/paths.json`。移动镜头可把 `--pose 111` 换成 `--route-start 102`。跟踪本身有额外开销，验收 P95 时使用独立计时轮。
- 计时轮关闭完整统计和 u_trace，保留原有帧时间戳及低频诊断。排除前 120 帧。P95、P99 采用最近秩，跨缺失 ID 的呈现间隔不计。短测不能替代热稳定性长测。

## KGSL 权限探测

仅用于 Adreno 7xx。使用 Android NDK 和对应 Mesa 的 `src/freedreno/vulkan/msm_kgsl.h`。事件号见 `src/freedreno/registers/adreno/a7xx_perfcntrs.xml`。在 PowerShell 7 中将 `$clang` 指向 NDK 的 clang.exe，`$mesa` 指向 Mesa 源码目录，`$out` 指向已创建的输出目录。

```powershell
& $clang --target=aarch64-linux-android34 "-I$mesa/src/freedreno/vulkan" -O2 tools/android/probe_kgsl_a7xx.c -o "$out/opticks-kgsl"
adb -s $serial push "$out/opticks-kgsl" /data/local/tmp/opticks-kgsl
try {
    adb -s $serial shell 'chmod 755 /data/local/tmp/opticks-kgsl && /data/local/tmp/opticks-kgsl' | Set-Content "$out/kgsl.json" -Encoding utf8
} finally {
    adb -s $serial shell rm -f /data/local/tmp/opticks-kgsl
}
```

探测器先枚举 SP 槽位并申请一个计数器。读取失败就释放资源并记录失败阶段和 errno。若允许读取，则对 SP、TP、UCHE 采集约 100 ms 的**全设备**增量。独立探测不能归因到单帧或某次绘制。Android KGSL 上的权限和 Linux DRM 后端不同，不能以枚举成功推断可读。

## Opaque MDI 成本实验

在独立 Android GPU Test 的 tile deferred 与 frame trace 配置上加 `-DMGIP_OPAQUE_PROBE=ON`。此开关默认关闭。专用包在创建不透明管线时读取 `debug.mgip.p0`，脚本在每次冷启动后恢复原属性。非零模式会改变画面，完成诊断后用普通包复核。固定场景、分辨率、驱动和抖动，在首尾穿插模式 0。每轮跳过前 120 帧。

```powershell
python tools/android/opaque_probe.py --serial $serial --out $out/timing0 --pose 0 --frames 480 --kind timing --modes 0 2 7 8 6 0 1 3 4 5 9 10 0
python tools/android/opaque_probe.py --serial $serial --out $out/timing117 --pose 117 --frames 420 --kind timing --modes 0 8 7 2 9 6 0 5 4 3 1 10 0
python tools/android/opaque_probe.py --serial $serial --out $out/shaders --pose 0 --frames 180 --kind diagnostic --modes 0 1 2 3 4 5 6 7 8 9 10
```

| 模式 | 相对原始材质的变化 |
| --- | --- |
| 0 | 参考 |
| 1 / 3 / 4 | 分别跳过底色纹理、金属度与粗糙度纹理、附加 AO 和自发光 |
| 2 / 9 | 分别跳过法线贴图与重建、保留采样但省去切线空间变换。保留草地的颜色采样 |
| 5 / 10 | 跳过粗糙度抗锯齿，或将运动向量写零 |
| 6 | 跳过全部材质纹理路径，包括草地颜色层，仍计算几何法线和运动向量 |
| 7 / 8 | 输出常量到 4 个目标，或同时屏蔽全部颜色写入。对比这两档可观测驱动消除写入及相关着色工作的合计影响 |
| 11 / 12 | 沿用模式 8，依次关闭深度写入、关闭深度读写 |
| 13 / 14 | 沿用模式 12，分别剔除正反两面、开启 rasterizer discard |
| 15 / 16 / 17 | 保持 discard，VS 依次输出常量、读取位置、读取位置并执行刚体变换 |
| 18 | 用模式 17 的 VS 恢复光栅化和深度读写，省略蒙皮及草片变形 |
| 19 | 每帧切换一档，8 和 11 至 18 按正反顺序交替，18 帧一轮 |
| 20 / 21 | 保留常规 VS、FS 和 MRT，分别剔除正反面、使用 NEVER 且不写深度 |
| 22 / 23 / 24 | 保留常规 VS、FS 和 MRT，分别只读深度、关闭深度、ALWAYS 且写深度 |
| 25 | 15、14、8、20、21、0、22、23、24 正反交替，18 帧一轮 |
| 26 / 27 | 保留可见命令列表，分别将实例数、索引数置零 |
| 28 / 29 | 每个可见绘制最多保留 1 或 8 个完整三角形 |
| 30 / 31 / 32 | 每个绘制保留前 25%、50%、75% 的三角形，向下取整 |
| 33 | 26、27、28、29、30、31、32、15、14 正反交替，18 帧一轮 |

只用 `timing` 的整帧分布评估 P95。`diagnostic` 在同一次启动关联 ISA、工作量和 Turnip 绘制事件。各模式可能改变编译器消除的顶点输出、附件压缩率和后续光照成本，耗时差不能相加。

`--kind switch --modes 0` 另需带上下文切出和切回时间戳的测试版 Turnip。它要求 `end_render_pass` 记录同一 19.2 MHz 计时器的 `p0Away`、`p0Back` 及校验用的 `p0Now`。脚本启用 `print,indirects`，关闭查询，按 GPU 时间戳计算切换区间与光照最后一次绘制结束至主 RenderPass 结束之间的交集。多次快照会去重，0.8 ms 以上计为长间隔。快照只保留最近的切换，漏记不能证明没有抢占。未采到有效时钟时应丢弃结果。

### 几何开销对照

先用单档运行检查导出的 ISA 和实际工作量。VS 和 FS 分别使用特化 ID 11 和 9。模式 15 应没有顶点属性输入，16 应只有位置，17 应比 16 多出矩阵变换。模式 14 至 17 的裁剪输入和输出应为零，仍应保留原有的 IA 和 VS 数量。

```powershell
python tools/android/opaque_probe.py --serial $serial --out $out/geometry --pose 0 --frames 180 --kind diagnostic --modes 8 11 12 13 14 15 16 17 18
python tools/android/opaque_probe.py --serial $serial --out $out/sweep --pose 0 --frames 1080 --kind switch --modes 19
```

交替测量需要上面的时间戳驱动。脚本用帧号核对 `geometry_probe` 日志，在 `switch.geometry` 中输出每档 Opaque MDI 的原始时间和扣除已观测切出区间的估计值。检查两者及跨镜头重复性。模式 15 仍有间接命令、索引读取、顶点复用、图元前端与最小 VS 的开销。比较 14 和 15 能估计取数及顶点处理的增量，比较 8 和 14 能估计恢复光栅和深度后的增量。并行执行、深度压缩和动态调频可能导致很小甚至负的差值。不可将它们当作独立单元的绝对占用时间。

### 同一条管线测材质成本

Android tile 的 `MGIP_OPAQUE_PROBE=ON` 新增两组固定镜头诊断，都会故意改变画面。正常构建默认关闭探针。

* 模式 34 依次执行 15、14、8、20、21、7、6、0、22。可以检查最小 VS、位置变换、深度、片元和过绘的差异。材质特化可能导致 VS 输出被编译器裁掉。仅 20、21、0、22 要求保持原版 VS 和 FS 哈希。
* 模式 35 只创建一个 Opaque 管线，通过主相机 `shadowDirectionAndSlopeBias.z` 切换 0、1、2、3、4、5、6、7、9。每帧检查槽位，要求所有帧的 VS 与 FS 哈希分别一致。主相机的 xy 继续传递草地距离，阴影通道使用独立相机。动态分支可能改变原版 FS 的寄存器、调度和代码大小。比较本组内部差值，不要将它的绝对耗时作为发布版成绩。

两组均采用正反交替的 18 帧周期。用 `--kind workload` 分别导出 ISA 和每帧工作量，用 `--kind switch` 分析带切出快照的绘制。比较各档时检查 VS、FS 调用和图元数量，裁剪与遮挡随抖动变化。不要把关闭多种效果的差值相加。

```powershell
python tools/android/opaque_probe.py --serial $serial --out $out/work --pose 0 --frames 270 --kind workload --modes 35
python tools/android/opaque_probe.py --serial $serial --out $out/switch --pose 0 --frames 1080 --kind switch --modes 35
```

### 实时 GPU Counter 和 Opaque 时间对齐

使用本机 Qualcomm Profiler Interface Library Android Realtime SDK 和 ARM64 NDK 编译独立采样器。SDK 的头文件、库及采样器二进制均不提交。测试包需要带有 `P1clock` 提交时钟、`p0Away/p0Back/p0Now` 快照的 Turnip 驱动和四次绘制的 SYSMEM 路径。先运行上面的 workload 命令取得对应管线的 `raw/index.tsv`。回到桌面后执行以下命令，`$sdk` 指向包含 include 和 bin 的 SDK 根目录。

```powershell
$cc = "$ndk/toolchains/llvm/prebuilt/windows-x86_64/bin/aarch64-linux-android30-clang.cmd"
& $cc -std=c11 -O2 -Wall -Wextra -Werror -I "$sdk/include" tools/android/sample_qprofiler.c -L "$sdk/bin/arm64-v8a" -lQProfilerInterface -o "$out/sample_qprofiler"
python tools/android/capture_qp.py --serial $serial --out $out/qp --sampler "$out/sample_qprofiler" --sdk "$sdk" --sweep 35 --pose 0 --us 1000 --count 9800
python tools/android/qp_timeline.py "$out/qp" --isa "$out/work/00_35/raw/index.tsv" --sweep 35
python tools/android/qp_timeline.py "$out/qp" --isa "$out/work/00_35/raw/index.tsv" --sweep 35 --mhz 815 --tolerance 3
```

* 仅在独立诊断轮使用。采样器从 adb shell 启动，在设备上的临时目录中运行，结束后删除该目录中的程序和库。设备不支持高频读取时请检查 `qp.log` 和 `messages.txt`。可用多个 `--metric` 指定较小的兼容集合，频率默认保留。50 ms 的低频采样一般无法完整落入一次绘制。
* `qp.csv` 首行为列名，第一次读数仅用于确定起点。每次调用的前后各读一次 CLOCK_BOOTTIME，以前一次调用前至当前调用后作为保守区间。实际周期包含调用开销。工具只在同一时钟段内按 19.2 MHz 计时，逐帧核对提交和退休边界，匹配不可唯一确定时停止。缺少提交锚点或时钟快照偏差过大的帧单独标记并排除。
* `qp_frames.csv` 记录命令和 Opaque 的计时、已观测到的切出、程序哈希和读数数量。`qp_samples.csv` 只保留完整落在命令内且不与已知切出重叠的样本，`opaque=1` 还要求包含前后保护余量的区间完全位于第一次 Opaque 绘制内。默认余量是映射误差加 30 微秒。驱动必须与 `--isa` 的程序匹配。
* `opaque_center` 是两次 API 调用的最外侧时间戳的中点，相对 Opaque 起点归一化。`opaque_span` 是这段区间占绘制时长的比例。两者不含保护余量，非 Opaque 样本留空。它们只描述采样位置和跨度，硬件实际锁存时刻未知。对照不同运行时应同时匹配相机时间、频率、采样位置和跨度。
* `qp_info.json` 的 `modes` 下，每档的 `last_minus_first` 比较同次 Opaque 绘制最后一个完整样本与第一个完整样本。每帧计一次，要求没有观测到该绘制切出、至少两次有效读数、正频率且绘制内频率极差不超过 `--tolerance`。百分比指标的差值单位为百分点。短绘制可能没有合格的首尾对，要同时看配对数和整帧结果。
* `unanchored_frame_ids` 列出遗漏提交记录或完成边界不合格的帧。单帧 KGSL 完成比命令末尾晚超过 100 μs 时，仅在命令完整包含于提交区间、起点合格且前后相邻提交均匹配时丢弃整帧及其读数。其他边界异常仍中止匹配，无法由完成延迟直接推断发生抢占。
* `qp_info.json` 汇总排除原因、时钟误差及模式统计。按每帧内部中位数汇总，剔除整个 Opaque 内有已知切出的帧。先看实测频率分布，再按需要设置 `--mhz`。示例的 815 MHz 只代表这台设备的一个观测档位。容差同时限制中位数偏差和帧内读数极差。改变筛选条件重跑仅更新分析文件。
* 计数器仍是设备级的，API 调用时间不等于物理采样锁存时刻。精确的跨进程抢占归因、着色器独占时间和频率上限都不能由这些读数直接推出。短绘制可能没有内部样本，不能按零处理。性能验收仍需关闭探针、硬件采样和驱动跟踪。

### 区分带宽速率与命令期间的流量

带 QProfiler 读数和 Turnip 跟踪的单时钟段回放可执行以下命令。

```powershell
python tools/android/qp_traffic.py "$out/qp" --isa "$out/work/00_35/raw/index.tsv" --sweep 35
```

* 使用与回放对应的 ISA 和探针序列。普通跟踪省略 `--sweep`，此时 `probe_mode` 为 0。其它管线变体需按实际 VS、FS 摘要及帧号匹配，不可用该列推断。
* `qp_traffic.json` 记录时钟匹配、计数器名和排除原因。只保留前后相邻命令均已通过校验的帧。命令两侧必须各有一次完整读取，读取起止时间连同保护余量均须落在相邻命令的间隙内。缺失窗口不能按零计，需同时报告各组的入选率。
* `qp_traffic.csv` 的 `first_read` 和 `last_read` 是从零开始的读取序号。第一个读数用作时间起点，累计后续各次速率乘相邻调用中点的时间差。`window_ms` 包括命令前后的 `lead_ms` 和 `lag_ms`。数据来自整个设备，保留系统切出期间的计数，无法据此计算单个绘制独占的 DRAM 字节数。
* 估算假设每次返回的速率对应相邻两次锁存之间的时间。`_low` 和 `_high` 只描述锁存时刻在 API 调用内变化时积分的可能范围，同一次读取在相邻区间共用一个时刻。此范围不涵盖计数器自身误差、归一化方式或系统负载变化。
* 用相近的镜头、实测频率、切出时长和窗口余量比较各组。对照每帧估计字节、顶点数和图元数，另看完全处于 Opaque 内部的读取速率。绘制内部速率上升可能来自吞吐提高，不能直接推断整帧读取量上升。

### 间接绘制与几何量对照

Android Tile Deferred 构建提供两个独立的实验开关，均默认关闭。先测默认包，再分别只开一个，最后测组合。切换后重新配置、构建并运行 `check_m60_spirv.py`。正式计时保持 `MGIP_OPAQUE_PROBE=OFF`。

| CMake 参数 | 工作范围 | 核对项 |
|---|---|---|
| `-DMGIP_FRAMEBUFFER_UV=ON` | 当前帧 UV 从像素中心和投影抖动恢复，保留上一帧裁剪坐标 | 混合精度顶点输出最多 20 个分量，检查运动、抖动和镂空边缘 |
| `-DMGIP_WELD_OCCLUDERS=ON` | 静态不透明 Hi-Z 遮挡索引按位置去重并重排缓存，需启用深度金字塔与光栅 LOD | 预通道图元数不变，核对 VS 调用及主绘制可见性 |

固定镜头与移动路线的整帧 P95 分开报告。设置每个选项为 `OFF` 可以恢复原路径。

### 减少 GBuffer 材质参数的顶点输出

在 Android Tile 构建中给 `build_m60.ps1` 增加 `-PackGBufferDraws`，可以单独启用 192 字节 GBuffer 绘制记录。增加 `-InlineGBufferFactors` 会同时启用该布局和着色器接口优化。两个开关均默认关闭，复用构建目录时会显式写回 CMake 开关。可与 `-FixedWorldMdi` 组合测试。比较两种布局时保持专用管线开关一致，并核对逐帧的 `fixed_world` 状态。

法线强度、颜色因子透明度、裁剪阈值分别为 1、1、0.5，且无需 AO 或自发光时，直接在 `extraDraw` 中传递符号位为零的 FP32 粗糙度或光泽度。其他情况用最高位标识回读，低 30 位给出原始记录索引，位 30 指示额外的 AO 或自发光计算。两条路径都保留原先的法线强度和裁剪精度。

混合精度的 MDI 材质平坦输出从 8 个 32 位分量缩至 4 个，全精度从 10 个缩至 6 个。编译器可能已经删去 Opaque 未用到的输入。结合实际 FS 的 `flat.b` 和条件读取指令核对变化，不能直接把接口缩减量当作显存流量。独立计时轮检查整帧 P95 与 P99，同时对照固定机位的 Opaque 和 Alpha 图元、裁剪输出、像素调用与画面。

### 重复静态网格的实例化

`build_m60.ps1 -Profile tilehizlod -Height 720 -OpaqueInstancing` 在已有 Android 构建参数上启用 `MGIP_OPAQUE_INSTANCING`。默认关闭，与 `MGIP_OPAQUE_PROBE` 互斥。排序着色器每个工作组需要 30,980 字节共享内存，使用前确认目标 GPU 的计算着色器共享内存容量。每个在途帧的剔除缓冲额外预留一个命令区，每个容量槽增加 20 字节。

加载时按材质和完整几何数据分组，比较源顶点、源索引和派生索引。分组标记写在 `lodLevels[2]._padding`，原始网格地址保持不变。更改材质或绘制标记会清除分组资格。蒙皮、草地、动态阴影投射物、镂空、透明和 meshlet 路径不参与。运行时仍独立判断可见性与 LOD，相同标记还需命中相同的相对索引范围。散列冲突时不匹配的命令保留原样。

仅在可见 Opaque 命令数为 256～2,048 且场景物体数不超过 5,461 时尝试合并。每组从最近距离档选一个物体作为主绘制，其他实例通过第六个命令区访问各自的当前和上一帧变换。主命令 `firstInstance` 的第 30 位标识实例组，低 15 位存主物体编号，第 15～29 位存映射区起点。空出的命令将 `indexCount` 设为零，驱动接收的 MDI 调用次数和传入的命令槽数保持不变。此前的深度引导命令不参与改写。

验证时分别记录有效子绘制数量、IA 图元、VS 调用、裁剪输出、FS 调用和整帧分位数。跨距离合并改变绘制顺序，尤其需要对照共面表面、遮挡边缘和运动矢量。确认 `--trace-only` 记录的实际渲染路径一致，另行关闭查询和跟踪测整帧。仅凭指令数或者有效绘制数不足以决定是否启用。

### 大面积地面的不透明绘制顺序

在原有 Android 构建参数上增加 `-GroundOrder`，例如 `build_m60.ps1 -Profile tilehizlod -Height 720 -GroundOrder`。对应 `MGIP_GROUND_ORDER`，默认关闭，要求 Tile 回放和光栅 LOD。用同一构建目录重建基线时去掉该参数即可。

相机靠近大片铺路石的包围球中心时，按中心距离排序会把整块路面提前画出。后续的台阶、路缘和建筑可能再次覆盖这些像素。该选项在 `orderOpaqueMain` 中只修改排序键，保留原先的可见性、LOD、图元和材质。对包围球半径至少 8 米、水平半尺寸均为正、垂直半尺寸介于零与半径的 1/4096 之间且顶面低于相机的静态物体，把排序距离的下限设为包围球直径。该阈值是场景实验参数，也可能选中其他水平薄片。原有的命令数保护和 meshlet 旁路保持不变。

先分别跑两轮默认排序，估计同一距离档中原子分配顺序的波动。再单独开 `-GroundOrder`，最后才叠加 `-OpaqueInstancing`。在相同镜头对照 IA 图元、裁剪输出、VS 和 FS 调用，另采 LRZ、纹理等待、顶点读取、频率和切出。重点检查路缘与铺路石交界处的同深度像素，最终深度一致仍可能选中不同材质。独立关闭采集再测整帧 GPU P95、P99 和呈现间隔，覆盖片元负载高的路段和几何负载高的路段。

### 按包围球半径调整 Opaque 距离档

在 `build_m60.ps1 -Profile tilehizlod -Height 720` 后加 `-OpaqueRadiusOrder`。对应 `MGIP_OPAQUE_RADIUS_ORDER`，默认关闭，与 `-GroundOrder` 互斥。恢复基线时去掉该参数。

`orderOpaqueMain` 在原有的平方距离 `max(1, dot(delta, delta))` 上加包围球半径的平方，再使用相同的 32 个对数距离档。蒙皮物体取当前动态包围球。大的近处表面可能推迟绘制，让小物体先写深度。只改变 Opaque 排序，不改变裁剪、LOD、间接命令数量或深度引导。相同深度的重叠面仍可能发生材质切换。

对照时保留原始排序和相同顶点、片元程序。先对比图元、VS、裁剪输出、FS 和同深度材质，再对照 Opaque 前后采样的片元吞吐、顶点取数停顿及系统内存停顿。确认收益时单独关闭分析，交替测试两包的整帧 P95、P99、超预算帧和呈现间隔。

### 静态 Alpha Mask 的首尾裁剪

在 `build_m60.ps1 -Profile tilehizlod -Height 720` 后加 `-CutoutRanges`。对应 `MGIP_CUTOUT_RANGES`，默认关闭。仅在 Android Tile 回放启用光栅 LOD 和深度金字塔时可用。去掉参数即可构建对照包。

载入时把至少有 4,096 个三角形的静态高密度 Alpha Mask 原始索引按三角形顺序三等分。每段的世界包围盒相对父盒向外量化，放入该物体三个派生 LOD 的保留字段。GPU 先检查两端，只有一端或两端不可见时才检查中段。仅移除完全位于视锥外或被不透明深度完整遮挡的首尾区间。保留原绘制槽位、三角形顺序、材质和深度预通道。全部不可见时索引数为零。派生 LOD、动态变换失效、包围盒无效、草地、meshlet 和无 Hi-Z 等情形沿用原始绘制范围。

核对相同镜头下 AlphaMDI 的 IA、VS、裁剪输出和 FS，检查运动中的叶片轮廓、深度边缘和相机切换。剔除统计仍按物体计数，不能据此推算裁掉的三角形。对照整帧时同时计入 Culling 的额外开销和实际触发裁剪的帧数。计数器样本必须全部落在对应绘制区间内。关闭统计与跟踪后独立复测 GPU P95、P99 和呈现间隔。

### 大型不透明网格的空间包围盒

原生 720p 的 `tilehizlod` 构建可向 `build_m60.ps1` 传入 `-SpatialBounds`，对应 `-DMGIP_SPATIAL_BOUNDS=ON`。默认关闭，与 `MGIP_CULL_INDEX_RANGES` 互斥。开启后每个剔除记录增加 16 字节，主机端和 SPIR-V 都校验 112 字节步长和第 96 字节的成员偏移。

载入场景时对静态网格的顶点位置沿最长轴做两次中位划分，构造四个向外量化的子包围盒。各 LOD 的索引都引用原来的顶点，不改变三角形或顶点顺序。仅对当前 LOD 仍有至少 1,024 个三角形的 Opaque 绘制测试。只有四个盒子沿同一个裁剪平面的最远角都落在视锥外，且超出保护距离，才将主绘制索引数设为零。不同盒子分别落在不同平面外时，跨组的三角形仍可能穿过视口。

深度引导命令先写入，保持下一帧的遮挡输入。草地、动画、网格着色器路径、未知或失效的边界使用原路径。对照时在同一个固定镜头关闭抖动，检查 Opaque 的 IA、VS、裁剪输出、FS 和重复截图。之后分别关闭计数器测同一路线的整帧 P95、P99、超预算帧及呈现间隔。剔除通过零索引数实现，MDI 命令数可以保持不变。

### 在距离档内按材质分组

`build_m60.ps1 -Profile tilehizlod -OpaqueMaterialOrder` 启用 `MGIP_OPAQUE_MATERIAL_ORDER`，默认关闭。它与 `MGIP_OPAQUE_INSTANCING`、`MGIP_OPAQUE_PROBE` 互斥。比较同一个 APK 时可保持 `-FixedWorldMdi` 开启。不要同时更改 GBuffer 绘制记录布局。

保留原有 32 个距离档，使用材质索引的低三位在每个距离档内分为 8 组。标签放在第三个 LOD 的预留字段。标签碰撞只影响顺序，写回时仍按完整的原始对象索引复制间接命令。此路径只用于持久化物体、256 至 2048 个可见不透明绘制、最多 8192 个场景对象。小列表和大对象表沿用原距离排序。原有不参与排序的情况仍直接返回。

带 `MGIP_FRAME_TRACE` 的测试包在启动时读取 `debug.mgip.material_order`。用 0 强制距离排序，1 请求距离档内分组，2 让每四帧按 ABBA 或 BAAB 交错并改变起始模式。运行前保存属性并在结束后还原。`material_order 帧号 请求状态` 表示 CPU 写给剔除着色器的请求，实际是否达到可见绘制数阈值由 GPU 决定。缺失记录和帧号错位的样本不能用于对照。

先核对 `orderOpaqueMain`、`gpuCullingMain` 与两条 GBuffer 管线的 ISA。固定镜头用统计查询核对输入图元、VS 调用、裁剪输出和 FS 调用。档内换序可能改变提前深度剔除和共面像素的结果。分别检查画质、完整命令读取量、切出重叠时间与独立计时的整帧 P95，不能用材质切换次数替代实际采样。

### GBuffer 静止模型的顶点程序

在 Android 的 `tilehizlod` 回放中，给 `build_m60.ps1` 加 `-FixedWorldMdi` 可构建额外的 Opaque 和 Alpha 两条 GBuffer 管线。CMake 选项 `MGIP_FIXED_WORLD_MDI` 默认关闭，和 `MGIP_OPAQUE_PROBE`、`MGIP_OPAQUE_INSTANCING` 分开测试。每帧仍只使用一对管线，绘制顺序和 MDI 数量保持不变。

选用条件包括软件草地、场景顶点没有草卡片顶端标记、当前帧使用持久化物体的原始剔除结果、帧槽内全部绘制的当前和历史模型矩阵逐位相等。全量和局部上传都会重新检查。矩阵变化时，整个批次退回通用管线。相机运动仍使用上一帧的无抖动投影，SKN1 角色使用上一帧的骨骼位置。

在开启 `MGIP_FRAME_TRACE` 的同一 APK 中，可在应用启动前用 `debug.mgip.fixed_world=0` 强制通用路径，清空该属性后重新启动可恢复自动选择。采集前记录原值，结束后恢复。逐帧检查 `frame.log` 中的 `fixed_world 帧号 选中状态`，1 表示两个阶段均选择专用程序，0 表示使用通用程序。缺少记录或状态不符合预期的测试不能用于两种程序的对照。

对比普通计时包整帧 GPU P95、P99 和实际呈现间隔。另起进程检查绘制统计、相机和骨骼运动、ISA 及硬件计数器。前导程序的读取指令不等于外存读取次数，不能按每帧顶点调用数放大。

### Android 回放的紧凑索引

在 `tilehizlod` 或 `tilelod` 下向 `build_m60.ps1` 传入 `-CompactIndices`，也可单独设置 `-DMGIP_COMPACT_INDICES=ON`。默认关闭。完整场景首次分配前统一选择格式。存在网格超过 65,536 个顶点、包含 meshlet 或设备启用计算光线查询能力时，使用原来的 32 位格式。此选项用于单场景回放，已分配的 16 位缓冲不支持随后追加超限网格。

在日志中查找 `[RasterIndices] uint16`，核对原始和紧凑字节数。位置、切线、着色器、三角形顺序和 LOD 保持不变。基础、简化和遮挡索引在每个网格内连续存放，仅在整块尾部补齐到 4 字节。深度、GBuffer 和透明绘制使用同一格式，阴影保留独立缓冲。

分别测量整帧 GPU P95、P99、超时帧和实际呈现间隔。计数器独立采集，比较同频率、同镜头下的总读带宽和顶点速率。索引存储减半并不代表帧时间或整机功耗按相同比例下降。

### 预录相机的静态阴影缓存

`build_m60.ps1` 在 `-BistroML -BistroDusk -Height 720 -Profile tilehizlod` 下默认开启 `-TrackShadowCache`。传入 `-TrackShadowCache:$false` 可对照原先的 2048² 方案。直接调用 CMake 时用 `-DMGIP_TRACK_SHADOW_CACHE=ON` 启用。

首次定位近级阴影图时，将同一投影的接收视锥切片沿相机轨迹变换到光源空间，在能容纳整条路径时使用对齐到纹素的公共中心。每帧仍检查实际镜头的八个角和 PCF 保护边界。轨迹放不下或镜头越界时，继续按当前视锥定位。场景内容、光照和资源变化沿用原缓存失效规则，角色阴影仍逐帧更新。

保持原世界空间纹素大小，将三层 D32 从 2048² 扩到 2560²，理论显存从 48 MiB 增至 75 MiB，另有每个路径样本一个 4×4 相机矩阵。新增覆盖区域可能改变远处的级联选择。验证时对照同一镜头截图，另以正常速度连续播放完整 120 秒，单独列出最慢帧、CSM 刷新次数和 GPU 超预算帧数。只看 P95 会漏掉低频刷新。

### Hi-Z 读取

`tilehizlod` 使用同一张深度金字塔的全级别采样视图，生成时仍逐级写入各自的存储视图。剔除着色器使用显式整数 mip，取生成预算与实际级别数的较小值。逐 4×2 区域读取，在短边重复最后一列或一行，保留一像素保护区和原有反向深度比较。任一采样未通过都会保留物体。

运行 `check_m60_spirv.py` 校验采样视图与 mip 查询。用 L2 对照同一镜头的 Opaque MDI 输入三角形、VS 调用和裁剪输出。单独对照 Turnip 的 `gpuCullingMain`、含排序的 `Culling` 以及关闭跟踪时的整帧 P95。

`--kind switch` 的 `switch.frame_switches` 按同一次采集的帧号关联整帧 GPU 时间和时间戳区间。按整帧耗时降序取前 5%（向上取整），与全体比较。各帧的 `opaque_ms`、`remaining_draws_ms`、`tail_ms` 只统计已观测的上下文切出交集，范围依次为首个 Opaque 绘制、其后到最后一次光照绘制结束、以及 RenderPass 尾部。没有覆盖整帧，也不能把扣减后的数值当作无抢占时的实际 P95。用独立的计时轮验收。

```powershell
python tools/android/opaque_probe.py --serial $serial --out $out/front-counts --pose 0 --frames 180 --kind workload --modes 33 --freeze-jitter
python tools/android/opaque_probe.py --serial $serial --out $out/front-time --pose 0 --frames 900 --kind switch --modes 33 --freeze-jitter
```

模式 26 至 32 沿用模式 15 的最小 VS 和光栅丢弃，只修改主绘制流，保持 Hi-Z 深度输入。先核对工作量轮中 26、27 的 IA 和 VS 为零、各档 FS 为零，以及各档实际图元数。28 的图元数对应至少有一个完整三角形的绘制数。计时轮检查着色器哈希与帧号，用 `switch.front_delta_ms` 观察同轮差值。26 与 27 都会让 GPU 读取间接命令。索引前缀会改变顶点复用率，不能把档位差直接归为某个硬件单元的独立耗时。

### 保持三角形不变的 Opaque 子绘制对照

在 `tilehizlod` 诊断包中开启 `MGIP_OPAQUE_PROBE`。模式 36 使用正常的 Opaque 材质和深度状态，保持主绘制的三角形顺序、实例编号和深度引导列表。它给 GBuffer 单独分配一个计数，避免改变下一帧 Hi-Z 的输入。

```powershell
python tools/android/opaque_probe.py --serial $serial --out $out/split-counts --pose 111 --freeze-jitter --frames 480 --kind workload --modes 36
python tools/android/opaque_probe.py --serial $serial --out $out/split-time --route-start 102 --frames 960 --kind timing --modes 36
```

每八帧轮换四种方式，后四帧镜像前四帧。查看 `data.json` 中的 `split`，其中 `original` 保留原列表，`empty` 在每个子绘制后追加零索引命令，`halves` 沿三角形边界平分，`first_triangle` 单独画第一个三角形。整轮的 `L4` 混合了四种模式。只用计时轮的分组 `gpu_ms` 比较 P95，在工作量轮核对 IA、VS、裁剪输出和 FS。移动镜头的相邻帧会有可见性差异。

标签记录请求的方式。排序阶段只拆分 2 到 2,048 个 Opaque 子绘制，要求物体总数不超过 65,535，且至少是子绘制数的两倍。超限或启用 meshlet 时保留原列表。先用模式 28 的工作量和场景对象总数确认容量。单三角形绘制拆分后仍只有一次有效绘制。测得的差值包含顶点复用边界变化、前导程序和流水线等待。

### 完整材质的光栅与深度对照

```powershell
python tools/android/opaque_probe.py --serial $serial --out $out/full --pose 0 --frames 180 --kind diagnostic --modes 0 20 21 22 23 24
python tools/android/opaque_probe.py --serial $serial --out $out/counts --pose 0 --frames 360 --kind workload --modes 25
python tools/android/opaque_probe.py --serial $serial --out $out/full-sweep --pose 0 --frames 900 --kind switch --modes 25
```

模式 25 按帧号校验顺序，并要求 0 和 20 至 24 的 Opaque VS、FS 哈希相同。检查 `switch.geometry` 内各档的 `vs_hash`、`fs_hash` 和单档 ISA。跨包对照另核对 `orderOpaqueMain`，相同的着色程序可能对应不同的绘制顺序。

`workload` 单独逐帧查询，按帧号将 OpaqueMDI 统计关联到 `opaque_workload` 各档。不要采用这轮的耗时。另一次 `switch` 采集会在 `switch.depth_delta_ms` 中列出各档配对差值的四分位数。去掉首尾残缺周期，同一轮内对称的两帧先取平均，再逐轮相减。900 帧中有 49 个完整周期。

若不同档位采到的投影抖动相位导致可见图元数量不同，再对两轮都加 `--freeze-jitter` 复核。仅限固定镜头的交替对照。整帧 P95 继续使用正常抖动、完整画面和独立计时。

- 先检查 20、21 的 FS 调用为零且 VS 和输入图元数量与 0 一致。两档差值能观察从双面剔除到拒绝全部样本的增量，驱动和硬件可能提前消除工作。
- 22 和 23 仅在 FS 调用一致时才适合估算深度只读的增量。24 与 23 的差值包含 ALWAYS 测试和写入。22 与 0 的差值反映前序遮挡带来的净收益，含着色和颜色写入变化。
- `observed_switch_ms` 逐帧计算切出区间与 Opaque 的交集。参考模式另有 `opaque_switch_ms`。不可用两列 P95 相减代替切出时长，也不能把未匹配区间全归给 GPU 内部等待。单独查看 RenderPass 尾部的 `long_overlap_ms` 和 `long_unmatched_ms`。

### Android 最终颜色直接输出

在 `build_m60.ps1` 的 Android tile 回放配置中加 `-DirectPresent`，或配置 `-DMGIP_DIRECT_PRESENT=ON`。默认关闭，可以与预旋转一起启用。只有回放应用显式设置 `RenderParams::presentOnly` 并放弃离屏颜色读回时才尝试该路径。需要 UI、帧生成、缩放或没有匹配的 RGBA8/BGRA8 UNORM 管线时继续使用原流程。

直写时在 FinalColor 之前取得图像，按整个交换链图像清成黑色，保持原分辨率的视口和裁剪范围。例如 1280×720 写入 1280×800 时，上下各留 40 行。FinalColor 完成后直接切换到呈现布局，图中跳过 Present，`RenderOutput` 仍提供提交信息和渲染尺寸，不发布离屏颜色句柄。获取失败时等待交换链重建，避免使用上一帧的图像。

用同一镜头比较截图和黑边，确认 `pass_gpu` 中仍有 FinalColor 且没有 Present，并核对实际呈现间隔。比较原来的 FinalColor 与 Present 逐帧之和、直写的 FinalColor 和两者的整帧 GPU P95/P99。不要用消失的 Present 耗时估算整帧收益。

### Android 合成对照

`-DirectPresent -RotatedPresent` 可以同时传给 `build_m60.ps1`。CMake 对应 `MGIP_DIRECT_PRESENT` 和 `MGIP_ROTATED_PRESENT`，默认都关闭。组合模式下，FinalColor 在取得图像后按实际方向设置视口与裁剪区域。逻辑画面 1280×720 写入旋转后的 800×1280 图像时，视口为 720×1280，两侧各留 40 列。只有 FinalColor 使用 `vertexPanelMain`，通过 `firstInstance` 传入顺时针四分之一圈数。三个顶点的 UV 逆向旋转，后处理片元程序仍读取逻辑画面。

先运行 `presentation_layout_tests` 核对 90°、270° 和奇数边距。检查实际设备上的 `present transform`、像素方向和黑边。未得到面板方向时可以直接写入正常方向的目标。直写不满足条件时仍保留对应的 blit。请按实际路径选择分析参数。

```powershell
python tools/android/route_pressure.py $hardware --isa $index --direct-post
python tools/android/route_tail.py $hardware --window 109 120 --switch-ms 0.2 --out $out/direct_tail.json
```

`route_pressure.py` 和 `tile_route.py` 都支持 `--direct-post`。从主通道之后到 FinalColor 必须严格匹配 14 个跟踪事件，且没有独立 Present 计时。使用清屏和复制时传 `--post`，此时额外检查最后两个事件和 Present 计时。分段比较采用直写 FinalColor 对照原路径逐帧的 FinalColor 与 Present 之和。

两条路径都可以加 `--switch-ms 0.2`，按已观测到的切出时长筛选整帧，与 GPU P95 筛选独立。只选切出上下界一致、累计至少 0.2 ms 的帧。分别从前后 150 ms 内选最近的同频无已知切出帧，三帧各至少两次有效采样且合并频率范围不超过 3 MHz。按场景时间线性插值，用被测帧的整帧时间减插值和已知切出得到 `residual_delta_ms`。各阶段剩余差值之和应与其一致。

`switch_controls.eligible` 是频率和邻帧检查前的候选数，`switched` 保留配对成功的帧和两侧帧号，`clean` 对无已知切出帧执行相同检查。对照帧可以重复使用。需同时看对照波动、有效配对数量以及 `stage_delta_ms`，剩余增量可能包含未记录的等待和负载变化，不能直接归因于缓存丢失或某个进程。

单独使用 `-RotatedPresent` 时，仅当设备同时提供 `VK_KHR_copy_commands2` 和 `VK_QCOM_rotated_copy_commands`、交换链支持对应的 90° 或 270° 方向且尺寸合法时，最后一次 blit 才按面板方向旋转。保留原始逻辑尺寸和上下黑边。缺少扩展或函数入口时使用普通 blit。

用同一场景比较开关前后的整帧分位数。记录 `present transform`、`dumpsys SurfaceFlinger` 中目标图层的 CLIENT 或 DEVICE，以及 Perfetto 的显示帧 GPU 合成标记。将 KGSL 提交时刻的 GPU ticks 与开机时钟配对后，检查切出区间是否在 RenderEngine 提交和完成栅栏之间。不要混用重置前的 GPU 时钟。区域采样也能产生短切换。切换减少并不保证整帧变快，需同时复核频率和显示间隔。

## 按绘制统一选择材质纹理

在 Android tile 配置中，用 `build_m60.ps1 -DrawUniformTextures` 或 CMake 的 `-DMGIP_DRAW_UNIFORM_TEXTURES=ON` 测试。默认关闭。需要设备支持并启用 `shaderSampledImageArrayDynamicIndexing`。Vulkan 后端创建逻辑设备时沿用已查询的核心特性。

要单独测试 Alpha MDI 的底色纹理，用 `build_m60.ps1 -AlphaUniformBase` 或 `-DMGIP_ALPHA_UNIFORM_BASE=ON`。该选项也默认关闭，使用相同的设备特性检查。同时开启时，全部纹理选项优先。仅开启底色选项时，特殊化常量 0 控制的 Alpha 测试分支对同一纹理槽使用统一寻址。Opaque、法线、金属粗糙度、AO 与自发光仍保留原来的非一致寻址。Alpha 阈值、纹理过滤、采样次数和深度写入保持不变。

复核时，先用 `check_m60_spirv.py` 检查两个精度版本中该分支的纹理槽，再比较独立运行包的 Turnip ISA。只有 Alpha 的底色采样应改变寻址方式。不要用只写深度或跳过法线的诊断结果替代画质一致的整帧测试。

每条间接绘制从 `BaseInstance` 读取一条材质记录。五种纹理的索引均来自这条记录，UV 仍按片元插值。Vulkan 将间接绘制中的每个子绘制分别划入[命令作用域](https://docs.vulkan.org/spec/latest/chapters/shaders.html#shaders-scope-command)。仅凭 flat 插值无法保证整条绘制的索引一致。若改用逐实例或逐图元材质，需要重新使用非一致索引。

`check_m60_spirv.py` 分别验证混合精度和全精度模块中的 BaseInstance 读取及三个片元入口的纹理访问。实机对照时检查 Opaque 和 Alpha 的采样指令、管线统计、关闭采集的整帧 P95 和固定镜头截图。保留独立绘制入口的非一致索引。

## Android 全屏覆盖与附件清空

在 Android tile 回放中，给 `build_m60.ps1` 加上 `-SkipFullscreenClears`，对应 `MGIP_SKIP_FULLSCREEN_CLEARS`，默认关闭。使用同一组资产和相同的启动参数构建对照包。

光照 HDR、TAA 或 SGSR 2 历史输出、Bloom 预过滤和各级升降采样都通过全屏三角形覆盖目标。仅在绘制有效时将这些目标的加载操作设为 `dontCare`。保持全通道写入，关闭混合和深度测试，视口与裁剪框必须覆盖整个目标。若将来引入部分更新、丢弃片元或目标颜色混合，请恢复清空。原有 GBuffer、反向深度、运动向量、最终颜色和交换链清空保持不变。

开关启用时，打包脚本用 Vulkan SDK 或 PATH 中的 SPIR-V 工具检查全精度与混合精度模块。检查器拒绝未写出完整颜色就返回的路径、采样掩码和丢弃指令。它依赖 Slang 内联后的入口，不能证明光栅覆盖和管线状态。应额外比较固定镜头的截图与几何统计。

在 720p SYSMEM 路径，Turnip 的六附件主通道应保留深度与四个几何目标的清空，`clearCPP` 从 28 降至 20。检查后续历史和 Bloom 通道的 `clearCPP=0, loadCPP=0` 与实际绘制次数。按跟踪事件配对 `start_generic_clear` 和 `end_generic_clear`，扣除已观测切出。清空窗口计时不能直接换算为整帧收益。用关闭计数器和跟踪的独立运行比较整帧 P95、P99 与呈现间隔。

## Android TileDeferred 光照对照

在同一套资产和驱动上分别构建默认、提前读取、硬件深度比较、两项一起开启四个版本。两项均默认关闭，只用于 Android tile 管线。传给 `build_m60.ps1` 的开关为 `-EarlyTileInputs` 和 `-ShadowGatherCompare`，对应 CMake 布尔项 `MGIP_EARLY_TILE_INPUTS` 和 `MGIP_SHADOW_GATHER_COMPARE`。

- 提前读取会在判断天空像素前读完四个输入附件，背景输出保持原有分支。天空占比较高时要留意额外读取的成本。
- 硬件比较将 CSM 的四条 `GatherRed` 改为 `GatherCmp`，每条返回四个独立的深度比较结果。保持原来的 4×4 采样位置、反向深度大于等于比较、偏置和 PCF 权重。只有光照输入表的阴影绑定使用专用比较采样器。深度历史和运动矢量仍用普通点采样器。
- 硬件比较构建启动时要求设备报告 `VK_KHR_format_feature_flags2` 和 D32 最优平铺深度比较支持。缺少对应能力时使用默认包。两种精度都由 `check_m60_spirv.py` 校验输入附件、背景分支位置和深度采样指令。

诊断时用匹配的 ISA 索引执行下文的 `tile_route.py --programs`，记录光照窗口、同期 Opaque 和可确认的切出。独立 APK 的整帧 GPU P95、P99、超预算帧和实际呈现间隔仍需在关闭跟踪时另测。

## 逐绘制切出时间

带切换时间戳的 Turnip 采集中，`analyze_switches` 在传入同轮 `frame_log` 且四组绘制起止齐全时输出 `draw_windows`。它按当前 M60 SYSMEM 顺序拆分 Opaque、Alpha、草地合成、光照、三段过渡和尾部。最慢 5% 按整帧 GPU 时间选择。每段都记录总时间、观察到的切出交集与剩余时间。跨边界的切出只计各段交集。剩余时间可能包含尚未观察到的等待。修改绘制顺序时应同步更新映射。

## 命令缓冲前后的切换

同一轮提供 `frame_log`，且每个被测帧的主通道都能唯一匹配一对 `start_cmd_buffer` 和 `end_cmd_buffer` 时，`analyze_switches` 另写入 `command_windows`。适用于用单条命令缓冲记录整帧 GPU 计时区间的 M60。主绘制窗口从第一条 Opaque 绘制开始，到主 RenderPass 结束。前段还可能包含阴影和草地计算，后段还可能包含最终呈现。

命令缓冲时长减去本帧 GPU 时间得到两端合计的额外时长。为避免把帧外等待算入帧内，工具从两端各排除这段时长并计入 50 ns 的打印舍入误差，再与已验证的主绘制窗口合并。`before_ms`、`main_ms`、`after_ms` 的和为 `lower_ms`。`upper_ms` 取命令缓冲内的切出交集与计时上限的较小值。上下界只描述记录到的切出与帧计时的重叠，不包括未被快照捕获的切换，也不能指认切入的进程。正式排名仍用关闭跟踪的整帧 GPU P95。

## 移动路线的 TileDeferred 慢帧

`tile_route.py` 适用于带切换时间戳的 Turnip、单命令缓冲、四次绘制的 SYSMEM 主通道和软件草地。先从相同着色器的 ISA 采集目录取得 `raw/index.tsv`。脚本默认分析预热 120 帧之后的 7,200 帧。

```powershell
python tools/android/tile_route.py "$run/route-switch" --isa "$run/isa/raw/index.tsv" --serial $serial
python tools/android/tile_route.py "$run/route-switch" --isa "$run/isa/raw/index.tsv"
```

第一条会占用真机并要求新的目标目录。第二条只从现有 `trace.txt` 和 `frame.log` 复算。两条都写出 `tile_frames.csv` 和 `tile_route.json`。缩短路线时给两条命令传入相同的 `--frames`。

每帧按导出哈希匹配草地清理、草叶计算、Opaque、Alpha、草地合成和光照。以整帧 GPU 时间选出同一批最慢 5%，再比较各段均值。每段的 `*_ms` 已扣除记录到的切出交集，`*_switch_ms` 为交集本身。切换快照先取并集，跨越两个阶段的时间按边界分摊。丢失草地工作、程序不匹配或时间窗口越界会导致校验失败。

做草地遮挡对照时，用 `tile_route.py` 逐帧核对顺序。支持 Opaque → Alpha → 草地 → 光照和草地 → Opaque → Alpha → 光照两种布局。CSV 中 `grass_first` 为 1 时，`to_opaque_ms` 记录草地到 Opaque 的间隔，`to_grass_ms` 为零。为 0 时，`to_grass_ms` 记录 Alpha 到草地的间隔，`to_opaque_ms` 为零。JSON 中 `grass_first_frames` 统计前置草地的帧数。`opaque_probe.py` 单独执行时仍假定第一次绘制为 Opaque。新增深度绘制时需另查 `tiledRender` 和实际绘制次数，避免把 GMEM 分块重放当作同一条 SYSMEM 时间线。

`tile_boundary_ms` 是 TileDeferred 计时中未被草地清理开始至主通道结束覆盖的部分。`outside_ms` 是其余帧时间减去主窗口之外可确认的切出。两项都可能包含未识别的等待。用它们加上 13 个阶段的剩余时间以及 `switch_min_ms` 可还原整帧 GPU 时间。此诊断影响执行节奏，最终收益以关闭跟踪后的独立运行判断。

### 检查命令之间的间隔

已有带切出快照的完整 SYSMEM 路线时，可以使用同一次构建的 ISA 索引离线复算。

```powershell
python tools/android/tile_route.py $run --isa $isa/raw/index.tsv --frames 7200 --gaps
```

`--gaps` 统计同一命令缓冲内相邻顶层事件之间的间隔。渲染通道按一个事件计算，忽略内部 IB 和绘制的打印顺序，排除命令缓冲首尾未覆盖的时间。计算着色器由哈希识别，主通道用 TileDeferred 标识。其他渲染通道如有已知片元程序，以第一个可识别入口标注。不同通道可能共用入口。

CSV 的 `cmd_gap_count` 记录间隔数，`cmd_gap_switch_ms` 为间隔与已知切出的交集，`cmd_gap_ms` 为扣除交集后的总时间。JSON 的 `command_gaps` 按相邻事件汇总，同一帧重复出现的间隔累加，未出现计零。慢帧由整帧 GPU 时间选取。以上间隔已包含在原时间线内，请勿重复累加。它们可能包含命令执行、同步或未记录的切出，无法直接测量硬件空闲率或推算移除屏障的收益。

### 检查后处理慢帧与 GPU 切出的重叠

对带有切出记录的 M60 路线使用 `--post`，它会同时启用 `--gaps`。仅适用于 TileDeferred 后依次执行 AO、四次透明物体可见性更新与 Forward、TAA、Bloom、FinalColor、清屏和 blit 的布局。工具逐帧核对 16 个事件及 7 个通道的计时，入口、顺序或计时不匹配时会报错。直接写交换链的路线不适用。

以 `AOPass` 为例，`AOPass_ms` 是通道时间戳差值，`AOPass_switch_ms` 是从第一个事件开始到最后一个事件结束与已知切出的交集，包含事件之间的间隔。`AOPass_net_ms` 从通道耗时中扣除上述交集，仍包含未观测的等待和边界时间。`AOPass_boundary_ms` 是通道计时超过事件窗口的部分。`clear_color_image_net_ms` 和 `blit_image_net_ms` 分别统计 Present 内的两项操作。所有列都是已有时间线的细分，不能与整帧时间相加。比较 `all_frames` 与 `slowest_5pct` 的同一列均值时，慢帧由整帧 GPU 耗时选取。

### 区分同入口的多个着色器版本

在 `tile_route.py` 命令末尾添加 `--programs`。CSV 会附加两个草地计算阶段和四个绘制阶段各自的 `_digest` 列，按实际执行的 CS 或 FS 二进制哈希记录。顺序变化时仍按程序入口对齐。多条管线共用同一份 ISA 时只统计一次。若同一哈希对应多个不同入口名，仅靠该记录无法判断主通道阶段，分析会拒绝含有此歧义的帧。

JSON 的 `programs` 按阶段及哈希列出匹配的可执行项、绘制或派发净时间、已观测切出、整帧和 TileDeferred 时间分布。每组 `slow_frames` 统计该程序落在整条路线最慢 5% 内的帧数。不同阶段的整帧分布包含相同帧，不能相加。对照实验还应检查这些帧的相机位置、几何工作量以及其他阶段的哈希。

## Turnip 同步与缓存指令计数

使用带有 `p13data` 标记的诊断驱动，在 M60 单主命令缓冲模式下同步采集 `print,indirects` 跟踪和应用帧日志。原版 Turnip 不提供此字段。使用同一次运行的 `trace.txt` 和 `frame.log`。

```powershell
python tools/android/turnip_packets.py $run --warmup 120 --frames 360
```

按包含六附件主通道的命令缓冲顺序对应帧号。预热帧计入序号，允许预热时缺少部分通道。测量帧要求前 34 个时间戳依次对应 17 个固定通道，最后一组为通道外录制的指令。命令缓冲时长比 GPU 帧时间短超过 0.1 微秒或长超过 0.25 ms 时，拒绝本次关联。这个经验阈值用于排查错帧，合法的长尾也可能触发。

驱动在 `end_cmd_buffer` 写出 18 组以斜杠结尾的十进制数，每组以点分隔，顺序与脚本的 `FIELDS` 一致。`calls` 是屏障调用数，`global/images/buffers` 是三类屏障条目数，`broad` 统计两端均使用 ALL_COMMANDS 的图像屏障。`wfi` 是显式 CP_WAIT_FOR_IDLE 的录制次数，分为时间戳路径 `stamp`、缓存处理路径 `flush` 和其余 `other`。`cond` 是缓存处理路径中的条件子通道等待。`me` 和 `mem` 分别统计显式 CP_WAIT_FOR_ME 和 CP_WAIT_MEM_WRITES。`clean/inv` 为缓存清理和失效事件，C、D 后缀指颜色及深度 CCU。`descriptors` 统计无绑定描述符失效操作。

`packet_frames.csv` 和 `packet_scopes.csv` 分别按整帧和通道输出，`packets.json` 比较全部帧与按整帧 GPU 时间选取的最慢 5%。驱动按 CPU 录制位置归类，包含条件包，未展开 GMEM 重放、二级命令缓冲和隐式等待。驱动可能推迟处理屏障，录制通道与请求通道可能不同。次数无法换算成 GPU 等待时间。性能结论需使用关闭诊断的独立安装包复核。

### 在改动前估算整帧收益门槛

从一轮关闭诊断的计时结果中选取连续帧。输入 CSV 至少包含 `frame` 和 `gpu_ms`。如果用 `route_frames.csv`，先确认来自普通计时轮。多轮分别计算，保留每一轮自己的慢帧。

```powershell
python tools/android/gpu_budget.py "$run/route_frames.csv"
python tools/android/gpu_budget.py "$run/route_frames.csv" --weight TileDeferred --gain-ms 0.1 --overhead-ms 0.05
```

默认每帧的工作量为 1，目标为整帧 GPU 时间降低 0.1 ms，预算为 1000/60 ms。也可以用 `--weight` 指定每帧工作量列。传入通道毫秒数时，结果表示该通道需要缩短的比例。传入预计可跳过的顶点数时，结果表示每个顶点需要节省的毫秒数。未命中填 0，缺失或无效的样本不能填 0。

- `required_saving_ms_per_unit` 给出整帧 P95、P99 或最大值分别达到指定改善所需的最低单位收益。若未命中的帧已使目标无法达到，则为 `null`。如果按通道耗时计算的比例大于 1，即使消去整个通道也不够。
- `added_cost_limit_ms_per_unit` 给出在 `--limit-ms` 以内能额外增加的单位成本。若为 `null` 且 `added_cost_unbounded` 为假，未增加工作就已超出该分位预算。该标志为真时，零工作量的帧已足以满足这个分位要求，仍需检查最大值和超时帧数。
- 两种估算都在每帧加上 `--overhead-ms`，再按该帧的工作量线性增减耗时。工具允许帧的排序变化。它不模拟 GPU 调频、执行重叠、抢占或温度变化，不能作为真机性能和呈现稳定性的验收结果。

## 离线复算

```powershell
python tools/android/gpu_layers.py --index $run/isa/raw/index.tsv --log $run/detail/frame.log --trace $run/detail/trace.txt --timing $run/timing/frame.log --warmup 120 --frames 720 --out $run/recomputed.json
python -m unittest discover -s tools/android -p test_gpu_layers.py
python -m unittest discover -s tools/android -p test_sdpcli.py
```

复算时若采集了第四轮，在 `gpu_layers.py` 命令末尾加上 `--counters "$run/counters"`。保留原始 `timing/frame.log` 作为 L4 输入。需要合并 KGSL 探测时再传入同设备的 `--kgsl`。

[Vulkan 查询规范](https://docs.vulkan.org/spec/latest/chapters/queries.html)说明了流水线统计和查询可用性的语义。对比时同时保留驱动版本、运行配置、场景、着色器哈希与实际样本数。
