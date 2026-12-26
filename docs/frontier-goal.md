# FrontierRenderer 长任务清单

分支 `dev_frontier` · 实现基线 `acee99f` · 当前进度 **待启动** · 首项 **A01**

[续做记录](#执行与续做) · [Phase 1](#phase-1-统一光照核心) · [Phase 2](#phase-2-虚拟化场景) · [实机验收](#x-实机验收与交付) · [远端交付](#远端交付) · [判定标准](#如何判定通过) · [复现命令](#复现入口)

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
| 待启动 | A01 | `acee99f`，见上表 | 尚未开始本轮执行 | 固定输入并复现基线 |
| 待外部验证 | X01 | [Windows 流程](frontier-vb2.md) | 缺同版本 Windows GPU 运行数据 | 有设备后先采旧基线，再采候选版本 |

## A / 测试起点

- [ ] **A01** 固定输入。记录相机 `camera0`、`camera3`、`wallcamera2`、`frontier-masked` 和联合测试的 `camera.gltf`。核对外部几何、纹理和环境哈希，运行下方基线命令。检查实际后端、渲染路径、滤波器和输出尺寸。缺失资产时保留原场景待验，先用可生成的小场景推进。
- [ ] **A02** 建立可重复的小场景。至少包含白炉与材质球、薄墙与移动遮挡物、镜面与粗糙反射、玻璃、暗室小窗、密集实例和跨页棋盘格。每个用例有已知预期或独立参考，提供固定相机和可重复的移动轨迹。
- [ ] **A03** 扩展测试输出。PT 已有 `pt_seed`，另为 HybridRT 提供可复现的独立种子。保存降噪前 HDR、分量、法线、深度、运动、最终显示图和时间序列。提供局部误差图与机器可读报告。故意改变相机或停用被测路径时测试必须失败。

## Phase 1 统一光照核心

### B · Unified Material / BSDF System

入口为 [材质解码](../shaders/material_surface.h)、[共享散射函数](../shaders/intro/frontier_transport.slang) 和 [参考积分器](../shaders/intro/intro_reference_pt.slang)。

- [ ] **B01** 统一硬件 GBuffer、VB2、RT 命中的材质语义。覆盖金属粗糙度、镜面光泽度、F0、切线空间、正反面法线、遮罩、发光、透射、纹理梯度和颜色空间。用相同表面的属性图定位解码差异，保留原有材质资产兼容性。
- [ ] **B02** 建立统一的散射求值、采样、PDF 与事件类型接口。区分离散透射概率和连续方向密度。让直接光、后续弹射、重连和引导共用定义。白炉、PDF 积分、采样频率、极端粗糙度和掠射角测试无异常能量或非有限值。
- [ ] **B03** 补齐分层材质和介质边界。先实现涂层与透射贴图，再覆盖 IOR、厚度、吸收、全反射、嵌套介质和透射阴影。用平板、嵌套玻璃及粗糙介质验证折射方向、能量和出入栈。单独记录光栅近似。
- [ ] **B04** 验证三个模式的公共材质输入。DiagnosticRaster 保持其光照策略，HybridRT 和 PT 对同一表面使用一致的散射模型。保留独立参考 PT 及旧版薄片模式，原有不透明场景发生变化时逐项解释差异并补回归。

### W · Wavefront Ray Tracing Architecture

依赖 B02。入口为 [HybridStagePass](../src/render/features/FrontierHybridRT/HybridStagePass.cpp)、[Hybrid 着色器](../shaders/shader.frontier_hybrid.slang) 和 [FrontierRenderer](../src/render/renderer/FrontierRenderer.h)。

- [ ] **W01** 定义跨阶段路径状态和队列布局。携带像素、样本、弹射深度、随机状态、吞吐量、PDF、事件、介质和命中信息。核对 C++ 与 Slang 大小、对齐、地址上限和每像素开销。将队列化与自适应采样解耦，以便同样本对照。
- [ ] **W02** 把 `traceLobe` 中剩余内联循环拆为生成、求交、命中或未命中、着色、阴影、继续与归约。覆盖漫反射、高光和透射的全部样本及弹射。逐层输出输入、终止、继续与阴影计数，验证每条路径恰好消费一次。
- [ ] **W03** 采用双缓冲队列、GPU 压缩、按材质或事件分桶及间接派发。复用 RHI 的 `dispatchIndirect`。检查写入到间接读取的屏障、空队列、溢出分批和跨帧资源寿命，正常运行不依赖 CPU 读回计数。
- [ ] **W04** 比较内联与队列后端。固定样本和种子，先关缓存、降噪、复用和自适应，再逐个打开。在小场景覆盖 `rt_samples=1…8`、`rt_bounces=1…4` 与非 8 对齐尺寸。检查每层工作量、无丢样本、无重复累积，保留既有原始 HDR 精确对照。

### C · World Space Radiance Cache 2.0

依赖 W02。缓存状态与分配见 [FrontierHybridFeature](../src/render/features/FrontierHybridRT/FrontierHybridFeature.cpp)。

- [ ] **C01** 扩展世界空间条目，明确入射与出射辐射含义，增加方向分布、方差、样本数和寿命。处理哈希冲突、层级过渡、坐标越界与容量不足。方向光测试中相反方向可区分，碰撞不能串色。
- [ ] **C02** 实现跨视角复用和动态失效。按几何、光源、材质与遮挡变化更新受影响区域，区分相机切换和场景切换。用薄墙、开关灯、移走遮挡物和相机往返检查漏光、旧光残留与重新收敛帧数。
- [ ] **C03** 对比关闭、冷启动、预热与动态更新。记录命中、拒绝、刷新、淘汰、实际节省的深层射线、GPU 时间、内存和对 PT 的误差。验证直接光没有重复计入。未测得净收益的配置保持可选。

### R · 完整 ReSTIR GI / PT

依赖 B02、W04。先关闭缓存、引导和降噪验证估计器，随后检查与 C 的组合。

- [ ] **R01** 明确 GI 与 PT 的候选分布、目标函数、权重和、有效样本数、归一化、路径测度和零概率处理。用可枚举的小路径集合做 CPU 对照，校验 GPU 的选中频率及期望贡献。
- [ ] **R02** 分离 GI 初始候选、时间复用、当前帧空间复用与最终可见性验证。读写分代，处理遮挡解除、法线变化、运动、形变与相机切换。单独开关各阶段，检查拒绝原因、历史年龄和错误复用。
- [ ] **R03** 扩展 PT 至支持深度内的路径重放、重连和混合映射。覆盖不同前缀、锐利高光链、透射与发光终点。验证正反映射、雅可比、可见性和 MIS。不可映射路径保留正确的新样本贡献，报告各类路径的成功与回退计数。
- [ ] **R04** 独立验证偏差和方差。用多种子高采样 PT 或解析场景验证全图与暗部、镜面、玻璃区域。分别测试仅时间、仅空间、组合与无复用。权重截断、历史上限及缓存近似单列，不能用降噪后的 MAE 证明无偏。

### G · Path Guiding

依赖 C01、W04、R01。当前入口为 `proposeDirection`。

- [ ] **G01** 将引导从单像素上一帧后缀扩展为可跨视角训练的世界空间方向分布。独立管理训练与采样代次，允许关闭 ReSTIR 和辐射缓存后单独运行。检查训练样本来源、老化及动态失效。
- [ ] **G02** 在符合条件的多次弹射上混合 BSDF 与引导提案，保留完整采样支持。对两个分支求同一混合密度，正确处理镜面离散事件、零能量和无训练数据。用已知方向分布验证 PDF 和抽样频率。
- [ ] **G03** 用暗室小窗、遮挡变化和视角往返比较等射线数、等 GPU 时间的误差与方差。分别报告冷启动和预热结果，验证与 R、C 联合开启时没有重复权重或自反馈增亮。

### P · GPU Performance Budget

计时接入可从 A03 开始。入口为 [FrameRecording](../src/render/frame/FrameRecording.cpp) 和 [RenderHost](../src/integration/RenderHost.cpp)。

- [ ] **P01** 逐帧记录 CPU 提交、上传、AS 构建、VB2、各弹射、缓存、复用、降噪、重建、后处理和呈现。对齐提交帧号与延迟回读，统计缺失读数。异步队列用实际重叠时间计算关键路径，避免重复相加。
- [ ] **P02** 联动射线、缓存刷新、复用候选数和分辨率预算。定义质量下限、恢复条件与滞回。压力突增、恢复、窗口缩放、切镜和时间戳不可用时验证控制器不会持续振荡或反复清空历史。
- [ ] **P03** 在固定质量与动态预算下分别长测，按下方性能协议记录 P50、P95、P99、超时率、分辨率、样本分布、峰值内存及画质。不能靠静默关掉被测能力、插帧或改变曝光达标。
- [ ] **F01** Phase 1 联合验收。B、W、C、R、G、P 全部通过本地测试。对可切换的功能运行全关、逐项启用、全部启用、全开逐项关闭，检查实际计数和隐式联动。通过多视角三模式、两种滤波、运动、形变、反射和预算回归。另测不带 NRD 的默认构建，确保 MetalFX 可独立工作。保存一套供 Phase 2 比较的固定质量结果。

## Phase 2 虚拟化场景

以 F01 为对照，先完成几何和驻留基础，再接入纹理与 BLAS。**关键测试是在同一渲染会话内移动相机**。重新启动 Viewer 或重新上传整个场景无法验证流送。

### V · Virtual Geometry

- [ ] **V01** 将 [现有聚簇](../src/integration/FrontierClusters.h) 扩展为可重复的离线构建。生成版本化页目录、边界、误差、材质区间、稳定 ID 和粗级常驻数据。验证同输入可复现，旧版、损坏与缺失数据有明确处理。
- [ ] **V02** 按页读取、解压和上传顶点、索引与属性。验证仅加载根页即可出图，任意顺序补页不改变材质和实例映射，全精度结果与原始网格一致。

### D · Cluster DAG

- [ ] **D01** 构建可持久化的父子依赖、共享边界与误差层级。验证无环、依赖范围合法、误差保守、边界无裂缝。CPU 参考遍历检查每个区域有且仅有一份有效覆盖。
- [ ] **D02** 实现 GPU 层级遍历与细化请求。用全驻留、随机缺页、乱序完成、共享子簇和队列溢出验证结果。缺少细节时保留可用祖先，检查 GPU 与 CPU 的覆盖、误差及去重结果。

### M · GPU Residency Manager 基础

入口为 [FrontierResidency](../src/integration/FrontierResidency.h)。M01–M02 先提供各资源类型共用的接口，M03 待纹理与光追接入后完成。

- [ ] **M01** 统一几何页、纹理页和 AS 的资源 ID、版本、优先级和状态转换。GPU 输出去重请求，异步完成读取、上传与发布。测试取消、重试、跨场景过期请求与读取失败。
- [ ] **M02** 建立分帧页表、安全发布和延迟回收。正在被图形、计算或光追队列访问的资源不可重用。用故意延迟的完成信号、紧预算和多帧在途测试无悬空引用、无全局等待、根页不被淘汰。

### L · GPU LOD

- [ ] **L01** 将按对象选择升级为按簇选择。根据屏幕投影误差、视锥、遮挡、实例缩放与实际驻留生成 GPU 间接命令。检查 VB2、硬件绘制和阴影覆盖，运动过程中能实际切换多个层级。
- [ ] **L02** 加入切换滞回、过渡和历史失效。相机沿阈值往返、快速穿越门洞并切换分辨率，验证无持续抖动、空洞、重复三角形和残留旧表面。HybridRT 与 BLAS 的联动在 S02 验收。

### T · Virtual Texture

- [ ] **T01** 从 [底色图静态分页](../src/integration/FrontierTexturePages.h) 扩展到多级页表、边界、常驻粗级、正确纹理梯度和跨页过滤。覆盖非方形底色、法线、金属粗糙度、遮罩与发光，验证 sRGB、线性和透明覆盖语义。
- [ ] **T02** 接入屏幕及光追命中的缺页反馈，按优先级加载、替换和回收。硬件稀疏映射按设备能力选择，保留跨后端图集路径。镜中可见而屏幕外的纹理也能触发请求。
- [ ] **T03** 在页池放不下全部细页的场景中按 A → B → A 移动。记录请求、命中、换入、淘汰、回访、驻留字节和缺页收敛帧数。对照全驻留图检查接缝、模糊、闪烁与遮罩漏光，确认没有整场重传。

### S · RT Geometry Streaming

入口为 [AccelerationStructureManager](../src/render/gpu_scene/AccelerationStructureManager.cpp) 和 [RTSceneFeature](../src/render/features/RTScene/RTSceneFeature.cpp)。

- [ ] **S01** 将页驻留变化接入 BLAS 分批构建、更新与压缩，在依赖满足后发布对应 TLAS、几何与材质索引。旧结构保留到最后一次引用结束。验证增量更新、构建失败和设备内存压力下仍有有效代理。
- [ ] **S02** 同步光栅与光追的几何版本。复查 Sponza 旗帜自遮挡、暗墙、薄几何、阴影、反射和透射。记录差异像素与对应版本，排除用增大射线偏移、关闭 LOD 或频繁重置历史掩盖错误。
- [ ] **S03** 联动动态实例、骨骼、形变和发光网格。移动相机且同步改变姿态，验证可见性、反射运动和缓存局部失效。固定拓扑更新不应每帧重建全场景。

### M · GPU Residency Manager 联合预算

- [ ] **M03** 统计几何、纹理全 mip、BLAS/TLAS、构建临时区、正在释放的旧页、历史与队列。区分逻辑预算、真实分配和设备统计，明确共享资源去重及峰值上限。测试容量充足、持续超订、预算收缩和小于固定成本四种情况，检查降级、恢复及错误报告。
- [ ] **F02** Phase 2 联合验收。在同一连续会话内重复近景、远景、遮挡、快速切镜与回访。证明实际换页、回收和 BLAS 更新均发生，预算内无持续增长，无整场重载。复跑 F01，对比全驻留和受限驻留的画质、帧时间及内存。

## X 实机验收与交付

- [ ] **X01** 在 Windows D3D12 构建原始基线与候选版本，分别运行 CTest 和同一批场景。保存 GPU、驱动、SDK、版本、资产哈希、参数、相机及实际执行路径。对比默认行为，隔离共享代码给 D3D12 带来的变化。
- [ ] **X02** 对同版本 Metal 4 和 D3D12 做三模式配对。DiagnosticRaster 查 VB2、硬件光栅、异步队列、阴影与后处理。PT 查原始 HDR 与首交属性。HybridRT 先查可见性、运动和降噪前各分量，再做两端 REBLUR 对照，最后单列 Mac 原生 MetalFX。动态分辨率用固定内部尺寸重放，再单独比较控制器。
- [ ] **X03** 在可用设备分别完成连续压力测试。按 [Bistro West 验收](frontier-vb2.md) 复跑 Windows 既有一小时场景，另测新联合配置。在 Mac 复跑运动、形变、反射和窗口呈现，区分离屏吞吐、真实呈现间隔和插帧。记录验证层错误、超时、内存趋势及最差帧。
- [ ] **X04** 更新能力文档、运行命令、参数默认值、兼容性与已知限制。逐项索引证据，列出仍失败或缺少验证的部分。新环境按文档重跑最小用例，确认不依赖个人临时脚本。核对 F01、F02、X01–X03 的通过证据，完成验收记录。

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
- 性能测试用同一设备 Release 构建，关闭验证层和并发 GPU 负载。每档预热 120 帧，连续采集至少 600 帧，重复 3 次。保留启动与切换成本。现有 `rt_frames` 上限为 128，长测使用持续会话或扩展基准程序，不能拼接多次冷启动伪造连续帧。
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
  renderer_selection_tests pass_execution_tests frame_history_tests rt_framework_contract_tests frontier_nrd_tests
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
- Windows 现有本地包为 `out/frontier-metal/Frontier-six-reference.zip`。核对源码版本、测试脚本和场景后，在解压的 `Frontier` 目录用 PowerShell 运行 `.\capture.ps1 -Viewer <MGIPViewer.exe 的实际路径>`。更新脚本后同步打包。回到 Mac 在新输出目录复跑，给预览脚本追加 `--reference <d3d12 目录>`，给联合脚本追加 `--reference <d3d12-systems 目录>`。禁止用 Metal 结果填入 Windows 参考目录。
