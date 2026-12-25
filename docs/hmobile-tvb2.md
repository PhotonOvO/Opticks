# HMobileRenderer 的 Metal 4 Hybrid 渲染管线设计

**状态：HMobile 已接入可选 TVB2 主可见性和表面重建，默认仍使用硬件光栅。** 本文只讨论主可见性、直接光照、阴影和镜面反射。DDGI、RTGI、ReSTIR GI 和辐射缓存均不参与本轮设计与验收。

HMobileRenderer 提供可切换的 **Triangle Visibility Buffer 2.0（TVB2）** 路径。主相机用计算着色器光栅化不透明几何，按可见三角形重建表面。太阳阴影和反射各自按需使用 Metal Ray Query。保留现有硬件光栅 GBuffer 作为画质基准和设备回退路径。

第一项决策是 **TVB2 能否在目标设备上以可接受的成本还原相同的可见表面**。先关掉所有射线效果做对照，再评估每项 RT 效果的增量成本。移动端默认路径由真机数据决定。

### 当前可执行范围

[TVB2Pass](../src/render/features/Surface/TVB2Pass.h) 通过 [Metal 内核](../shaders/hmobile_tvb2.metal) 执行清屏、过滤和分箱光栅化。每个在途帧独占工作区。调用方需保证输入上传完成，缓冲区在 GPU 完成前有效。输出为每像素 64 位深度与 ID 和每个 bin 的实际候选计数。

- `recordIndexed` 接收不透明 MeshRecord 和局部到裁剪空间矩阵，读取局部 uint32 索引和顶点起始位置。首版双面绘制，按提交顺序将三角形连续编号，ID 减去 1024 即为全局三角形序号。表面重建按 ID 范围查找实例和材质，尚未接入 GPU 可见簇表。
- `record` 接收裁剪空间三角形，用于隔离投影与光栅误差。两种入口都使用 32 × 32 bin，默认每 bin 256 项，溢出的候选项在该 bin 内直接原子光栅化。当前投影缓存按三角形容量分配，每项 96 字节，需纳入真机内存评估。
- [GBufferPass](../src/render/features/Surface/GBufferPass.cpp) 在普通渲染阶段按需运行 [TVB2Surface](../src/render/features/Surface/TVB2Surface.h)。全屏片元使用原始三角形的齐次重心坐标和解析 UV 梯度读取材质，输出沿用三张 GBuffer 和反向深度。裁切材质继续走硬件绘制，透明物体仍走前向。速度沿用原有 Pass。
- 首版按场景注册对象去重，使用可见性标志和原始 MeshPool 几何。尚未消费 GPU 剔除的可见簇列表，也未移除深度预通道和现有剔除。每个在途帧各持有工作区。开启本实验并不代表已节省带宽。
- [GPU 测试](../tests/render/metal4_tvb2.cpp) 和 Sponza 实景在 M3 Ultra 开启 API 与 GPU Validation 后运行通过。iPhoneOS 已交叉编译完整 opticks_renderer，未上机验证。

### 运行与对照

Viewer 参数为 `pipeline=HMobile tvb2=1`，C++ 入口为 `HMobileSettings::tvb2`。查看输出中的 `tvb2_active` 和 `tvb2_triangles` 确认实际执行路径。计数代表裁剪前提交的三角形数。Viewer 的 `probe_dispatch` 表示探针是否调度。

```sh
cmake --build build-metal4 --target MGIPViewer metal4_tvb2_tests
ctest --test-dir build-metal4 -R '^metal4_tvb2$' --output-on-failure
# 使用自带透视相机的 glTF 文件，测试脚本依赖 Pillow 和 NumPy
python3 tests/render/metal4_tvb2_scene.py build-metal4/MGIPViewer scene.gltf --output out/tvb2
```

