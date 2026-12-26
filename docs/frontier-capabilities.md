# Frontier 统一光照与场景虚拟化

后续开发见 [FrontierRenderer 长任务清单](frontier-goal.md)，包含可直接使用的 `/goal` 指令、任务依赖和验收方法。

当前分支为 `dev_frontier`。以下数据来自 M3 Ultra 上运行的 Metal 4。D3D12 的八个相关着色器入口通过 SM 6.6 DXIL 编译。Windows 运行、驱动行为和跨后端图像一致性尚未验证。基础三模式和四个视角的结果见 [Metal 预览](frontier-metal.md)。

## 运行两阶段联合配置

```sh
export MGIP_ENVIRONMENT_PATH="$PWD/out/hmobile/pre-device/resources/texture/environment/lilienstein_4k.ktx2"
build-frontier-arm64/MGIPViewer out/sponza/camera.gltf --scene-camera \
  pipeline=Frontier frontier_mode=HybridRT tvb2=1 vb_materials=1 \
  rt_motion=1 rt_cache=1 rt_light_tree=1 rt_reuse=PT \
  rt_samples=2 rt_bounces=3 rt_adaptive=1 rt_compact=1 rt_guiding=1 rt_wavefront=1 \
  vg_lod_px=2 vg_rt_px=1 vt_mb=64 vt_pages=1 \
  rt_upscale=1 scale=0.666667 rt_frames=16 pt_sky=0.3 \
  --output preview.png --hdr preview.pfm
```

使用 `scale=1 rt_resolution_ms=16` 可改用动态分辨率。通过 `MGIP_FRONTIER_STATS=1` 可以查看每帧分辨率、抖动、重置原因、缓存命中、重连接和队列计数。统计回读有帧延迟，报告中的计数只覆盖已回读帧。

| 能力 | 已运行的路径 | 限制与验收边界 |
| --- | --- | --- |
| 时序系统 | 相机、刚体、骨骼、形变键、遮挡剔除、局部失效和镜面运动。紧凑路径按绘制 ID 拒绝跨物体历史 | 形变要求固定拓扑和可复用的切线槽。首个镜面命中按局部平面投影，曲面和多次反射可能拖影 |
| 世界空间辐射缓存 | 两代共 8 MiB，置信度控制 2、4、8 帧刷新周期。粗糙次级表面保留直接照明，复用更深弹射。单次几何更新按新旧包围盒并外扩两个世界单位清理 | 超出坐标范围的单元在局部更新时失效。远处遮挡变化可能暂时保留旧辐射。高频光照变化仍可能出现滞后 |
| ReSTIR GI 与 PT | 256 叶光源树用于直接光提案。GI 重连漫反射，PT 增加粗糙高光。复用有限深度的路径后缀，进行重投影、几何雅可比修正和可见性复查 | 实验性有偏估计。每像素两代 GI 共 96 字节，PT 共 192 字节。排除透射、发光次级命中和锐利高光。尚未覆盖任意路径顶点重连 |
| 自适应射线调度 | GPU 阴影、漫反射、高光、透射队列。按历史方差和预算分配样本。透射材质场景中队列与直接调度的原始 HDR 完全一致 | `rt_budget_ms` 只约束光照阶段。每个分量至少一个样本。缓存开启时并发写入顺序会影响结果 |
| VB2 材质 | 256 桶分类、前缀和、散布和带显式梯度的计算着色。HybridRT 使用压缩表面及绘制标识，保留运动附件 | 法线相对片元路径的平均绝对误差为 0.000194。绘制顺序改变要重置历史。DiagnosticRaster 保留完整输出 |
| 时序重建和动态分辨率 | macOS 默认 MTL4FXTemporalDenoisedScaler。REBLUR 采用独立时序重建。动态缩放时输出保持 960×540 | `rt_resolution_ms` 覆盖 HybridRT 的五段 GPU 时间，不含 VB2 和后处理。窗口插帧接入交换链，离屏和 Blender 不触发双呈现。真实窗口帧间隔尚未验证。未集成 DLSS、FSR 或 Ray Reconstruction |

## Phase 1 统一光照核心

| 项目 | 当前路径 | 尚缺 |
| --- | --- | --- |
| 统一 BSDF | PathTracing 和 HybridRT 共用漫反射、GGX VNDF、薄片直透、分量权重与混合 PDF。非透射路径保留原参考积分器的运算顺序 | 多层材质、介质栈、毛发和体积。DiagnosticRaster 尚未统一到这个积分器 |
| Wavefront | `rt_wavefront=1` 把每个分量首样本的首次次级求交与着色拆开，复用候选缓冲的 20 字节保存实例、三角形、距离和重心坐标 | 其余样本和后续弹射仍内联，缺少逐弹射压缩、排序和间接派发 |
| 世界空间缓存 | `rt_cache=1` 使用分级哈希、历史置信度和局部脏区失效。保留次级直接光，仅缓存更深路径 | 完整方向分布、跨单元遮挡变化传播 |
| ReSTIR GI / PT | `rt_reuse=GI` 或 `PT` 复用路径后缀。PT 可追踪新前缀并在较深粗糙表面重连，检查可见性并修正几何权重 | 仍有偏，缺少一般路径映射、镜面链和完整 MIS 验证 |
| Path Guiding | `rt_guiding=1` 配合路径复用，根据重投影后的漫反射路径构造余弦幂提案。BSDF 和引导提案均计算混合密度 | 当前仅引导首个漫反射方向，缺少跨视角的世界空间方向训练 |
| GPU 预算 | `rt_frame_ms=16.67 rt_budget_ms=10 rt_upscale=1` 优先降低额外样本，再按 GPU 渲染图时间分档改变内部分辨率。前者优先于 `rt_resolution_ms` | 时间戳不含图外加速结构更新、CPU 和显示器等待。分辨率下限为 50%，不保证帧率 |

