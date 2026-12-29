# FrontierRenderer 长任务清单

分支 `dev_frontier` · 实现基线 `acee99f` · 当前进度 **41/45** · 下一项 **X01**

[续做记录](#执行与续做) · [Phase 1](#phase-1-统一光照核心) · [Phase 2](#phase-2-虚拟化场景) · [实机验收](#x-实机验收与交付) · [远端交付](#远端交付) · [判定标准](#如何判定通过) · [复现命令](#复现入口) · [X01–X04 采集与配对](frontier-validation.md)

目标是先完成统一光照核心，再让同一套光栅与光追管线按需加载大场景。Metal 4 原生运行，保留 D3D12 行为。最终以两端相同输入下的 DiagnosticRaster、PathTracing、HybridRT 实际输出验收。

## 直接交给 /goal

```text
/goal 在 Opticks 的 dev_frontier 分支按 docs/frontier-goal.md 持续实现并验证 FrontierRenderer。先读清单、续做记录和当前 git diff，从第一个依赖满足且未验收的任务开始。优先完成 Phase 1 六项能力，通过 F01 后推进 Phase 2 六项能力，最后完成跨后端验收。保留 D3D12、Mac 的 MTL4FXTemporalDenoisedScaler 和独立参考 PT。每个功能都要有实际实现和回归测试，每项验收通过后回填证据并继续，不要以开关存在、编译成功或单帧截图代替验收。外部资源缺失时只标记受影响项，继续所有可独立完成的工作。禁止放宽阈值掩盖回归，禁止把未验证项标为完成。保留已有改动。全部 45 项验收通过后，提交本任务的代码、测试和文档，推送到 origin/dev_frontier，核对远端分支与本地交付提交的完整 SHA 一致，回报提交链接后才算完成。
```

全表共 **45 项**，含测试起点 3 项、Phase 1 共 22 项、Phase 2 共 16 项、实机验收与交付 4 项。只执行统一光照时，可把目标范围改为 **A01 至 F01**。断点续做沿用同一份清单。

| 执行顺序 | 交付结果 | 何时进入下一步 |
| --- | --- | --- |
| A01–A03 | 可重跑的基线、对照场景和指标 | 新旧结果能区分材质、采样和滤波差异 |
| B → W → C → R → G → P | 材质、全弹射调度、辐射缓存、ReSTIR、引导、预算 | F01 核对六项联合运行 |
| V → D → M01–M02 → L → T → S → M03 | 几何、簇层级、驻留基础、GPU LOD、纹理、光追几何、统一预算 | F02 核对连续移动和资源压力 |
| X01–X04 | Metal 4 与 D3D12 实机对照、长测和交付记录 | 两端验证通过后执行远端交付 |
| 远端交付 | 将已验收版本推送到 `origin/dev_frontier` | 核对远端提交并回报链接，关闭总目标 |

X01 可在 A01 后提前做。每次共享着色器、资源布局或参数变化后更新两端构建。缺少 Windows 设备不阻塞本地 F01 和 F02。

## 基线与已知差距

依据 [能力实测](frontier-capabilities.md)、[Metal 4 路径](frontier-metal.md) 和 [Windows VB2 与 Bistro 验收](frontier-vb2.md)。以下是历史结果，后续每次验收另存数据。

| 基线 | 已有证据 | 后续要证明的事 |
| --- | --- | --- |
| macOS，M3 Ultra | Arm64 Release，9 项 CTest 通过。四个视角，每种滤波器 52 张预览 | 新功能开启后仍能通过三模式、多视角及运动回归 |
| 光照 | `rt_wavefront` 仅拆分每个分量首样本的第一次次级求交。缓存为 8 MiB。路径复用仍有偏，引导仅用屏幕历史 | 所有弹射实际进入队列，跨视角复用有收益，能量偏差可量化 |
| 场景 | Sponza 基础三角形 262,204 → 186,227，基础纹理载荷 192 → 59.1 MiB，细页常驻 252 / 5,376 | 当前在上传时选取。后续要在同一会话内完成按需换入、淘汰和回收 |
| 性能 | MetalFX，960×540 输出。光照与分页联合配置 GPU 图中位数 19.76 ms。另一次 80 帧预算测试中位数 17.66 ms，P95 为 36.62 ms | 预算测试未开启场景虚拟化。末 8 次读数中位数 15.31 ms 不足以证明稳定 60 FPS |
| 跨后端 | 8 个入口编译为 DXIL。Mac 上的 REBLUR 与 MetalFX 已做对照 | 当前提交仍缺 Windows D3D12 实机对照，旧 Bistro 数据仅供追溯 |

## 执行与续做

1. 先读 `git status -sb`、`git log -1` 和当前改动。保留本地工作，基线提交只用于比较。任务编号固定，新增工作追加子项。
2. 每项先记录失败用例或缺失指标，再实现、实跑、复查输出。只在对应验收通过时勾选。测试或依赖改变使旧证据失效时重开相关项。
3. 把运行产物放在 `out/frontier-goal/<任务号>/<版本>-<运行号>/`。保存命令、提交及未提交差异摘要、设备与驱动、资源哈希、相机、参数、实际路径、日志、关键图和指标。此目录被 Git 忽略，清单里也要保留关键结论和复现入口。
4. 先排查可修复失败。外部阻塞记录缺少什么、恢复条件和最后一次尝试，保持复选框未选。继续依赖已满足的任务。只剩外部阻塞时报告实际边界。
5. 每项结束在复选框下追加一行 `证据｜版本｜复现命令或脚本｜实际值与阈值｜产物路径`，更新下表的最新交接。阶段结论写入 [能力实测](frontier-capabilities.md)。恢复时先复核上次失败或最近通过的最小用例。

| 状态 | 任务 | 版本与证据 | 结论或阻塞 | 下一步 |
| --- | --- | --- | --- | --- |
| 已验收 | F01、F02 | [Metal 4 合并复测](#metal-4-合并复测)，见两项下的 c7cf8bb 证据 | 单项、联合和长测均已复核。未达到建议帧率，冷编译超时及 Bistro 严格残差保留 | 继续实机验证 |
| 待外部验证 | X01、X02 | [实机流程](frontier-validation.md) · `out/frontier-goal/X01/c7cf8bb-preflight` | 2026-12-28，`rex hosts` 无可用 Windows 主机。Win64 交叉构建已过，缺 Windows 原生基线与候选运行数据 | 使用同源包，分别实跑两次 CTest、版本差异与双端场景配对 |
| 待实机恢复 | X03、X04 | `out/frontier-goal/X03/c7cf8bb-{visible,offscreen}` | Mac 长测出现 Metal 4 队列超时，窗口计时受遮挡影响。缺 Windows 结果 | GPU 恢复后先复跑小场景和 16 秒短测。通过后再跑小时压测，窗口另约可见时段 |

### Metal 4 合并复测

2026-12-28，Apple M3 Ultra，arm64 Release。保留 ce074a1 的原始测试基线，分支快进至 c7cf8bb 后叠加本地实现。以下为部分验证，旧版验收不可直接作为合并版签收。证据根目录为 `out/frontier-goal/metal-merge-c7cf8bb/`。

- F01｜`frontier_phase1.py --only modes joint materials normals`，默认构建走 MTL4FXTemporalDenoisedScaler。另用 NRD 构建指定 REBLUR 复测 modes、joint。两种构建各 30 组开关组合通过，联合硬件与 VB2 的 MAE 均为 0。7 个场景验证参考 PT 独立性，70 项材质检查、24 项双接口逐值比较及 36 项法线、粗糙度、遮罩检查通过。默认和 NRD 的 CTest 为 13/13、14/14。见 `merged/`、`merged-reblur/`、`merged-ctest-{OFF,ON}.log`。
- 回归定位｜`phase1/` 保留薄玻璃全黑及预算导致原生分辨率抖动的失败，`fixed/` 保留涂层误读为高光色的失败。无环境、无烘焙数据时，光栅用环境常量近似薄片透射。显式 rt_upscale 仍支持原生 AA，预算自动重建仅在降分辨率时生效。光栅把分层标记 -8 作为底层材质，HybridRT 仍走分层查询。
- 预算｜`frontier_phase1.py --only budget` 与 Bistro 采集并发时，560 帧压力测试末段射线数未稳定，保留 `merged-budget/`。结束并发采集后同一程序独立复测，limits 和 pressure 都通过，末 32 帧均为 1.0 倍分辨率、4 条射线、压力 0。见 `solo-budget/suite.json` 和 `solo-budget/budget-pressure/pressure.json`。
- F02｜`frontier_scene_joint.py` 全量和受限各连续 1,024 帧，24 个停靠点，受限几何、AS、纹理淘汰各 839、764、376 次，BLAS refit 1,978 次，末帧占用 66,191,044 B，运动 MAE P95 为 0.002106 以下。见 `merged-travel/travel.json`。
- Bistro｜按 [咖啡厅场景](frontier-bistro-quality.md) 生成 146 灯输入和 4 个局部探针、28 个灯罩配置。首轮 `quality/` 的光栅 Local 全黑。修复 MSL 灯光步长及聚簇开关与片元读取不一致后，`merged/modes/local-lights.json` 的红绿点光和蓝色聚光均有贡献，两个可见性后端分别逐值验证开关聚簇等价。保留动态预算入口 `frontier_budget.py`，四路径性能测试改用 `frontier_bistro_budget.py`。
- Bistro｜`frontier_quality.py --matrix` 两轮各 15 个通道、75 张 EXR 通过默认检查。末轮四路径合成相对 L1 最大 0.02497% < 0.2%。`--check-only --strict` 两轮均失败。硬件和 VB2 的 HybridRT 合成首轮各 7 个颜色分量超差，末轮各 1 个，坐标 (392,87) 绿色残差 7.153e-7，两轮符号相反。光栅两路径均为 0。保留 `cafe-quality/`、`merged-quality/` 下的 `lighting.json`、`composition-outliers.json` 及 `strict.log`、`merged-strict.log`。未判定原因或更改容差。
- 主工作区｜`build-frontier-arm64` 已重建 Viewer 和 Blender 插件。开启 Metal API 与 Shader 验证，CTest 14/14，三灯回归包含关灯对照及四种配置，见 `main-ctest.log`、`main-lights/local-lights.json`。未在合并后进行 Blender 宿主全回归和 Windows 实机验收。

### c7cf8bb 工作区复验

以下路径相对 `out/frontier-goal/F01/`。修复前两次失败均保留在 `c7cf8bb-metal1/phase1/`。初轮与其他诊断有重叠，计时以独占复跑为准。

- `restir-stages/changes` 在切镜和换灯后第 32 帧复用 5,335 个样本，最大年龄 5。`timeline-trace/refit` 第 45 帧记录为 Hybrid 6。两处均使用被历史重置的帧号。将 GPU 代次和时间线绑定到连续提交序号，保留独立可重置的随机采样序号及零历史标记。`c7cf8bb-phase/stages/changes/render.log` 第 31 帧复用 5,335，第 32 帧重置 5,335，复用和年龄均为 0。
- `c7cf8bb-metal1/probe.patch` 仅用于隔离构建。三轮在同一帧读回 Raw、直接漫反射和高光、间接漫反射和高光及自发光。硬件与 VB2 各三轮均 0 分量超差。交叉使用相邻两轮分项时，两种路径分别出现 6、10 个超差分量，直接光和自发光逐值相同，只有两项间接光变化。见 `same-frame.json`。此诊断没有通过跨进程严格检查，次级光差异的根因仍待定位。
- `frontier_quality.py --matrix --check-only --strict` 复核原 75 张 EXR。保留全部旧指标，增加最大超差坐标、通道、原值、各项与容差。硬件和 VB2 在 (392,87) 的绿色通道残差均为 7.153e-7，超过 6.338e-7，分项中仅间接漫反射非零。见 `c7cf8bb-phase/diagnostics/lighting.json`。
- Mac 上设置 `DYLD_LIBRARY_PATH=/usr/local/lib` 使 Slang 找到本机 DXC。`frontier_dxil.py --runtime` 通过 14 个入口编译及反射预检，见 `c7cf8bb-metal1/runtime/dx.log`。未验证 Windows 运行时。

## A / 测试起点

- [x] **A01** 固定输入。记录相机 `camera0`、`camera3`、`wallcamera2`、`frontier-masked` 和联合测试的 `camera.gltf`。核对外部几何、纹理和环境哈希，运行下方基线命令。检查实际后端、渲染路径、滤波器和输出尺寸。缺失资产时保留原场景待验，先用可生成的小场景推进。
  - 证据｜ce074a1｜下方基线命令及 python3 tests/render/frontier_baseline.py <run>｜9/9 CTest，双滤波各 27 项、52 张 PNG、44 张 HDR。四相机与联合输入和先前记录一致，pt64 SHA-256 与文末一致｜out/frontier-goal/A01/ce074a1-OxFs2K/audit.json

- [x] **A02** 建立可重复的小场景。至少包含白炉与材质球、薄墙与移动遮挡物、镜面与粗糙反射、玻璃、暗室小窗、密集实例和跨页棋盘格。每个用例有已知预期或独立参考，提供固定相机和可重复的移动轨迹。
  - 证据｜ce074a1 + 工作区｜python3 tests/render/frontier_replay.py $viewer <run> --test fixtures｜8 个生成场景分别核对 PT64、17 帧连续相机和一次场景上传。白炉误差 0 ≤ 0.005，遮挡物独立移动通过｜out/frontier-goal/A02/ce074a1-r2/fixtures.json

- [x] **A03** 扩展测试输出。PT 已有 `pt_seed`，另为 HybridRT 提供可复现的独立种子。保存降噪前 HDR、分量、法线、深度、运动、最终显示图和时间序列。提供局部误差图与机器可读报告。故意改变相机或停用被测路径时测试必须失败。
  - 证据｜ce074a1 + 工作区｜python3 tests/render/frontier_replay.py $viewer <run> --test channels｜9 通道各 5 位姿，固定种子可重现，换种子有差异，错误相机及 VB2 路径被拒绝，保存分块误差图｜out/frontier-goal/A03/ce074a1-r2/channels.json


## Phase 1 统一光照核心

### B · Unified Material / BSDF System

入口为 [材质解码](../shaders/material_surface.h)、[共享散射函数](../shaders/intro/frontier_transport.slang) 和 [参考积分器](../shaders/intro/intro_reference_pt.slang)。

- [x] **B01** 统一硬件 GBuffer、VB2、RT 命中的材质语义。覆盖金属粗糙度、镜面光泽度、F0、切线空间、正反面法线、遮罩、发光、透射、纹理梯度和颜色空间。用相同表面的属性图定位解码差异，保留原有材质资产兼容性。
  - 复测｜ce074a1 + 工作区｜tests/render/frontier_materials.py $viewer <run>、文末全回归及 frontier_dxil.py｜70/70。3 条光栅路径相对独立 PT 覆盖差 0，法线 MAE ≤ 0.000019，4 视角 VB2 对硬件最高 0.000096 < 0.003。9/9 CTest，双滤波各 27 例和 52 张预览，9 个 DXIL 入口。修复退化 UV 并淘汰旧缓存，PT64 哈希因双面、法线与线性光 mip 改为 fb78fa04…，保留 A01 参照｜out/frontier-goal/B01/{ce074a1-e/assertions.json,ce074a1-UrZw6s/audit.json,ce074a1-d/dxil}
  - 复测｜ce074a1 + 工作区 C13–C15｜frontier_normals.py，先测旧程序再复测｜正反面与镜像等 12 组法线一致。分组 VB2 在均匀三角形对角线处由 198 个像素误差超过 0.005 降至 0，诊断视图 447 → 0。有法线纹理时硬件粗糙度峰值 0.36841，分组对硬件最大误差 0.004151。10 组粗糙度检查均通过｜out/frontier-goal/B01/ce074a1-{c12,facing}/orientation.json、B01/ce074a1-pilot-seam-{demand,edges}/roughness.json、F02/ce074a1-gated-edges/normals/{orientation.json,edges/roughness.json}
  - 部分验证｜ce074a1 + 工作区 C15｜frontier_normals.py 新增的横竖遮罩条纹场景及四视角首交复查｜旧程序在两个方向各丢失 5,805 个前景像素。遮罩相机 PT 对硬件光栅有 519 个法线方向相反，1,360 个像素深度差超过 0.1。重新验收此项及联合配置｜out/frontier-goal/B01/ce074a1-alpha-lab/{fixtures-base/cutouts.json,base/mat.json}、X02/ce074a1-c15-preview-coverage/report.json
  - 证据｜ce074a1 + 工作区 C16，源码 93a9d8e113ac｜独立解包后执行 frontier_materials.py、frontier_normals.py｜70 项材质检查通过。默认与 NRD 版分别通过 12 项法线、10 项粗糙度、14 项遮罩检查。每方向 2,032 个实心、2,032 个空洞像素全部正确。每种路径的前景均为 5,805 个像素，全图分类差异为 0。普通场景 PT64 和两份 PT Albedo 保持原始字节不变｜out/frontier-goal/B01/ce074a1-c16-clean/{materials/assertions.json,{default,normals}/{orientation.json,edges/roughness.json,coverage/cutouts.json}}、B01/ce074a1-alpha-lab/split-beauty/comparison.json

- [x] **B02** 建立统一的散射求值、采样、PDF 与事件类型接口。区分离散透射概率和连续方向密度。让直接光、后续弹射、重连和引导共用定义。白炉、PDF 积分、采样频率、极端粗糙度和掠射角测试无异常能量或非有限值。
  - 证据｜ce074a1 + 工作区｜tests/render/frontier_bsdf.py $viewer <run>、Metal API 和 Shader Validation 复跑、frontier_dxil.py｜16 组 × 8 种子 × 16384 次，频率最大误差 0.00201 < 0.005，方向 PDF 与独立积分误差 0.00206 < 0.012，能量误差 0.00126 < 0.012。掠射白炉 1.80878 → 0.99366，镜面 0.99987。离散事件密度为零，记录拒绝样本｜out/frontier-goal/B02/{ce074a1-before,ce074a1-r2,ce074a1-validation}/transport.json

- [x] **B03** 补齐分层材质和介质边界。先实现涂层与透射贴图，再覆盖 IOR、厚度、吸收、全反射、嵌套介质和透射阴影。用平板、嵌套玻璃及粗糙介质验证折射方向、能量和出入栈。单独记录光栅近似。
  - 证据｜ce074a1 + 工作区｜tests/render/frontier_media.py $viewer <run>、frontier_dxil.py｜5 个材质场景各 8 种子，中心区域 PT 与 Hybrid 最大通道差 0.00468 < 0.035。Snell 方向误差 ≤ 0.000477，嵌套峰值 2、最终深度 0，全反射阴影为 0，解析阴影最大误差 0.00014。DiagnosticRaster 使用底层，Hybrid 仅对分层像素重取三角形，解析灯阴影几何用直线近似｜out/frontier-goal/B03/ce074a1-r4/media.json

- [x] **B04** 验证三个模式的公共材质输入。DiagnosticRaster 保持其光照策略，HybridRT 和 PT 对同一表面使用一致的散射模型。保留独立参考 PT 及旧版薄片模式，原有不透明场景发生变化时逐项解释差异并补回归。
  - 证据｜ce074a1 + 工作区｜tests/render/frontier_modes.py $viewer <run> 和 --legacy <A01> <B01> <B04>，文末回归｜7 场景 PT 不受实时开关影响。平板 8×8 spp 原始平均与 PT128 MAE 0.02142，薄片 0.01696 < 0.04，保留低采样失败。相对 B01，DiagnosticRaster 和法线逐像素相同。双滤波各 27 例、52 张预览均通过｜out/frontier-goal/B04/{ce074a1-r2/modes.json,ce074a1-legacy/legacy.json,ce074a1-bzrTbp/audit.json}


### W · Wavefront Ray Tracing Architecture

依赖 B02。入口为 [HybridStagePass](../src/render/features/FrontierHybridRT/HybridStagePass.cpp)、[Hybrid 着色器](../shaders/shader.frontier_hybrid.slang) 和 [FrontierRenderer](../src/render/renderer/FrontierRenderer.h)。

- [x] **W01** 定义跨阶段路径状态和队列布局。携带像素、样本、弹射深度、随机状态、吞吐量、PDF、事件、介质和命中信息。核对 C++ 与 Slang 大小、对齐、地址上限和每像素开销。将队列化与自适应采样解耦，以便同样本对照。
  - 证据｜ce074a1 + 工作区｜frontier_wavefront.py $viewer <run> --test layout、renderer_selection、frontier_dxil.py｜修复波前强制自适应和压缩。97×55 三组各 8 帧原始 HDR 逐值相同，GPU 回读 5376、960、1024 槽，索引与状态共 512 B/槽，开启路径复用为 736 B/槽，另 64 B 头，16 B 对齐，最大 192938048 B。越界配置在主机拒绝，9 个 DXIL 入口通过｜out/frontier-goal/W01/{ce074a1-before/unlinked,ce074a1-r1/layout.json}
  - 复测｜ce074a1 + 工作区 C11｜frontier_wavefront.py --test layout、renderer_selection、双构建 CTest｜三组各 8 帧，内联和队列原始输出逐值相同。实测 5376 / 960 / 1024 槽，均为 480 B/槽，最大含头部 125829184 B。使用种子重放路径，命中和阴影按阶段复用存储。默认 / NRD 构建 13/13、14/14｜out/frontier-goal/W01/ce074a1-c11-layout/layout.json、F02/ce074a1-c11-ctest

- [x] **W02** 把 `traceLobe` 中剩余内联循环拆为生成、求交、命中或未命中、着色、阴影、继续与归约。覆盖漫反射、高光和透射的全部样本及弹射。逐层输出输入、终止、继续与阴影计数，验证每条路径恰好消费一次。
  - 证据｜ce074a1 + 工作区｜frontier_wavefront.py $viewer <run> --test bounces、frontier_dxil.py｜6 场景，5 spp × 4 层 × 2 分量各 6 帧。完成回读帧累计生成和归约均为 1,073,920 条，求交 2,336,054，透射 822,882，阴影对 837,308。逐层输入守恒，每路径阶段访问异常和溢出均为 0，原始 HDR 与内联逐值相同，9 DXIL 通过｜out/frontier-goal/W02/ce074a1-r2/bounces.json

- [x] **W03** 采用双缓冲队列、GPU 压缩、按材质或事件分桶及间接派发。复用 RHI 的 `dispatchIndirect`。检查写入到间接读取的屏障、空队列、溢出分批和跨帧资源寿命，正常运行不依赖 CPU 读回计数。
  - 证据｜ce074a1 + 工作区｜frontier_wavefront.py $viewer <run> --test queues、bounces、renderer_selection、frontier_dxil.py、frontier_embed.py｜GPU 双队列按散射事件分桶，四组间接参数独立验证。33×19 强制 64 槽 10 批，17 帧 192 槽 4 批连续视角含 4 空帧，原始 HDR 逐值相同，异常与溢出均为 0。Metal API 和 GPU Validation 复跑通过。9 个 DXIL 入口与 10 个嵌入测试通过｜out/frontier-goal/W03/{ce074a1-r4,ce074a1-validated}/queues.json、ce074a1-r3/{dxil,embed.log}

- [x] **W04** 比较内联与队列后端。固定样本和种子，先关缓存、降噪、复用和自适应，再逐个打开。在小场景覆盖 `rt_samples=1…8`、`rt_bounces=1…4` 与非 8 对齐尺寸。检查每层工作量、无丢样本、无重复累积，保留既有原始 HDR 精确对照。
  - 证据｜ce074a1 + 工作区｜frontier_wavefront.py $viewer <run> --test matrix、features、queues、bounces、layout，文末双滤波回归和 frontier_dxil.py｜97×55 全关 1…8 spp × 1…4 层共 32 组，另 9 组单开与组合原始 HDR 逐值相同。rt_denoise=0 实际跳过滤波。修复首写竞争及跨阶段浮点重排，Sponza 17 个差异像素降到 0。双滤波各 27 例和 52 张预览、9 CTest 与 9 DXIL 通过｜out/frontier-goal/W04/{ce074a1-strict-*,ce074a1-coHhFk/audit.json}，保留失败 features4、fTcJP7
  - 复测｜ce074a1 + 工作区 C12｜frontier_kernels.py，frontier_wavefront.py --test pressure｜14 组通用与专用内核的原始 HDR 和逐帧计数相同。遮罩、透明、玻璃、清漆、非默认 IOR 均走通用材质路径。压力复测另有 5 组通过｜out/frontier-goal/F02/ce074a1-c12-check/comparisons.json、W04/ce074a1-c12-pressure
  - 复测｜ce074a1 + 工作区 C11｜frontier_wavefront.py --test pressure、frontier_kernels.py --control 精简前程序｜5 组各 34 帧，最高压力 3，每组 7934916 次求交，访问异常和溢出为 0，延迟缓存最高 22382，内联和波前的调度一致、末帧逐值相同。与旧版统一入口对比另过 10 组，HDR 及逐帧计数相等｜out/frontier-goal/W04/ce074a1-{c11-pressure/pressure.json,c11-vs-window3/comparisons.json}
  - 复测｜ce074a1 + 工作区 C14、C15｜frontier_kernels.py，frontier_blender.py --programs｜按需加载 16 组对照和两种重建器各 4 个 Blender 场景通过。C15 共 18 组，两轮开关发光面 20 帧，新建管线数 6、4、0、0、0。镜面反射分页纹理 24 帧、8 次上传。两组逐帧 HDR 和计数与统一入口完全相同｜out/frontier-goal/F02/ce074a1-{demand/kernels/comparisons.json,demand/blender/blender.json,gated-edges/kernels/comparisons.json}


### C · World Space Radiance Cache 2.0

依赖 W02。缓存状态与分配见 [FrontierHybridFeature](../src/render/features/FrontierHybridRT/FrontierHybridFeature.cpp)。

- [x] **C01** 扩展世界空间条目，明确入射与出射辐射含义，增加方向分布、方差、样本数和寿命。处理哈希冲突、层级过渡、坐标越界与容量不足。方向光测试中相反方向可区分，碰撞不能串色。
  - 证据｜ce074a1 + 工作区｜frontier_cache.py $viewer <run> --test records、frontier_wavefront.py --test features、renderer_selection、frontier_dxil.py｜64 B 双代世界条目，默认 16 MiB。4096 与 64 槽双室各 24 帧，两侧异色通道均为 0。对向墙正 X 能量份额 0.99932 与 0。方差、样本数、16 帧寿命、冲突替换、三档层级与坐标越界均有回读，9 个功能组合逐值相同｜out/frontier-goal/C01/{ce074a1-r3/records.json,ce074a1-r1/features.json}

- [x] **C02** 实现跨视角复用和动态失效。按几何、光源、材质与遮挡变化更新受影响区域，区分相机切换和场景切换。用薄墙、开关灯、移走遮挡物和相机往返检查漏光、旧光残留与重新收敛帧数。
  - 证据｜ce074a1 + 工作区｜frontier_cache.py --test motion、separated、records、frontier_dxil.py｜46 帧连续回放切镜和返回首帧仍命中 8893、9155 次。关灯首帧至打开前 HDR 全零。移动或改色、开关灯后 ≤1 帧重新命中。另 29 帧双室，移动和改材质各保留 232、398 条，隔墙异色像素 0，发光体变化重建全表，9 个 DXIL 入口通过｜out/frontier-goal/C02/ce074a1-accept-{motion,separated,records}

- [x] **C03** 对比关闭、冷启动、预热与动态更新。记录命中、拒绝、刷新、淘汰、实际节省的深层射线、GPU 时间、内存和对 PT 的误差。验证直接光没有重复计入。未测得净收益的配置保持可选。
  - 证据｜ce074a1 + 工作区｜frontier_cache.py --test performance 和 quality，frontier_dxil.py｜193×109 暗室 32768 槽，关闭和开启各 3×(120+600) 连续帧。深层求交减少 51.46–51.51%，额外 4,859,296 B。整图 GPU P50 关闭 1.899–1.929 ms、开启 1.915–1.942 ms，无稳定净收益，默认关闭。8 种子 PT128，原始平均 HDR 的冷、热、关闭 MAE 分别 0.003346、0.003557、0.003621。直接分量和单层输出逐值相同，动态 8 个关键帧另对照 PT128｜out/frontier-goal/C03/{ce074a1-perf1/performance.json,ce074a1-quality1/quality.json}


### R · 完整 ReSTIR GI / PT

依赖 B02、W04。先关闭缓存、引导和降噪验证估计器，随后检查与 C 的组合。

- [x] **R01** 明确 GI 与 PT 的候选分布、目标函数、权重和、有效样本数、归一化、路径测度和零概率处理。用可枚举的小路径集合做 CPU 对照，校验 GPU 的选中频率及期望贡献。
  - 证据｜ce074a1 + 工作区｜frontier_restir.py --test distribution、frontier_wavefront.py --test features、frontier_dxil.py｜GI 和 PT 各 8 种子共 4,194,304 次。独立 CPU 穷举校验 GPU，最大选中频率误差 0.000554 < 0.005，权重和误差 0.00872 < 0.035，贡献误差 0.00256 < 0.012，退化、雅可比互逆和 MIS 通过。真实暗室使用相同权重函数，复验不一致 0。保留小样本失败｜out/frontier-goal/R01/ce074a1-{r1,r2}/distribution.json、R02/ce074a1-r1

- [x] **R02** 分离 GI 初始候选、时间复用、当前帧空间复用与最终可见性验证。读写分代，处理遮挡解除、法线变化、运动、形变与相机切换。单独开关各阶段，检查拒绝原因、历史年龄和错误复用。
  - 证据｜ce074a1 + 工作区｜frontier_restir.py --test stages、distribution，frontier_wavefront.py --test features｜GI 时间、当前帧邻域和最终复验 8 组合各 20 帧。初始路径与关闭复用相同，首帧空间复用有效，16 帧谱系重置，复验差异 0。46 帧同会话真实顶点形变、移动、切镜和灯光材质更新时，时间单开与无复用结果在变更帧逐值相同。GI/PT 内联与队列对照通过｜out/frontier-goal/R02/{ce074a1-r2/stages.json,ce074a1-r1/features.json,ce074a1-distribution}

- [x] **R03** 扩展 PT 至支持深度内的路径重放、重连和混合映射。覆盖不同前缀、锐利高光链、透射与发光终点。验证正反映射、雅可比、可见性和 MIS。不可映射路径保留正确的新样本贡献，报告各类路径的成功与回退计数。
  - 证据｜ce074a1 + 工作区｜frontier_restir.py --test shifts 和 stages、frontier_wavefront.py --test features、frontier_dxil.py｜三种映射、1–4 弹射、各取 8 帧。混合 71605 对，正向 37758、反向 37621，玻璃 9451、锐利前缀 29491、发光终点 2860、前缀改变 23439；遮挡拒绝 1179，互逆与 MIS 错误 0。纯镜面 82177 对全部回退，新样本 HDR 逐值不变。三模式内联复验与队列无复验完全相等，Sponza 第 2、8 帧也一致。保留首次读数不足及零天空用例｜out/frontier-goal/R03/ce074a1-{r3/shifts.json,stages,features,sponza,r1/dxil}

- [x] **R04** 独立验证偏差和方差。用多种子高采样 PT 或解析场景验证全图与暗部、镜面、玻璃区域。分别测试仅时间、仅空间、组合与无复用。权重截断、历史上限及缓存近似单列，不能用降噪后的 MAE 证明无偏。
  - 证据｜ce074a1 + 工作区｜frontier_reuse_quality.py、frontier_restir.py --test shifts 与 stages、frontier_wavefront.py --test features、frontier_modes.py、frontier_cache.py --test quality、frontier_dxil.py｜161×91 两场景，四组合各 8 种子 × 16 帧，独立 PT 8×256 spp。逐 RGB 95% 偏差区间最大端点绝对值，全图 0.000599 < 0.010，暗部 0.000048 < 0.0025，镜面 0.001680 < 0.015，玻璃 0.000557 < 0.002；全部配对增量 < 0.000289。修复末端直接光 MIS，镜面峰值 76.375 → 1.332 < 4。组合复用暗部方差 6.25e−5 → 2.48e−5。无缓存、无降噪、权重未裁，保留时域组上限与相关性说明。受影响回归通过｜out/frontier-goal/R04/ce074a1-{q1/quality.json,pilot,depth,terminal,mis,shifts,sequence,feat,modes,cache}


### G · Path Guiding

依赖 C01、W04、R01。当前入口为 `proposeDirection`。

- [x] **G01** 将引导从单像素上一帧后缀扩展为可跨视角训练的世界空间方向分布。独立管理训练与采样代次，允许关闭 ReSTIR 和辐射缓存后单独运行。检查训练样本来源、老化及动态失效。
  - 证据｜ce074a1 + 工作区｜frontier_guiding.py --test records、movement，frontier_wavefront.py --test features，frontier_dxil.py｜独立 32768 槽双代，每格 32 方向，暗室有能量 3641 槽。3 样本、PT 复用和 4096 槽波前的训练表逐值一致。高粗糙房间排除 219682 次缓存命中。两次切镜当帧 6437、8244 次引导抽样，离开视野后 783 槽过期，形变、灯光、移动、材质变更时与无引导逐值一致。Sponza 第 2、8 帧内联与队列 HDR 无差，DXIL 9 入口通过。保留首次无缓存查询用例｜out/frontier-goal/G01/ce074a1-{r2/records.json,motion/movement.json,features,sponza,r1/dxil}

- [x] **G02** 在符合条件的多次弹射上混合 BSDF 与引导提案，保留完整采样支持。对两个分支求同一混合密度，正确处理镜面离散事件、零能量和无训练数据。用已知方向分布验证 PDF 和抽样频率。
  - 证据｜ce074a1 + 工作区｜frontier_guiding.py --test probability 与 records，frontier_wavefront.py --test features｜8 种子，漫射和混合各 1048576 次抽样。与独立 GGX 积分对比，方向频率误差最大 0.000609、事件 0.000293、条件及混合 PDF 归一化误差 0.000525，均 < 0.002；能量 95% 区间端点绝对值 ≤ 0.001669 < 0.004。离散镜面质量为 1，零能量保留 BSDF，零概率区间抽中 0 次。首轮有 1 次越界，已修复并保留失败。4 深度抽样与调度复测通过｜out/frontier-goal/G02/ce074a1-{r1,r2/probability.json,stable,queue}

- [x] **G03** 用暗室小窗、遮挡变化和视角往返比较等射线数、等 GPU 时间的误差与方差。分别报告冷启动和预热结果，验证与 R、C 联合开启时没有重复权重或自反馈增亮。
  - 证据｜ce074a1 + 工作区｜frontier_guide_quality.py --test quality 和 performance｜暗室、侧视、返回、遮挡、解除 5 状态，8 种子，独立 PT 256 spp，冷启动和预热分列。最大实测射线差 0.961% < 1%，图时间差 2.755% < 3%。与 R+C 联用的等射线均方误差比 0.961–0.998，等时间 1.002–1.028，无等时净收益，配对增亮 95% 区间端点绝对值 ≤ 0.000342 < 0.0015。独立引导 193×109，三轮各预热 120 帧加 600 样本，中位开销 0.14–0.27 ms，保留关闭默认｜out/frontier-goal/G03/ce074a1-{q1/{quality,budgets}.json,timing/trials.json}


### P · GPU Performance Budget

计时接入可从 A03 开始。入口为 [FrameRecording](../src/render/frame/FrameRecording.cpp) 和 [RenderHost](../src/integration/RenderHost.cpp)。

- [x] **P01** 逐帧记录 CPU 提交、上传、AS 构建、VB2、各弹射、缓存、复用、降噪、重建、后处理和呈现。对齐提交帧号与延迟回读，统计缺失读数。异步队列用实际重叠时间计算关键路径，避免重复相加。
  - 证据｜ce074a1 + 工作区｜frontier_timeline.py --test trace / present，MetalFX、REBLUR、Metal API + Shader Validation｜异步和串行各 12 帧每轮实收 659 / 671 段，46 帧形变 812 段，缺失为 0，模拟不可用精确报告 659 / 671，HDR 逐值相等，最后在途帧完整回读。另测窗口 12 帧 CPU 更新和间隔，不外推刷新率｜out/frontier-goal/P01/ce074a1-{r2,reblur,validation,window}
  - 复测｜ce074a1 + 工作区 C15｜frontier_budget_tests、frontier_timeline.py --test trace 默认构建｜整数基准、异频换算、缺失、越界测试通过。8 个伪造时钟输入拒绝。Metal 异步与串行各 12 帧各 671 个区间，形变 46 帧 858 个区间，缺失均为 0。刻意停用时按预期缺 671 个，三组与无计时的 HDR 相同。D3D12 校准待实机｜out/frontier-goal/P01/ce074a1-clocks/run.log、P01/ce074a1-c15-shared/{trace,calibration-tests}.json

- [x] **P02** 联动射线、缓存刷新、复用候选数和分辨率预算。定义质量下限、恢复条件与滞回。压力突增、恢复、窗口缩放、切镜和时间戳不可用时验证控制器不会持续振荡或反复清空历史。
  - 证据｜ce074a1 + 工作区｜frontier_budget_tests、frontier_budget.py --test pressure / limits、frontier_wavefront.py --test features、frontier_dxil.py｜560 帧同会话 129×73 → 960×540 → 129×73，3 次切镜，共 10 次重置 < 18，样本上限 4 → 1 → 4，刷新和时空复用仍活跃，最高压力档时空候选各跳过 75% ± 0.1 个百分点，两种映射各占 50% ± 1 个百分点。配置尺寸下限 50%，第 341 帧恢复，末 32 帧保持。时间戳缺失与固定质量 HDR 一致，持续超支报告 floor。初测回升过慢已修复，9 组调度及 9 个 DXIL 入口通过｜out/frontier-goal/P02/ce074a1-{controller,r1,r2,r3,scheduler,mix,mixpressure}

- [x] **P03** 在固定质量与动态预算下分别长测，按下方性能协议记录 P50、P95、P99、超时率、分辨率、样本分布、峰值内存及画质。不能靠静默关掉被测能力、插帧或改变曝光达标。
  - 证据｜ce074a1 + 工作区｜frontier_performance.py，960×540，MetalFX，两档各 3 × (120 + 600 + 4) 帧，4344 个提交完整回读｜固定与动态 P95 分别 206.49–208.17 / 30.44–30.74 ms，均 100% 超出建议的 16.67 ms，动态最慢阶段为空间复用。两档 HDR / 显示 MAE 最大 0.003512 / 0.011134，限 0.01 / 0.03，动态织纹变软。设备分配采样峰值 1965.7 MiB < 2048。只验收测量协议和约束，帧率目标未达。详见[长测](frontier-capabilities.md#p03-固定质量与动态预算长测)｜out/frontier-goal/P03/ce074a1-{baseline,optimized}/report.json
  - 复测｜ce074a1 + 工作区 C10｜frontier_performance.py 三轮固定 / 动态共 4344 次提交，另两组 PT256 和两组分段回放｜P95 203.21–204.05 / 26.26–26.34 ms。两档均 100% 超过 16.67 ms，配对线性 / 显示 MAE 最大 0.003512 / 0.011134 < 0.01 / 0.03，设备峰值 1473.94 MiB。保留完整误差和超支｜out/frontier-goal/P03/ce074a1-c10-final/report.json

- [x] **F01** Phase 1 联合验收。B、W、C、R、G、P 全部通过本地测试。对可切换的功能运行全关、逐项启用、全部启用、全开逐项关闭，检查实际计数和隐式联动。通过多视角三模式、两种滤波、运动、形变、反射和预算回归。另测不带 NRD 的默认构建，确保 MetalFX 可独立工作。保存一套供 Phase 2 比较的固定质量结果。
  - 证据｜c7cf8bb + 工作区｜下列全部回归，同一个插件在原 90 秒限时下重跑 `frontier_blender.py --validation`，8/8、276 帧无验证层报错。缓存后程序创建 7.56 ms，首帧等待 301.31 ms。首轮冷编译超时仍可见，未证明冷启动达标。额外 Bistro 跨次严格检查仍失败，未计入通过项｜out/frontier-goal/F01/c7cf8bb-phase/{results,sha.txt,blender-retest/blender.json}
  - 长测｜c7cf8bb + 工作区｜`frontier_performance.py`，4,344 次提交，另采两组 PT256 和分段计时。固定与动态 GPU 图 P95 分别 139.55–153.95、19.29–19.61 ms，均未满足建议的 16.67 ms。最大 HDR / 显示 MAE 0.002763 / 0.008417 < 0.01 / 0.03，设备采样峰值 1,494,794,240 B < 2 GiB。另对照开关局部灯和测试灯强度的 48 张光栅预览，确认相对 C15 的亮度变化主要来自局部灯修复｜out/frontier-goal/F01/c7cf8bb-phase/{performance/report.json,raster-light-audit/results.json}
  - 复测｜c7cf8bb + 工作区，M3 Ultra｜`frontier_phase1.py` 串行 31/31，形变帧 45 的 graph/hybrid/retired_at 为 46/45/46。默认无 NRD、NRD 构建 CTest 为 13/13、14/14。默认 MetalFX 与带 NRD 的 MetalFX、REBLUR 各 30 组开关，联合配置硬件与 VB2 MAE 均为 0。18 组专用程序对照和 Sponza 5 组压力测试通过。双滤波各 27 例、52 张预览和 44 份 HDR，固定参考 585 个文件复核通过。`frontier_blender.py --programs` 8 组 286 帧通过。双验证层首轮 7/8，MetalFX 运动冷启动创建程序耗时 109.091 秒，超过 90 秒限时。见[版本差异](frontier-capabilities.md#c7cf8bb-合并后的-metal-4-对照)｜out/frontier-goal/F01/c7cf8bb-phase/{regression/suite.json,default-joint,reblur-joint,kernels,pressure,audit.json,fixed.sha256,blender,blender-validation}
  - 复测｜ce074a1 + 工作区｜frontier_phase1.py 30/30，frontier_joint.py 每轮 30 组，frontier_kernels.py 10 组｜默认 / NRD CTest 9/9、10/10。双滤波各 27 组、52 张预览、44 份 HDR。frontier_blender.py 两档各四项，共 276 帧，原始及 Metal 双验证层重跑全通过，镜像交并比 96.85% > 85%。冷编译超时保留，未改时限。硬件与 VB2 强光矩阵 MAE 0，四视角新增黑斑为 0。独立解包构建另过 9/9 和三组回归。固定质量参考见 fixed.json 与 P03 的 fixed0–2｜out/frontier-goal/F01/ce074a1-{XwIxae,regression,stage-decoding,no-sdk,no-sdk-joint,reblur-joint,validation,validation-blender,validation-blender-repeat,validation-hardware,dxreflect,extract}
  - 复测｜ce074a1 + 工作区 C12｜frontier_phase1.py、frontier_baseline.py --versions 及 --systems --scheduling｜原 30 组通过，默认与 NRD CTest 13/13、14/14，双滤波各 27 例及 Blender 8 组。较 C11 每种滤波器 96 份预览及 34 组定尺寸输出逐值一致。该轮早于新增的反向顶点法线检查｜out/frontier-goal/F02/ce074a1-{c12-native-phase1/suite.json,c12-ctest,cVovaJ/audit.json}、F02/ce074a1-systems-c11-c12-{metalfx,reblur}/systems.json、X02/ce074a1-display-c11-c12-{metalfx,reblur}/versions.json
  - 复测｜ce074a1 + 工作区 C11｜frontier_phase1.py、frontier_kernels.py、frontier_joint.py 和双滤波全回归｜30 项及 10 组专用程序对照通过。默认构建和 REBLUR 联合变体均通过。双滤波各 52 张显示图、44 份 HDR，PT64 与 F01 指纹相同。双构建 CTest 14/14、13/13。34 个固定能力与调度用例相对 C10 原始图、显示图差异为零｜out/frontier-goal/F02/ce074a1-{c11-ctest,c11-native-phase1,c11-native-kernels,c11-default-trace,c11-default-joint,c11-reblur-joint,ruOVYy,systems-c10-c11-{reblur,metalfx}/systems.json}
  - 复测｜ce074a1 + 工作区 C15｜frontier_phase1.py、frontier_joint.py、frontier_blender.py --programs 和双滤波常规回归｜31 项和 3 轮各 30 组联合测试通过。默认与 NRD CTest 13/13、14/14。每种重建器 27 例、52 张预览、44 份 HDR，四视角串行与异步法线相同，VB2 对硬件法线 MAE 最大 3.71e-9。Blender 8 组 286 帧，PT64 哈希与 F01 相同｜out/frontier-goal/F02/ce074a1-4mzDMg/{ctest.txt,audit.json,blender/blender.json}、F02/ce074a1-c15-native-phase1/suite.json、F02/ce074a1-c15-{native-phase1/joint,default-joint,reblur-joint}/matrix.json


## Phase 2 虚拟化场景

以 F01 为对照，先完成几何和驻留基础，再接入纹理与 BLAS。**关键测试是在同一渲染会话内移动相机**。重新启动 Viewer 或重新上传整个场景无法验证流送。

### V · Virtual Geometry

- [x] **V01** 将 [现有聚簇](../src/integration/FrontierClusters.h) 扩展为可重复的离线构建。生成版本化页目录、边界、误差、材质区间、稳定 ID 和粗级常驻数据。验证同输入可复现，旧版、损坏与缺失数据有明确处理。
  - 证据｜ce074a1 + 工作区｜frontier_geometry.py --scene out/sponza/camera.gltf、Viewer --build-geometry / --check-geometry｜4 级，曲面与 Sponza 各两次构建逐字节相等，独立解码 649 / 6385 页与 5 / 393 个实例，根级 45 / 787 页。Sponza 叶面 262204，根面 71061，根页编码载荷 3215840 B。两场景分别拒绝缺失、错签名、旧版、目录损坏、坏页、截断及覆盖已有文件｜out/frontier-goal/V01/ce074a1-{before,r1,checked}/

- [x] **V02** 按页读取、解压和上传顶点、索引与属性。验证仅加载根页即可出图，任意顺序补页不改变材质和实例映射，全精度结果与原始网格一致。
  - 证据｜ce074a1 + 工作区｜frontier_geometry.py --test upload --scene out/sponza/camera.gltf，常规及 Metal 双验证层，CTest 10/10｜独立曲面及 Sponza 三模式，正序、逆序和乱序补页后全精度各通道与源图逐值相等。修正整网格绘制改变可见性顺序导致的原始光 MAE 0.000235。Sponza 根页读 787 页、上传 5319084 B，全精度选 3749 页、上传 12653616 B。坏细页不影响根级，拒绝损坏数据与错配场景｜out/frontier-goal/V02/ce074a1-{r1,r2,validation}/


### D · Cluster DAG

- [x] **D01** 构建可持久化的父子依赖、共享边界与误差层级。验证无环、依赖范围合法、误差保守、边界无裂缝。CPU 参考遍历检查每个区域有且仅有一份有效覆盖。
  - 证据｜ce074a1 + 工作区｜frontier_dag.py --scene out/sponza/camera.gltf、CTest 11/11，FVGP v2 重跑 V01/V02 及验证层｜曲面 / Sponza 183 / 186 次切面，含混级 90 / 139 次、共享组 80 / 788 个。每个叶簇恰有一份覆盖，所有边界与叶级相等。拒绝自环、跳页、负值、重算校验和后伪造的全零误差。另测开孔与 UV 接缝。v2 根面 4084 / 87164，三种补页顺序全精度 MAE 0｜out/frontier-goal/D01/ce074a1-{before,ref,verified,seam-build,seam-upload,seam-validation}/

- [x] **D02** 实现 GPU 层级遍历与细化请求。用全驻留、随机缺页、乱序完成、共享子簇和队列溢出验证结果。缺少细节时保留可用祖先，检查 GPU 与 CPU 的覆盖、误差及去重结果。
  - 证据｜ce074a1 + 工作区｜frontier_dag.py --gpu --scene out/sponza/camera.gltf、Metal 双验证层 CTest 12/12、frontier_dxil.py --runtime 10 入口｜三场景 GPU / CPU 180 + 183 + 186 次的选择、缺页、访问、回退计数和最大误差全相等。容量 0 / 1 / 7 / 全量，54 + 73 + 72 次溢出全部恢复，重复请求与越界为零。D3D12 实机待 X01｜out/frontier-goal/D02/ce074a1-{before,gpu,runtime}/


### M · GPU Residency Manager 基础

入口为 [FrontierResidency](../src/integration/FrontierResidency.h)。M01–M02 先提供各资源类型共用的接口，M03 待纹理与光追接入后完成。

- [x] **M01** 统一几何页、纹理页和 AS 的资源 ID、版本、优先级和状态转换。GPU 输出去重请求，异步完成读取、上传与发布。测试取消、重试、跨场景过期请求与读取失败。
  - 证据｜ce074a1 + 工作区｜frontier_residency.py --scene out/sponza/camera.gltf，Metal API 与 Shader Validation，CTest 13/13｜两场景各三轮，GPU 去重请求 604 / 5732，容量 7 三层均溢出，逐字节核对 2862096 / 33873312 B，重复上传 0。实测缓存读失败恢复、三阶段取消、跨场景晚到、优先级提升、同 ID 异类资源与实际 BLAS 旧版本保留｜out/frontier-goal/M01/ce074a1-{before,smoke,matrix}/

- [x] **M02** 建立分帧页表、安全发布和延迟回收。正在被图形、计算或光追队列访问的资源不可重用。用故意延迟的完成信号、紧预算和多帧在途测试无悬空引用、无全局等待、根页不被淘汰。
  - 复测｜ce074a1 + 工作区｜frontier_residency.py --scene out/sponza/camera.gltf，CTest 13/13 及 frontier_residency 连续 40 次｜576 B 紧预算，持有 3 帧，按图形 / 计算 / BLAS 提交信号分批放行。实际读回两张 GPU 表，旧映射未提前回收。峰值 576 B，最后一位读者完成后恢复，根页淘汰和队列等待均为 0。验证层无错｜out/frontier-goal/M02/ce074a1-{before,matrix}/
  - 部分验证｜ce074a1 + 工作区 C16｜独立解包 -fsanitize=address,undefined，CTest frontier_residency｜设备销毁第二条队列时 resolveQueue 读取首条已释放队列，MetalQueue.cpp:60，重开。普通构建与此前 Metal 验证层未检出｜out/frontier-goal/X04/ce074a1-replay8/asan-suite.log
  - 证据｜c7cf8bb + 合并工作区，M3 Ultra，RelWithDebInfo｜ASan + UBSan（禁止恢复）与 Metal API、GPU 验证同时开启，CTest 14/14，另行 frontier_residency 连续 40/40。每轮 576 B、三帧在途、根页固定、零等待，6 次跨队列等待和 6 次过期令牌拒绝。frontier_residency.py 两场景各三轮验证 2,860,368 / 33,874,632 B，无生命周期错误｜out/frontier-goal/M02/c7cf8bb-asan/{build.sh,repeat.log,ctest.log,scenes/residency.json}


### L · GPU LOD

- [x] **L01** 将按对象选择升级为按簇选择。根据屏幕投影误差、视锥、遮挡、实例缩放与实际驻留生成 GPU 间接命令。检查 VB2、硬件绘制和阴影覆盖，运动过程中能实际切换多个层级。
  - 证据｜ce074a1 + 工作区｜frontier_lod.py --scene out/sponza/camera.gltf，常规与 Metal 双验证层各 1428 帧，CTest 13/13，DXIL 10 入口及 D02 重跑｜两场景各 19 种切面，0.42 倍实例 1018 面、同深度原尺寸 3568 面。VB2 对硬件法线 MAE ≤ 0.000051，阴影 ≤ 0.000620，遮挡开关误差 0，全细节对源图 0。验证层发现并修复阴影仍绑定旧索引缓冲问题｜out/frontier-goal/L01/ce074a1-{smoke,first,dag,dx,validation}/

- [x] **L02** 加入切换滞回、过渡和历史失效。相机沿阈值往返、快速穿越门洞并切换分辨率，验证无持续抖动、空洞、重复三角形和残留旧表面。HybridRT 与 BLAS 的联动在 S02 验收。
  - 证据｜ce074a1 + 工作区｜frontier_lod_transition.py，普通与双验证层各 5×197 帧，复跑 L01、CTest 13/13、DXIL 11 入口｜阈值往返 30 次切换降至 0，回访与无滞回终点相同。129×73、321×181、441×249 对应 21986 / 23518 / 24284 面。两次局部拒绝 49 / 48 帧，速度图逐像素相等，遮挡物残留和缺面均 0，对全精度最大 MAE 0.000038 ≤ 0.0001｜out/frontier-goal/L02/ce074a1-{before,t1,t2,edge,validation,verify}/


### T · Virtual Texture

- [x] **T01** 从 [底色图静态分页](../src/integration/FrontierTexturePages.h) 扩展到多级页表、边界、常驻粗级、正确纹理梯度和跨页过滤。覆盖非方形底色、法线、金属粗糙度、遮罩与发光，验证 sRGB、线性和透明覆盖语义。
  - 证据｜ce074a1 + 工作区｜frontier_virtual.py 全套与双验证层、frontier_materials.py 70 检查、CTest 13/13、DXIL 14 入口｜385×193 贴图 5 张、210 页，28 组各 7 个距离。三模式对未分页各通道 MAE ≤ 0.000539，透明覆盖差 ≤ 0.000586。CPU 独立采样页缝 MAE ≤ 0.000932，0.09 MiB 仅 25 个常驻级时底色 MAE ≤ 0.000266。修正 PT 误用光栅各向异性过滤｜out/frontier-goal/T01/ce074a1-{before,smoke,light,independent,tails,validation,tailvalidation,dx2,b01}/

- [x] **T02** 接入屏幕及光追命中的缺页反馈，按优先级加载、替换和回收。硬件稀疏映射按设备能力选择，保留跨后端图集路径。镜中可见而屏幕外的纹理也能触发请求。
  - 证据｜ce074a1 + 工作区｜frontier_texture_feedback.py --sparse，常规与 Metal 双验证层，DXIL 14 入口、CTest 13/13 与 12/12｜屏幕请求、镜外点光与发光纹理、4 路往返和 0.8 MiB 过载。2.3 MiB 下 VB2 图集 247 次换入、114 淘汰，Metal 稀疏 329 次原生映射、188 次解映射。镜内两种光源均零主视命中，PT 7 spp 与 HybridRT 收敛后最高 MAE 0.00000952 < 0.00005。修复 PT 空反馈丢请求、发光直接采样和孤立平面自交｜out/frontier-goal/T02/ce074a1-{before,mirror-PathTracing,ranking,plane,twolights,plane-dx,layers}/，T03/ce074a1-t02/

- [x] **T03** 在页池放不下全部细页的场景中按 A → B → A 移动。记录请求、命中、换入、淘汰、回访、驻留字节和缺页收敛帧数。对照全驻留图检查接缝、模糊、闪烁与遮罩漏光，确认没有整场重传。
  - 证据｜ce074a1 + 工作区｜frontier_texture_stream.py --sparse 和 --sparse --lighting，常规及 Metal API + Shader Validation。DXIL 14 入口，CTest 13/13、12/12｜20×98 帧，2.3 MiB 对 14,011,760 B，实际请求 3–11 帧清零 (≤18)，Sparse 遮罩 VB2 换入/淘汰/回访 449/318/159。稳态最大接缝 MAE 3.77e-6 (<2e-4)，闪烁和漏光 0。超订 Hybrid 最后仍缺 Atlas 258 / Sparse 374 个原始细页，按祖先请求收敛，6×72 帧去噪前总光 MAE ≤.008627 (<.01)｜out/frontier-goal/T03/ce074a1-{masked-before,stream2,stream3,final,light,layers,layerslight,requests-dx}/


### S · RT Geometry Streaming

入口为 [AccelerationStructureManager](../src/render/gpu_scene/AccelerationStructureManager.cpp) 和 [RTSceneFeature](../src/render/features/RTScene/RTSceneFeature.cpp)。

- [x] **S01** 将页驻留变化接入 BLAS 分批构建、更新与压缩，在依赖满足后发布对应 TLAS、几何与材质索引。旧结构保留到最后一次引用结束。验证增量更新、构建失败和设备内存压力下仍有有效代理。
  - 证据｜ce074a1 + 工作区｜python3 tests/render/frontier_ray_stream.py <viewer> <run>，M3 Ultra 常规和双验证层，另测 Sponza｜两次各 1,096 个流送输出，304 帧 PT / Hybrid 分别构建压缩 519 个 BLAS，节省 1,785,424 B，同页重复构建 0，旧 TLAS 全部退休。构建失败各注入两处，预算收缩后仅保留 45 个根，恢复和健康版逐像素相同。叶级 Albedo MAE 0，8 SPP 参考估计 MAE 8.97e-9 (<1e-4)｜out/frontier-goal/S01/ce074a1-{before,early,counts,bound,moving,movinglayers,sponza}/

- [x] **S02** 同步光栅与光追的几何版本。复查 Sponza 旗帜自遮挡、暗墙、薄几何、阴影、反射和透射。记录差异像素与对应版本，排除用增大射线偏移、关闭 LOD 或频繁重置历史掩盖错误。
  - 证据｜ce074a1 + 工作区｜frontier_ray_alignment.py <viewer> <run> --masked out/ddgi-check/frontier-masked.gltf，常规与 API、GPU 双验证｜每轮 Sponza 4,452 个流送输出、薄片 192 个，另有全量对照。保留 vg_lod_px=2，rt_bias=.001。七通道 VB2 对硬件停留帧 MAE 0，PT 深度差 >0.1 的像素 2/1/5/2，暗墙和旗帜未丢失亮点。双运动配置各 18 次局部失效，阴影 MAE .000824 (<.03)，薄片 ≤.000553。对全量单帧原始光照最大 MAE .009640 (<.01)，点光反射离群点见流送文档｜out/frontier-goal/S02/ce074a1-{before,local,survey,aniso,match,pane,layers,outlier}/

- [x] **S03** 联动动态实例、骨骼、形变和发光网格。移动相机且同步改变姿态，验证可见性、反射运动和缓存局部失效。固定拓扑更新不应每帧重建全场景。
  - 证据｜ce074a1 + 工作区｜python3 tests/render/frontier_ray_motion.py <viewer> <run>，M3 Ultra 常规与双验证层｜每轮 864 帧与 258 帧变 LOD。三模式 6 个独立烘焙姿态 Albedo MAE 0，法线 ≤2.65e-6，阴影硬件对照 ≤.000298。两种调度镜像位移与投影差 ≤.000786 (<.003)，局部失效仍保留 ≥16 条缓存，关灯残留 0。变 LOD 时 PT / Hybrid 各 72 次 TLAS、6,192 次 BLAS refit，24 次切换，单次场景上传。14 个 DXIL 入口及反射检查通过｜out/frontier-goal/S03/ce074a1-{before,first,wait,gpu,skin1,oldnormal,lit,sun,sunlayers,tangent}/


### M · GPU Residency Manager 联合预算

- [x] **M03** 统计几何、纹理全 mip、BLAS/TLAS、构建临时区、正在释放的旧页、历史与队列。区分逻辑预算、真实分配和设备统计，明确共享资源去重及峰值上限。测试容量充足、持续超订、预算收缩和小于固定成本四种情况，检查降级、恢复及错误报告。
  - 证据｜ce074a1 + 工作区｜frontier_joint_budget.py <viewer> <run> --sparse，常规及 API、GPU 验证层，13/13 CTest｜各 831 帧及两项负测。三组均通过连续 64 帧超订无进出和完全恢复。Atlas 逻辑 52.927 → 49.881 → 48.427 → 52.929 MiB，最低 45 根页、3 个尾槽。实分配峰值最大 74,987,468 B (<96 MiB)。0.63 MiB 首次形变固定 86 个精确叶页，0.5 MiB 直接报告下限。详情见流送文档｜out/frontier-goal/M03/ce074a1-{checks,drain,drain2,layers,pose-before,pose-room,pin,pinlayers}/

- [x] **F02** Phase 2 联合验收。在同一连续会话内重复近景、远景、遮挡、快速切镜与回访。证明实际换页、回收和 BLAS 更新均发生，预算内无持续增长，无整场重载。复跑 F01，对比全驻留和受限驻留的画质、帧时间及内存。
  - 证据｜c7cf8bb + 同一工作区与 Viewer｜本轮完整 F01 复跑见上。`frontier_phase2.py` 15 组单项与回访通过，另过 bins、Hi-Z 和双验证层回访。常规与验证层每档均为一次上传、1,024 帧、24 个停靠点，受限档几何 / AS / 纹理淘汰各 839 / 764 / 376 和 817 / 772 / 376，BLAS 重新拟合均 1,978 次。四圈末值均 66,191,028 B，运动 MAE P95 均 0.0021051 以下。`frontier_scene_performance.py` 三档各三轮，全驻留和受限驻留配对 HDR / 显示 MAE 最大 0.000848 / 0.003092，P95 25.71–27.25 / 26.60–26.88 ms，设备分配采样峰值 1,851,588,608 / 1,456,259,072 B。见[三档对照](frontier-capabilities.md#c7cf8bb-合并后的-metal-4-对照)｜out/frontier-goal/F02/c7cf8bb-phase/{check.txt,suite/suite.json,suite/travel/travel.json,travel-validation/travel.json,timing/report.json}
  - 复测｜ce074a1 + 工作区 C10｜frontier_scene_joint.py、frontier_scene_performance.py、frontier_phase1.py、frontier_joint.py、frontier_hiz.py、frontier_bins.py 及双验证层、双滤波、默认构建复测｜两档各一次上传、连续 1024 帧、4 圈。受限档淘汰几何 / AS / 纹理 823 / 764 / 437，重建 705、BLAS refit 1978，圈末 71581364 B 无增长。24 个停靠点 Albedo 最大 MAE 0.002110 < 0.01。Sponza 全驻留 / 受限 P95 为 32.21–32.69 / 32.95–33.17 ms，均超 16.67 ms，设备峰值 1837.81 / 1460.80 MiB < 2048，配对线性 / 显示 MAE ≤ 0.000835 / 0.003046，无新增黑斑。F01 回归 30/30、CTest 14/14 与 13/13、双滤波各 52 张预览和 44 份 HDR、Blender 常规与验证层各 276 帧通过。首次漏放测试程序的 DAG、GPU DAG、驻留三项已同版重跑通过。详见[联合验收](frontier-capabilities.md#f02-连续回访与动态预算)｜out/frontier-goal/F02/ce074a1-{c10-native-*,c10-p2-*,c10-retest-*,c10-validation-*,c10-final-ctest,c10-timed,c10-layers-blender,Kp0g3U}/
  - 复测｜ce074a1 + 工作区 C11｜frontier_scene_joint.py 常规与两层验证、Phase 2 全部 15 组功能测试｜两轮分别全量和受限各 1024 帧。常规受限档几何、AS、纹理淘汰 808、764、401 次，两层验证为 870、772、396 次。两轮的 4 个回访末值均为 66,191,028 B，帧间 MAE P95 均为 0.002110。15/15 组功能通过｜out/frontier-goal/F02/ce074a1-{c11-p2-*,c11-native-travel/travel.json,c11-validation-travel/travel.json}
  - 复测｜ce074a1 + 工作区 C12｜frontier_ray_stream.py、frontier_ray_alignment.py、frontier_ray_motion.py、frontier_joint_budget.py --sparse｜15 组首次均通过。临时批跑脚本在执行中改动，末 4 组重复调用被旧目录保护拒绝。保留原记录，4 组各换新目录复跑均通过，运动 864 帧，6 个姿态。另有 7 组双验证层检查通过｜out/frontier-goal/F02/ce074a1-c12-recheck-{rt/ray-stream.json,align/atrium/alignment.json,motion/motion.json,budget/joint.json}、F02/ce074a1-c12-layers-blender/blender.json
  - 复测｜ce074a1 + 工作区 C15｜frontier_scene_joint.py 及 Phase 2 全部 15 项功能测试｜全量与受限各 1024 帧，15 项通过。该轮先于普通场景的 PT 遮罩采样器修复，单独保留作对照｜out/frontier-goal/F02/ce074a1-c15-native-travel/travel.json、F02/ce074a1-c15-p2-{geometry,upload,dag,dag-gpu,residency,lod,lod-move,virtual,feedback,stream,lighting,rt,align,motion,budget}/test.log


## X 实机验收与交付

- [ ] **X01** 在 Windows D3D12 构建原始基线与候选版本，分别运行 CTest 和同一批场景。保存 GPU、驱动、SDK、版本、资产哈希、参数、相机及实际执行路径。对比默认行为，隔离共享代码给 D3D12 带来的变化。
  - 部分验证｜c7cf8bb + 工作区，M3 Ultra｜`frontier_cross_build.py`、`frontier_shader_archive_tests --verify` 读取 ce074a1 基线归档、`frontier_platform.py interfaces`｜Win64 交叉构建含 Viewer、插件和测试程序。基线 63 入口、79 变体全部保留，候选 64 入口、80 变体，23 个变体增加绑定，拒绝 4 项字段偏移错误。与 replay9 的两份扩展布局比较时，两端均需 extended=True，80 个变体绑定和材质字段一致。没有 Windows 实机结果｜out/frontier-goal/X01/c7cf8bb-preflight/{preflight,comparison,previous-extended}.json
  - 部分验证｜ce074a1 + 工作区，队列精简前｜frontier_cross_build.py、frontier_platform.py｜Win64 Release 交叉构建和归档复查覆盖 64 个入口、80 个 DXIL 变体。没有 Windows 设备，不能判定原生构建、CTest 和画面回归｜out/frontier-goal/X01/ce074a1-{hosts,preflight/preflight.json}
  - 部分验证｜ce074a1 + 工作区 C13｜法线修复后的 frontier_dxil.py --runtime、独立解压及两次 Win64 预检、接口比较｜14 个运行时入口检查通过。64 个打包入口，80 个 DXIL 变体，保留 79 个基线变体，23 个变体有新增绑定。未运行 Windows 程序｜out/frontier-goal/X01/ce074a1-replay5-preflight/{preflight,interfaces,comparison}.json、F02/ce074a1-dx-C13/compile.log、X01/ce074a1-hosts/hosts-2120.json
  - 部分验证｜ce074a1 + 工作区 C11｜frontier_dxil.py --runtime、frontier_cross_build.py 全量构建及 --verify-only｜14 个入口通过 DXIL 反射和绑定检查。Win64 候选归档 64 个入口、80 个变体。另在 Mac 用原始着色器及仅适配主机启动方式的旧打包工具生成基线，63 个入口、79 个变体。旧 79 个变体的绑定及线程组均保留。22 个变体新增纹理反馈，TAA 增加相机常量，材质步幅 96 → 144 B。4 组材质偏移和 6 组错误绑定等负例拒绝。未执行 Windows 程序｜out/frontier-goal/X01/ce074a1-{preflight-C11/preflight.json,baseline-shaders/result.json,reflect/comparison.json}、F02/ce074a1-dx-C11/dxil
  - 部分验证｜ce074a1 + 工作区 C11｜独立解包复跑 frontier_cross_build.py 与 collect.py interfaces，frontier_baseline.py --systems --scheduling｜Win64 交叉构建及二次复查保留 79 个基线变体。Mac 的 34 组定尺寸对照及 2 组控制器记录均完整，错误流、相机、分辨率、滤波和采样等 8 个负例均拒绝。D3D12 实机版本差异仍未验证｜out/frontier-goal/X01/ce074a1-replay4-preflight/{preflight,comparison}.json、F02/ce074a1-systems-{A01,F01,c10}-c11-{metalfx,reblur}/systems.json
  - 部分验证｜ce074a1 + 工作区 C15 计时改动前｜frontier_dxil.py --runtime、独立打包和 Win64 预检｜14 个运行时入口、64 个打包入口、80 个 DXIL 变体，保留 79 个基线变体。此轮未覆盖新增的复制队列时间戳堆与校准｜out/frontier-goal/X01/ce074a1-replay6-preflight/{preflight,comparison}.json、F02/ce074a1-dx-C15/compile.log
  - 部分验证｜ce074a1 + 工作区 C15，含队列时钟校准｜frontier_platform.py verify、frontier_cross_build.py 构建和 --verify-only、接口比较｜独立解包后的 Win64 Release 构建通过。64 个打包入口、80 个 DXIL 变体，保留全部 79 个基线变体，23 个变体新增绑定。4 组错误材质布局被拒绝。未运行原生 Windows 测试｜out/frontier-goal/X01/ce074a1-replay7-preflight/{preflight,comparison}.json、X04/ce074a1-replay7/inputs.zip
  - 部分验证｜ce074a1 + 工作区 C16｜frontier_cross_build.py 交叉构建与独立复查、frontier_dxil.py｜Win64 打包 64 个入口与 80 个 DXIL 变体，原 79 个均保留，23 个增绑。14 个运行时入口通过，拒绝 11 个损坏接口。未在 Windows 运行｜out/frontier-goal/{X01/ce074a1-replay8-preflight/{preflight,comparison}.json,F02/ce074a1-dx-C16/{compile.log,dxil/rejected.json}}
- [ ] **X02** 对同版本 Metal 4 和 D3D12 做三模式配对。DiagnosticRaster 查 VB2、硬件光栅、异步队列、阴影与后处理。PT 查原始 HDR 与首交属性。HybridRT 先查可见性、运动和降噪前各分量，再做两端 REBLUR 对照，最后单列 Mac 原生 MetalFX。动态分辨率用固定内部尺寸重放，再单独比较控制器。
  - 部分验证｜ce074a1 + 工作区，队列精简前｜frontier_parity.py capture、compare --mode repeat 与 filters｜Mac 独立解压版本双轮各 105 个匹配用例和 13 个 MetalFX 用例。重复对照 388/388、120/120 对，像素及帧间差 MAE 为 0。两滤波器间最大线性 / 显示 MAE 为 0.012922 / 0.028612，仅报告差异。缺同源 Windows 数据，未执行 cross｜out/frontier-goal/X02/ce074a1-replay2/{repeat,fx-repeat,filters,filters2}/comparison.json、X02/ce074a1-replay2/shadow/report.json
  - 部分验证｜ce074a1 + 工作区 C11｜独立包两轮 frontier_parity.py capture 与 compare｜REBLUR 388 对、MetalFX 120 对同端重复误差均为 0。两种滤波器之间保留 120 对差异，未作跨后端判定｜out/frontier-goal/X02/ce074a1-replay4/{repeat,fx-repeat,filters,filters2}/comparison.json
  - 部分验证｜ce074a1 + 工作区 C11｜frontier_filter_edge.py，见[局部阴影与整图测量](frontier-validation.md#mac-滤波器与阴影边界)｜8 种子 × 两种尺寸，16 对原始信号逐值相同。320×180 地面阴影亮暗差为 PT 的 53.5%（REBLUR）和 96.5%（MetalFX），960×540 为 89.8% 和 96.6%。仅是 Mac 局部分析｜out/frontier-goal/X02/ce074a1-c11-edge/{320,960}/summary.json
  - 部分验证｜ce074a1 + 工作区 C12–C14｜frontier_dark_regions.py 和 frontier_coverage.py｜C12 在 960×540 的首交法线有 1,990 处方向相反，修正后余下 21 处均能用亚像素覆盖解释。8 个种子的均值相对抖动 PT64 变暗的像素 42 → 14，中心诊断 47 → 9。新增粗糙度对照在旧程序失败，分组与硬件 MAE 0.014531，限值 0.005。尚缺 D3D12｜out/frontier-goal/X02/ce074a1-{c12-dark,demand-dark}/{regions,coverage}.json、X02/ce074a1-rough-control/coverage.json
  - 部分验证｜ce074a1 + 工作区 C15｜frontier_dark_regions.py、frontier_coverage.py｜同一主相机 518,400 像素，粗糙度 MAE 0.000246，P99 0.003907，误差超过 0.1 的像素 28,655 → 0。相对抖动、中心 PT64 的均值暗点 12、9 个，其中 5 个重合。相对 A01 的默认种子原始变暗 210 个，显示图变暗 1,569 个。单列显示图占比 0.003027。尚缺 D3D12｜out/frontier-goal/X02/ce074a1-gated-dark/{regions,coverage,first-hits}.json
  - 部分验证｜ce074a1 + 工作区 C15｜frontier_baseline.py --versions 和 --systems --scheduling，同端版本比较｜A01、C12 各对照两种滤波器各 96 张预览，回归清单为空。A01、F01、C12 各对照 34 组固定尺寸能力与调度输出，另列 2 组时序驱动输出。相对 C12 原始和显示 MAE 最大 0.001916、0.005054。原始变暗最大占比 0.00006945 < 0.002。仍缺 Windows 采集｜out/frontier-goal/X02/ce074a1-display-{A01,c12}-c15-{metalfx,reblur}/versions.json、F02/ce074a1-systems-{A01,F01,c12}-c15-{metalfx,reblur}/systems.json
  - 部分验证｜ce074a1 + 工作区 C16｜四视角 PT 与光栅首交、隔离版射线读回及 CPU 几何复查｜墙面相机 PT 与普通 VB2 方向相反的法线 2,491 → 0，遮罩相机 519 → 21。四视角共复查 59 点。遮罩改变深度的像素集合仍有 5 个差异，4 个首候选不同，另 1 个位于 0.5 截止值附近。诊断参数未用于正式比较｜out/frontier-goal/X02/ce074a1-c16-ray-audit/{report.json,{camera0,camera3,frontier-masked,wallcamera2}/proof.json}、X02/ce074a1-c16-sensitivity/{protocol,sweep}.json、B01/ce074a1-alpha-lab/split/mat.json
- [ ] **X03** 在可用设备分别完成连续压力测试。按 [Bistro West 验收](frontier-vb2.md) 复跑 Windows 既有一小时场景，另测新联合配置。在 Mac 复跑运动、形变、反射和窗口呈现，区分离屏吞吐、真实呈现间隔和插帧。记录验证层错误、超时、内存趋势及最差帧。
  - 失败｜2026-12-28，M3 Ultra，`frontier_soak.py` 默认一小时离屏联合配置｜图 31,444 后出现 10 次命令缓冲区错误，MTL4CommandQueueErrorDomain 1（Timeout）。最后一张图 31,447，最慢记录 9,116.41 ms。采样见 `MetalQueue::waitForValue` 等待共享事件，1,018.77 秒后人工终止。原结果用 `--report-only` 复核仍失败。改用已移除置顶逻辑的构建，16 秒试跑在 10.07 秒检测队列错误退出。320×180 四帧对照里 MetalFX 仍超时，REBLUR 前两帧也耗时 4,670 / 4,223 ms，根因未定。保留全部错误，不能用早先通过的短测替代｜out/frontier-goal/X03/c7cf8bb-visible/joint-hour/{render.log,blocked.sample.txt,wall_time.json}、X03/c7cf8bb-offscreen/{pilot,small-metalfx,small-reblur}
  - 部分验证｜c7cf8bb + 工作区，M3 Ultra｜`frontier_present.py` 常规窗口出现回调超时，加入遮挡记录和超时解析负例。临时置顶诊断下运动、16 次启动、8 张合成器截图及插值位置通过，截图配对 MAE 最大 0.000614，常规与验证层均 37/40 对落在 30%–70% 之间。计时首轮原帧第 512 帧被遮挡，3 个回调超时。复跑普通档第一轮 590/600，插帧档第 507 帧被遮挡，仅显示 387/600 个源帧，低于 570。已撤除临时置顶，未使用这些数据签收正式窗口测试。后续需在可见且不被遮挡的窗口中完整复跑。`frontier_soak.py --seconds 16 --negative-tests` 离屏 600 帧，拒绝 12 个错误会话｜out/frontier-goal/X03/c7cf8bb-{phase,visible}
  - 部分验证｜同轮 `frontier_accept.py --mac-views`，补充 OpenEXR 搜索路径后 MetalFX 与 REBLUR 均通过。图集与硬件阴影显示 MAE 0.000768，VB2 串行与异步法线 MAE 为 0，硬件与 VB2 法线 MAE 为 0.00000520 以下。Blender 双验证层加程序切换通过 8 组｜out/frontier-goal/X03/c7cf8bb-visible/{west-metalfx-retest,west-reblur-retest,blender-programs}
  - 部分验证｜ce074a1 + 工作区，队列精简前｜frontier_present.py 五种测试及双验证层｜修复首帧等待超时及切镜后位置外推。16 次独立启动无超时，插值位置 37/40 在 30%–70% 内，其余 3 帧均为历史初始化，合成器截图配对 MAE 最大 0.000342。三轮各 600 源帧，普通 17.46–17.48 Hz，插帧源 17.18 Hz、有效刷新 34.36–34.37 Hz。未达 60 Hz。仍需长测与 Windows 数据｜out/frontier-goal/X03/ce074a1-{window3-pairs,window3-layers,window3-startup,display3-motion,display3-pixels,display3-timing,display3-validation,display3-pilot}
  - 部分验证｜ce074a1 + 工作区 C11、C12｜双验证层 Blender 和 frontier_bins.py --diagnostic｜C11 初次 MetalFX 运动测试超时，其余 7 组通过。同一插件未改超时重跑 8 组 276 帧通过。C12 两种等深场景 8×12 帧逐像素一致，wallcamera2 与人工重叠场景各 9 次独立启动无变化｜out/frontier-goal/F02/ce074a1-{c11-layers-blender,c11-layers-blender-repeat}/blender.json、F02/ce074a1-c12-raster3/diagnostic.json、X03/ce074a1-raster-c12/report.json
- [ ] **X04** 更新能力文档、运行命令、参数默认值、兼容性与已知限制。逐项索引证据，列出仍失败或缺少验证的部分。新环境按文档重跑最小用例，确认不依赖个人临时脚本。核对 F01、F02、X01–X03 的通过证据，完成验收记录。
  - 部分验证｜移除置顶后的隔离包 `X04/c7cf8bb-offscreen`，Release + NRD CTest 14/14、Win64 增量编译及 79→80 个变体复核通过。关闭 PYTHONPATH 后 193×109 的 `replay-fixtures/furnace/track` 仍报相同队列超时，未通过最小回放。此后把长测的进程错误监测共享给回放，保留原有子进程超时与失败返回。仅处理测试子进程，未修改设备栅栏或宣称修复 GPU 超时。运行 `python3 tests/render/frontier_soak_test.py` 复核 5 项错误、退出及日志测试。
  - 部分验证｜c7cf8bb 工作区，临时置顶诊断版，非交付包｜`frontier_platform.py pack` 1,566 项，独立解压检查、14 项负例通过。清空 PYTHONPATH 后 Arm64 Release + NRD 构建，CTest 14/14，`frontier_phase1.py --only replay modes restir timeline joint` 9/9，`frontier_phase2.py --only travel` 通过。仍需核对最终归档与实机证据｜out/frontier-goal/X04/c7cf8bb-visible/
  - 部分验证｜ce074a1 + 工作区，队列精简前｜frontier_platform.py 打包，独立解压构建，关闭个人脚本搜索路径｜默认 / NRD 构建 CTest 13/13、14/14，通道回放、联合光照与连续驻留通过。需用交付代码重跑并复核 X01–X03｜out/frontier-goal/X04/ce074a1-replay2/{package.log,check.log,ctest-build-default.log,ctest-build.log,default-replay,default-joint,default-scene_joint,nrd-joint}
  - 部分验证｜ce074a1 + 工作区 C11｜frontier_platform.py prepare 和 pack，见[重建相机](frontier-validation.md#从原始-sponza-导出重建相机)｜从原始导出重建 54 个文件。历史和重建输入的 1540 项 ZIP 逐字节一致。节点、材质、几何、已有相机和覆盖已有目录五种负例均拒绝。仍待交付前的最终版本核对｜out/frontier-goal/X04/ce074a1-sponza-check/{check.log,negative.json}

## 远端交付

**全部 45 项通过后必须推送到 [PhotonOvO/Opticks 的 dev_frontier 分支](https://github.com/PhotonOvO/Opticks/tree/dev_frontier)。** 这一步是总目标的完成条件。仅同步任务清单或本地提交不能代替最终交付。

1. 复核分支、远端地址和待推送的全部提交。按文件暂存本任务的实现、测试、清单和文档，运行 `git diff --cached --check` 并检查暂存差异。提交尚未提交的成果，排除无关改动、凭据、构建产物和本地场景。确认交付代码与验收版本一致。
2. 在仓库根目录执行下列命令。只推送 `dev_frontier`，保留远端历史。若远端已分叉，先核对并整合变更，复跑受影响的验收后再推送，禁止强推。

```bash
set -euo pipefail
test "$(git branch --show-current)" = dev_frontier
git fetch origin dev_frontier
git merge-base --is-ancestor FETCH_HEAD HEAD
delivery=$(git rev-parse HEAD)
git push origin "$delivery:refs/heads/dev_frontier"
remote=$(git ls-remote --exit-code --heads origin refs/heads/dev_frontier | cut -f1)
test "$remote" = "$delivery"
echo "https://github.com/PhotonOvO/Opticks/commit/$delivery"
```

3. 在最终回复中给出远端分支、完整 SHA、提交链接和验收摘要。推送或远端核对失败时保留本地提交，排查后重试。仍受阻则报告失败原因和待推送 SHA，保持“待远端交付”状态。

## 如何判定通过

以下回归阈值仅适用于各脚本指定的场景、输出和参数。保留全部原断言，表中列出主要检查项。

| 用例 | 验收值 |
| --- | --- |
| [三模式预览](../tests/render/frontier_preview.py) | 串行与异步法线 MAE ≤ 0.0001，VB2 与硬件法线 MAE ≤ 0.003，阴影预览 RGB MAE ≤ 0.03，异常黑斑像素占比 ≤ 0.002 |
| [联合能力](../tests/render/frontier_capabilities.py) | 材质分桶法线 MAE < 0.002，分页场景 VB2 与硬件原始 HDR MAE < 0.01，分页 PT Albedo 相对全量 MAE < 0.04。检查原始队列和透射精确对照 |
| [调度消融](../tests/render/frontier_scheduling.py) | 关闭缓存的两种调度顺序原始 HDR 完全相同。有缓存时能复用，自适应开启后实际射线数下降 |
| [Bistro West](../tests/render/frontier_bistro.py) | 该固定场景法线 MAE < 0.003，HybridRT 对 Cycles 线性 MAE < 0.05，显示 MAE < 0.075 |

### 新增实验的建议协议

下列数值是建议的测试条件，尚未作为新功能的实测结论。

- 正确性测试固定相机、曝光、色彩空间、几何、材质、灯光、弹射口径和随机序列。输出 HDR、显示图、差异热图与局部放大。禁止通过自动调曝光、裁剪暗部或过滤高亮缩小误差。
- 采样测试先用至少 8 个独立种子，对共同场景报告均值差、方差与 95% 置信区间。高采样参考也要估计自身噪声。预先定义可接受误差范围，区间过宽就增加样本。理论正确性另需公式或可枚举用例支持。
- 性能测试用同一设备 Release 构建，关闭验证层和并发 GPU 负载。每档预热 120 帧，连续采集至少 600 帧，重复 3 次。保留启动与切换成本。已将 `rt_frames` 上限从 128 扩至 4096，长测使用持续会话，不能拼接多次冷启动伪造连续帧。
- 以 M3 Ultra、Sponza、960×540 输出、16.67 ms 为首个 GPU 预算目标。分别测固定质量、动态光照、动态光照加流送。建议每轮稳态 GPU 图 P95 ≤ 16.67 ms，同时满足画质与内存约束。若不达标，报告缺口与成本最高的阶段。窗口 60 FPS 需要独立呈现时间证据。
- 跨后端比较先校验输入与实际路径，再按同端重复噪声、参考精度和通道单位确定容差，记录于运行清单后再比较候选。脚本输出差异数值不自动代表一致。Windows 无数据时保留 X01、X02 的待验状态。

## 复现入口

以下命令在仓库根目录的 Bash 中执行，针对本机已配置的 Arm64 Release 构建。新机器先按 [Metal 构建说明](frontier-metal.md) 配置，双滤波对照需要 `-DMGIP_METAL_NRD=ON`。场景和环境位于被忽略的 `out/`，新检出需另外准备。Python 依赖 NumPy 与 Pillow。

### 本地构建与快速检查

```bash
set -euo pipefail
cmake_bin=/opt/homebrew/bin
python3 -c 'import numpy, PIL'
export MGIP_ENVIRONMENT_PATH="$PWD/out/hmobile/pre-device/resources/texture/environment/lilienstein_4k.ktx2"
build=build-frontier-arm64
viewer="$build/MGIPViewer"
scene=out/sponza/camera.gltf
views=(out/ddgi-check/{camera0,camera3,wallcamera2,frontier-masked}.gltf)
for asset in "$MGIP_ENVIRONMENT_PATH" "$scene" "${views[@]}"; do
  test -r "$asset" || { echo "缺少 $asset" >&2; exit 1; }
done
task=A01
mkdir -p "out/frontier-goal/$task"
run=$(mktemp -d "out/frontier-goal/$task/$(git rev-parse --short HEAD)-XXXXXX")
echo "$run"
git status -sb > "$run/status.txt"
git rev-parse HEAD > "$run/revision.txt"
git diff --stat HEAD >> "$run/status.txt"
"$cmake_bin/cmake" --build "$build" --target MGIPViewer MGIPBlenderAddon \
  metal4_tvb2_tests metal4_readback_tests runtime_gltf_source_tests runtime_scene_update_tests \
  renderer_selection_tests pass_execution_tests frame_history_tests rt_framework_contract_tests frontier_nrd_tests frontier_budget_tests \
  frontier_residency_tests frontier_shader_archive_tests frontier_dag_tests
"$cmake_bin/ctest" --test-dir "$build" --output-on-failure --no-tests=error | tee "$run/ctest.txt"
```

### 画质与调度对照

沿用上段变量，串行执行。后续任务把上段的 `task=A01` 改为对应编号。验证层和性能采集各自独立运行。改动采样或复用后先运行调度与联合测试，改动表面、阴影或后处理后优先运行多视角预览。

```bash
MGIP_FRONTIER_DENOISER=metalfx python3 tests/render/frontier_scheduling.py \
  "$viewer" "$scene" "$run/scheduling" | tee "$run/scheduling.log"
for filter in metalfx reblur; do
  expected=MTL4FXTemporalDenoisedScaler
  if [[ "$filter" == reblur ]]; then expected=REBLUR_DIFFUSE_SPECULAR; fi
  MGIP_FRONTIER_DENOISER="$filter" python3 tests/render/frontier_capabilities.py \
    "$viewer" "$scene" "$run/$filter-systems" | tee "$run/$filter-systems.log"
  MGIP_FRONTIER_DENOISER="$filter" python3 tests/render/frontier_preview.py \
    "$viewer" "${views[@]}" --denoiser "$expected" --output "$run/$filter-views" | tee "$run/$filter-views.log"
done
```

- 核对 `scheduling/results.json`、两份 `*-systems/report.json` 和各视角的输出元数据。当前基线另存在 `out/frontier-metal/{phase12,phase12-nrd}/report.json`。在原机器、原构建与原输入下，两组 `pt64.pfm` 的 SHA-256 均为 `9d95154487a7792a9544e6def13f67c09b85be9ac28ec1f17bbf3dc68df1c677`，不作为异构 GPU 的逐字节要求。
- 验证层使用 `MTL_DEBUG_LAYER=1 MTL_SHADER_VALIDATION=1`。按 [Blender 验证](frontier-metal.md#blender-validation) 运行运动、形变与反射脚本，另跑 `tools/blender/features_test.py`，在原生库路径后传 `Frontier`。
- Windows 与 Mac 统一使用[同源实机测试包](frontier-validation.md)。原始基线与候选版本在 Windows 上分别构建，保留原始输出。版本回归用下节的同机比较方法，双端配对使用 `frontier_parity.py`。禁止复用旧版参考包或用 Metal 数据填入 D3D12 参考目录。

### 同机版本差异

保留上一次双滤波采集目录为 `original`，当前采集目录为 `run`。固定相机和曝光，分开报告显示图与线性分量。初始版本没有 HybridRT 种子选项，仅能和当前的默认种子 0 比较。每种滤波器输出 52 份显示图、44 份 PFM 的同机差异热图与分区报告。失去原有亮部的近黑像素占比限值沿用 0.002。

```bash
python3 tests/render/frontier_baseline.py "$run" --reference "$original"
for filter in metalfx reblur; do
  python3 tests/render/frontier_baseline.py "$run/$filter-views" \
    --reference "$original/$filter-views" --versions "$run/$filter-revisions"
  python3 tests/render/frontier_baseline.py "$run/$filter-systems" \
    --reference "$original/$filter-systems" --systems "$run/$filter-systems-diff" \
    --scheduling "$original/scheduling" "$run/scheduling"
done
```

能力和调度对照另有 34 组固定输入，每组各一份原始图和显示图。动态分辨率与帧预算按两次运行的尺寸和计数分别报告，即使末帧同尺寸也不作像素配对。调度目录两次使用同一组数据，只计一次。详情见[同端能力对照](frontier-capabilities.md#同端能力对照)。

### 统一光照回归与计时

使用上文的 `viewer`、场景和环境变量。保持同机串行执行，按独立目录留存每轮结果。每个阶段也可用 `frontier_phase1.py --only` 选择对应模块复测。脚本会继续收集其余独立用例，任一失败时整体退出码非零。

```bash
mkdir -p out/frontier-goal/F01
run=$(mktemp -d "out/frontier-goal/F01/$(git rev-parse --short HEAD)-XXXXXX")
python3 tests/render/frontier_phase1.py "$viewer" "$run/regression"
python3 tests/render/frontier_wavefront.py "$viewer" "$run/pressure" --test pressure --scene "$scene"
python3 tests/render/frontier_kernels.py "$viewer" "$run/kernels" --scene "$scene"
MGIP_FRONTIER_DENOISER=reblur python3 tests/render/frontier_joint.py "$viewer" "$run/reblur-joint"
python3 tests/render/frontier_blender.py "$build/MGIPNative.dylib" "$run/blender"
python3 tests/render/frontier_blender.py "$build/MGIPNative.dylib" "$run/blender-validation" --validation
python3 tests/render/frontier_performance.py "$viewer" "$run/performance" --scene "$scene"
```

`frontier_performance.py` 先写入 `protocol.json`，每档三轮，首 120 帧预热，逐一核对提交序号 121 至 720，另保留 4 帧清空延迟读数。最后分别采 2 组独立 PT 和 2 组分段计时，避免将插桩计入原始耗时。着色误差保留线性值和显示图两个口径，Metal 设备分配读数为逐帧采样的最大值。另采 macOS 进程 RSS 和系统报告的内存占用峰值，统一内存下三者不能相加。原始计时保留在各子目录的 `render.log`，可用 `--report-only` 复核。

### D3D12 着色器预检

在 Metal 机器上使用 Slang 和可供 Slang 调用的 DXC。以下命令读取已配置的 Slang 和 NRD 路径，设置过源码覆盖时以实际来源为准。默认检查九个 DXIL 入口，附加选项按 D3D12Pipelines 生成反射信息并检查 HybridRT 的描述符、线程组与常量偏移。仍需要实际的 Windows 构建和运行。

```bash
slang=$(sed -n 's/^Slang_SLANGC_EXECUTABLE:FILEPATH=//p' "$build/CMakeCache.txt")
sdk=$(sed -n 's/^FETCHCONTENT_SOURCE_DIR_FRONTIER_NRD:PATH=//p' "$build/CMakeCache.txt")
sdk=${sdk:-"$build/_deps/frontier-nrd-src"}
python3 tests/render/frontier_dxil.py "$slang" "$sdk/Shaders" "$run/dxil" \
  --config "$build/frontier-sdk/Shaders" --runtime
```

### X01 同源实机测试包

`frontier_platform.py` 以 `ce074a14bf5901139feb7e2a01dd39a719e07860` 为本轮起点，按清单生成原始源码和当前工作区两份副本。每次变更后在本机另建包，分别计算源码与输入的 SHA-256，检查同名 glTF 依赖内容一致。包仅供本地和经授权的 Windows 主机使用，包含本仓库源码、场景和贴图，请勿提交到 Git。

```bash
python3 tests/render/frontier_platform.py pack "$run/Frontier-inputs.zip"
```

解压后在 Windows x64 开发者终端执行，按 [Windows 构建说明](renderer.md#windows-x64) 配置 Ninja、Vulkan SDK、Slang 和 NRD 4.18.0。脚本需要 NumPy 与 Pillow。每轮使用新的输出目录，保留两个构建各自的命令、系统、驱动、CTest、日志、原始图和读回元数据。

```powershell
python collect.py check
python collect.py negative-tests
python collect.py capture D:/runs/Frontier-01 --nrd $env:MGIP_NRD_ROOT --addons
```

`check` 和 `negative-tests` 只检验包完整性。`capture` 分别编译两版程序，运行各自的 CTest、四视角预览、调度和联合配置，核验 D3D12 与 REBLUR 实际路径，通过 `--addons` 检查两版插件着色器归档，再将两版预览的同机差异写入 `revisions/versions.json`。输出中的 `candidate/views` 和 `candidate/capabilities` 分别供两个 Mac 脚本的 `--reference` 使用。X01 仍需检查基线差异，X02 的通道阈值、时间序列和 X03 长测单独验收。