[实景对照脚本](../tests/render/metal4_tvb2_scene.py) 检查最终颜色、基础色、法线、深度、粗糙度和金属度。M3 Ultra 上的 Sponza 测试关闭 GI、TAA 和 Bloom，分辨率为 960 × 540。以下数字为两张 8 位输出图中任一 RGB 通道差值超过 10 的像素比例。深度列是可视化输出，不能代替浮点深度读回。

| 相机 | 最终画面 | 基础色 | 法线 | 深度 | 粗糙度 | 金属度 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| camera0 | 0.282% | 0.492% | 0.398% | 0.000% | 0.459% | 0.003% |
| camera3 | 0.192% | 0.970% | 0.922% | 0.000% | 0.433% | 0.100% |
| wallcamera2 | 0.169% | 0.283% | 0.285% | 0.000% | 0.302% | 0.002% |

每个视角提交 262,204 个不透明三角形，投影缓存约 24 MiB/帧槽。下一步需检查几何边缘的材质过滤和粗糙度差异，测量完整帧耗及真机内存。

## 1. 参考实现与取舍

| 来源 | 可借鉴的机制 | 适用边界 |
| --- | --- | --- |
| Jasper de Winther，*Towards Real-Time Dynamic Global Illumination on Mobile*，`2026-mmg-jasper-rtgi.pdf` 第 8–15、56 页 | Evolve 先写 InstanceID、PrimitiveID、GeometryID 和深度，再生成 UV、法线、速度、模板信息，最后合成光照、反射、天空和水面 | 参考阶段划分和分辨率预算。演讲未说明采用 The Forge 的计算光栅器 |
| The Forge [Triangle Filtering][filter]、[Triangle Binning][bins]、[Bin Rasterizer][raster] | 小三角形直接光栅化，大三角形分箱，两路竞争同一份深度和 ID | 以源码参数为起点，针对 Apple GPU 重测分箱尺寸、原子竞争和带宽 |
| The Forge [Visibility Buffer 2 示例][vb] | 从可见性结果恢复硬件深度，全屏着色 | Opticks 仅在后续硬件深度测试需要时导出深度 |
| The Forge [Screen Space Reflections][sssr] | 深度金字塔、有效工作项压缩、间接调度和时空过滤 | 屏幕空间未命中后补发 RT 射线是本方案的扩展。示例对 Android 有功能限制 |

The Forge 的[版本记录][release]给出了特定移动设备上的支持情况。它能说明方案有移动端实现先例，无法推导出目标 iPhone 的帧耗、持续功耗或画质。

## 2. 目标帧流程

下图表示资源依赖。阴影和反射可独立关闭，关闭两者后可跳过本方案的加速结构构建。

```mermaid
flowchart TD
    Scene[GPU Scene 与当前帧变换] --> Cull[剔除与可见簇表]
    Cull --> Filter[三角形过滤与投影]
    Filter --> Small[小三角形直接光栅化]
    Filter --> Bins[大三角形分箱与光栅化]
    Small --> VB[64 位深度与可见性 ID]
    Bins --> VB
    VB --> Surface[表面重建与深度金字塔]
    Scene --> AS[按需更新 BLAS 与 TLAS]
    AS --> Shadow[太阳光可见性]
    Surface --> Shadow
    Surface --> Base[分簇直接光照与环境光照]
    Shadow --> Base
    Surface --> SSR[屏幕空间反射追踪]
    Base --> SSR
    SSR -->|未命中且有预算| RT[压缩队列与反射 Ray Query]
    AS --> RT
    SSR -->|命中| Refl[反射过滤与合成]
    RT --> Refl
    Base --> Refl
    Refl --> Forward[天空与前向透明物体]
    Forward --> Post[时域重建与后处理]
```

两条光栅路径共用一次清屏。图中的小三角形路径可以直接在过滤阶段执行。加速结构从场景几何构建，保留视锥外可能投影或被反射的物体。相机可见簇表仅服务主可见性。

## 3. TVB2 主可见性