用独立编译的改动前 PT 着色器复查 Sponza 不透明场景，64 spp、4 次弹射的 PFM 与本次构建逐字节一致。另一个透射测试把临时 glTF 的透射率设为 0.55，比较直接、排队和分离求交的降噪前 HDR。该测试验证调度一致性，未验证透射能量的物理准确性。

## Phase 2 虚拟化场景

| 项目 | 当前路径 | 尚缺 |
| --- | --- | --- |
| Virtual Geometry | 从静态 meshlet 生成多级索引，按投影误差选择几何 | 大场景离线分块、增量解压和传输 |
| Cluster DAG | 分组简化锁定边界，粗簇共享细簇范围，CPU 遍历同组只展开一次 | GPU 逐簇遍历和动态切换 |
| GPU LOD | `vg_lod_px=2` 按对象选择间接绘制索引范围。HybridRT 用射线偏移限制额外简化，以减少光栅和 BLAS 不一致导致的黑斑 | 该限制可能使 HybridRT 保持原级别。需要逐簇选择与动态 BLAS 协同 |
| Virtual Texture | `vt_pages=1 vt_mb=64` 将符合条件的方形底色图打包为带边界的 64×64 页。按细节损失选择常驻页，其余采样低分辨率图 | 未实现屏幕反馈、按需调页、硬件稀疏映射和全通道分页 |
| RT 几何 | `vg_rt_px=1` 在上传时按相机选取簇，光栅与 BLAS 使用同一份基础索引 | 尚未实现随相机移动异步换入几何和 BLAS |
| 驻留管理 | `vt_mb` 只约束基础纹理载荷。保留原始资源，切换配置时重建场景。固定 KTX2 和遮罩纹理等，预算无法容纳时报告错误 | 目前由 CPU 决策，缺少统一显存上限、GPU 请求队列、逐页淘汰和跨帧安全回收 |

Sponza 联合场景生成 5,907 个簇和 12,693 条共享连接，105 个网格使用代理，基础三角形从 262,204 降至 186,227。纹理载荷从 192 MiB 降至 59.1 MiB，5,376 个虚拟页中 252 个细页常驻。该数字不含 mip 链、加速结构、历史缓冲和 CPU 源数据。分页与全量纹理的 PT Albedo 平均绝对误差为 0.02266，说明材质细节有损失。单独开启 GPU LOD 时，DiagnosticRaster 显示法线差异为 0.00252，HybridRT 该视角的法线差异为零。

## 同机对照

固定相机，输出 960×540。HybridRT 默认 16 帧、每分量最多 2 个样本、3 次弹射。误差为末帧线性 RGB 相对同场景全量 PT 的 MAE。时间列为去掉前五次回读后的 GPU 渲染图中位数与 P95，单位为 ms。缓存存在并发写入差异，短测不用于证明稳定帧率。

| 测试 | MetalFX 中位 / P95 | MAE | REBLUR 中位 / P95 | MAE |
| --- | ---: | ---: | ---: | ---: |
| fixed | 43.37 / 45.50 | 0.008965 | 42.47 / 43.91 | 0.012666 |
| gi | 47.12 / 49.05 | 0.008975 | 44.97 / 46.84 | 0.012632 |
| path | 52.24 / 53.77 | 0.009009 | 47.83 / 51.05 | 0.012636 |
| combined | 38.35 / 40.01 | 0.009058 | 36.31 / 38.07 | 0.012556 |
| guided | 38.67 / 39.51 | 0.009018 | 37.26 / 38.90 | 0.012570 |
| guided_scaled | 20.86 / 21.65 | 0.008751 | 19.55 / 21.31 | 0.014666 |
| managed | 20.03 / 21.42 | 0.009354 | 18.88 / 20.12 | 0.014902 |
| paged | 19.76 / 21.49 | 0.009733 | 18.69 / 19.66 | 0.015098 |
| frame_budget | 17.66 / 36.62 | 0.008908 | 16.98 / 34.37 | 0.014775 |

`combined` 合并缓存、光源树、PT 复用、自适应采样和材质分类。`guided` 加入引导和分离求交。`guided_scaled` 从 640×360 重建，`managed` 继续开启几何简化与纹理预算，`paged` 再启用分页。`frame_budget` 单独在光照联合配置上运行 80 帧，不开几何简化或纹理分页。目标 16.67 ms 时两种降噪器末 8 次回读的中位数分别为 15.31 ms 和 14.39 ms。

## 复现与跨后端验收

```sh
python3 tests/render/frontier_capabilities.py build-frontier-arm64/MGIPViewer out/sponza/camera.gltf out/frontier-metal/phase12
MGIP_FRONTIER_DENOISER=reblur python3 tests/render/frontier_capabilities.py build-frontier-arm64/MGIPViewer out/sponza/camera.gltf out/frontier-metal/phase12-nrd
```

测试依赖 Python、NumPy、Pillow 和可写入临时 glTF 的场景目录。Windows 对照包 `out/frontier-metal/Frontier-six-reference.zip` 包含场景、环境、Python 测试和 PowerShell 入口。需用包含本次改动的 Windows D3D12 版本执行。用 `capture.ps1 -Viewer <MGIPViewer.exe>` 生成 `d3d12` 和 `d3d12-systems`，分别传给预览和联合测试的 `--reference` 参数。

测试核对输入文件哈希、相机矩阵、材质和几何数量、渲染参数与实际后端，并报告 HDR 和显示 RGB 的误差。动态分辨率的变化依赖设备耗时，跳过该项跨设备逐像素比较。对照验收仍需检查运动遮挡边缘、反射残影、暗部漏光和窗口呈现。