### 3.1 每像素数据约定

初版使用 8 字节对齐的设备缓冲区，每像素一个无符号 64 位整数。采用反向深度，整帧清零，取无符号最大值。

| 位段 | 建议含义 | 约束 |
| --- | --- | --- |
| 63–32 | 反向深度的 float32 位模式 | 裁剪后限制到 [0, 1]，排除非有限值，零统一为正零 |
| 31–10 | 当前帧可见簇索引 | 0 保留，最多 4,194,303 个有效簇 |
| 9–0 | 簇内三角形索引 | 每簇最多 1,024 个三角形 |

```text
id     = (visibleClusterIndex << 10) | localTriangleIndex
packed = (uint64(asuint(reverseDepth)) << 32) | uint64(id)
```

有效 ID 始终非零，远平面深度为零时仍能区分背景。深度完全相同时较大的 ID 胜出。簇分配顺序可能跨帧变化，需单测共面几何的闪烁。任何索引越界都应触发诊断和回退，禁止截位后继续绘制。

可见簇表将 ID 映射到实例、网格、原始三角形、材质及当前和上一帧变换。速度重建和历史校验使用稳定实例与几何标识。RT 命中通过实例和几何映射访问同一套材质及顶点数据。

### 3.2 从三角形到像素

1. **过滤**。对可见簇做三角形投影、面剔除和退化检测。跨近裁剪面的三角形先裁剪再计算包围盒，保留到原始三角形的属性映射。双面材质遵守材质标志。
2. **小三角形**。The Forge 以裁到屏幕内的投影包围盒面积小于 32 × 32 像素为分界。遍历候选像素，在像素中心按统一的左上填充规则测试覆盖。通过透明度测试后才提交 64 位原子最大值。先保留可能覆盖采样点的亚像素三角形。
3. **大三角形**。写入覆盖的所有 bin，再按像素遍历候选项。当前实现为每个像素分配唯一写者，同步后读取小三角形和溢出项的结果，比较并写回。
4. **同步与溢出**。清零、过滤写入、分箱读取、最终表面读取之间显式声明资源依赖。宽松内存序原子操作只保证单地址竞争。记录 bin 峰值和溢出数量，溢出帧重跑安全路径或回退硬件光栅，禁止静默丢面。

The Forge 使用 128 × 128 的 bin、64 × 64 的子区域和 16 × 16 的线程组，单 bin 容量为 4,096，Metal 分支关闭了线程组共享内存中的 64 位原子路径。真机对比 128/64、64/32、32/16 三组边长组合，分别记录列表总长度、热点竞争和执行时间。

### 3.3 表面重建与带宽

按 ID 取三角形顶点，重建透视正确的重心坐标、UV、法线、切线和运动矢量。用同一三角形的解析 UV 梯度选择纹理 mip，避免跨几何边界直接差分。用统一材质函数处理法线贴图、双面翻转和裁切阈值。RT 命中的纹理 LOD 单独验证。

| 资源 | 候选格式 | 字节/像素 |
| --- | --- | ---: |
| 深度与 ID | uint64 | 8 |
| 八面体编码法线 RG、粗糙度 B、金属度 A | RGBA8 | 4 |
| 屏幕速度 | RG16F | 4 |
| 可选硬件深度 | Depth32Float | 4 |

前三项合计 16 字节/像素，导出硬件深度后为 20 字节/像素。这里只计算资源大小，未计分箱、深度金字塔、HDR、历史和读写次数。基础色、自发光可在光照阶段按 ID 获取。需对比重复取材质与缓存额外属性的成本，尤其关注移动 GPU 的片外流量。

## 4. 两项独立的 RT 效果

沿用演讲中的预算做首轮实验。内部尺寸 1170 × 540，两项效果各自宽高减半至 585 × 270。每项每像素一条射线时各有 157,950 个候选样本，合计 315,900 个。实际发射量取决于背景、光照方向、粗糙度、SSR 命中率和预算上限。

**太阳软阴影**。从可见表面向太阳圆盘采样，按几何法线偏移起点，处理裁切材质。输出可见性和可选遮挡距离，按速度重投影，以深度和法线拒绝无效历史，再双边上采样。只调制太阳直接光。无 RT 时使用现有阴影贴图。若只取首个接受的命中，遮挡距离只能作为近似值。

**镜面反射**。按粗糙度和有效表面分类，采样 GGX VNDF 方向。先用深度金字塔做 SSR，命中读取本帧尚未叠加反射的基础光照。压缩未命中队列后按预算发射 Ray Query，命中计算简化直接光照，剩余样本回退环境贴图。合成时替换对应的环境镜面项，避免重复累加。现有[反射着色器](../shaders/rt_reflection_trace.slang)已在 `primaryWeight` 中包含 Fresnel 等权重，合成阶段需统一两条路径的权重约定。

两项效果分别维护分辨率、预算和历史。相机切换、分辨率变化或路径切换时使对应历史失效。先用固定分辨率验收，再接入时域重建。

## 5. Opticks 接入点

| 现有代码 | 需要处理的依赖 |
| --- | --- |
| [HMobilePipeline](../src/render/pipelines/HMobilePipeline.h) | 现有 VisibilitySort 属于排序阶段。增加主可见性分支，保留硬件深度与 GBuffer 路径。明确深度金字塔、分簇光照和前向渲染的输入 |
| [GPUScene](../src/render/gpu_scene/GPUScene.h)、[Meshlet](../src/render/gpu_scene/GPUMeshletBuffer.h)、[几何材质库](../src/render/gpu_scene/GPUGeometryMaterialDB.h)、[加速结构](../src/render/gpu_scene/AccelerationStructureManager.h) | 复用顶点、索引、材质与实例数据，补充可见簇到稳定几何标识的映射 |
| [HMobileRenderer](../src/render/renderer/HMobileRenderer.h)、[FeatureCatalog](../src/integration/FeatureCatalog.cpp)、[光照着色器](../shaders/shader.light.slang) | 当前打开反射会联动 RTGI，功能依赖与着色器也有相应条件。三处一起拆分，验证 GI 关闭时可单开 SSR 或 RT 反射 |
| [IndirectLightingLifecycle](../src/render/pipelines/IndirectLightingLifecycle.cpp)、[RTGITracePass](../src/render/features/HybridRT/RTGITracePass.cpp) | 分离共享的追踪尺寸和资源生命周期，复用反射已有的 8 × 8 分类、队列压缩和间接调度 |
| [StochasticDirectLightFeature](../src/render/features/HybridRT/StochasticDirectLightFeature.cpp) | 保留现有随机直接光路径供比较，首轮太阳阴影实验单独计时 |

## 6. Metal 4 原子操作验证

H0 最小实验使用 Slang 2026.3.1 和 Metal 4.0。对 `RWStructuredBuffer<uint64_t>` 调用 `InterlockedMax` 时，生成的 `atomic_fetch_max_explicit` 在 macOS 与 iPhoneOS 编译中均未找到匹配重载。参考 [The Forge Metal 适配层][metal]，最小实验改用无返回值的 MSL 调用。

```metal
atomic_max_explicit((device atomic_ulong*)ptr, value, memory_order_relaxed);
```

两套 SDK 均通过编译与 metallib 链接。M3 Ultra 开启 Metal API Validation 后，4,096 个地址各由 64 个线程竞争，读回结果零差异。复测时先清零，线程 t 写地址 t / 64，高位深度为 ((t mod 64) + 1) / 64，低位为 t。地址 i 的预期值为 `0x3f80000000000000ull | (i * 64 + 63)`。

**仍待验证**。独立 MSL 内核已纳入构建。在目标 iPhone 上验证设备能力、竞争正确性和吞吐量。能力或管线创建检查失败时走硬件路径。桌面场景对照结果见上表。

## 7. 实施顺序与验收

| 阶段 | 交付与通过条件 |
| --- | --- |
| H0–H1 | 完成原子内核真机验证、路径开关和 ID 编解码测试。覆盖背景、远平面、等深、索引上限与溢出 |
| H2–H4 | 依次实现过滤、小三角形、大三角形分箱。输出 ID、深度、覆盖差异和 bin 热图。强制溢出能回退，无静默丢面 |
| H5–H6 | 重建表面，加入裁切材质、动态几何和速度。对照硬件路径检查法线、UV、mip、运动矢量及反遮挡 |
| H7 | 接入分簇 PBR 与环境光照。关闭 GI 和所有 RT 效果，独立评估 TVB2 的端到端收益 |
| H8–H9 | 先接太阳阴影，再接反射。分别测试全关、单开和同时开启，确认无 GI 调度，记录射线数与历史拒绝率 |
| H10 | 接入 TAA 或 MetalFX，真机持续运行，依据画质、帧耗和热状态选择设备默认路径 |

**第一轮对照方法**

- 固定相机、曝光、分辨率、采样点与材质。关闭抖动、动态分辨率、时域累积和后处理。比较稳定实例与原始三角形标识，避免直接比较帧内簇编号。
- 用微三角形、铺满屏幕的大三角形、跨近裁剪面、共享边、共面重叠、裁切树叶和高重叠热点逐项测试。单独标记边界填充与等深胜者差异，内部像素出现覆盖空洞或错误材质时暂停进入光照阶段。
- Sponza 固定中庭、侧廊暗墙和逆光拱门三个视角，再录制横移序列。先看覆盖、深度和法线，再看直接光、阴影可见性和最终颜色。关 GI 时的暗部亮度不能单独证明表面重建有误。
- 同设备、同场景预热后记录各 pass 与整帧 GPU 时间的 P50/P95、峰值内存、片外读写、bin 分布、溢出次数、SSR 命中率及热状态。把清零、分箱、重建和深度导出都计入 TVB2 成本。缺少真机对照数据时维持硬件路径为默认。

[filter]: https://github.com/ConfettiFX/The-Forge/blob/8c368427e83831b380bfd75a785f8a9d01d81e03/Examples_3/Visibility_Buffer2/src/Shaders/FSL/TriangleFiltering.comp.fsl#L157-L253
[bins]: https://github.com/ConfettiFX/The-Forge/blob/8c368427e83831b380bfd75a785f8a9d01d81e03/Examples_3/Visibility_Buffer2/src/Shaders/FSL/TriangleBinning.h.fsl#L31-L110
[raster]: https://github.com/ConfettiFX/The-Forge/blob/8c368427e83831b380bfd75a785f8a9d01d81e03/Examples_3/Visibility_Buffer2/src/Shaders/FSL/BinRasterizer.comp.fsl#L210-L249
[vb]: https://github.com/ConfettiFX/The-Forge/blob/8c368427e83831b380bfd75a785f8a9d01d81e03/Examples_3/Visibility_Buffer2/src/Visibility_Buffer.cpp#L3017-L3040
[sssr]: https://github.com/ConfettiFX/The-Forge/blob/8c368427e83831b380bfd75a785f8a9d01d81e03/Examples_3/Unit_Tests/src/10_ScreenSpaceReflections/10_ScreenSpaceReflections.cpp#L563-L574
[release]: https://github.com/ConfettiFX/The-Forge/blob/8c368427e83831b380bfd75a785f8a9d01d81e03/README.md#L318-L321
[metal]: https://github.com/ConfettiFX/The-Forge/blob/8c368427e83831b380bfd75a785f8a9d01d81e03/Common_3/Tools/ForgeShadingLanguage/includes/metal.h#L316-L317
