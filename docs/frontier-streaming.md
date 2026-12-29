# Frontier 场景虚拟化

[验收清单](frontier-goal.md) · [能力实测](frontier-capabilities.md)

## 几何归档与回放

用同一版本的 Viewer 构建、校验和回放。示例需要带相机及资源的场景和空输出目录。

```sh
viewer=build-frontier-arm64/MGIPViewer
run=$(mktemp -d)
"$viewer" out/sponza/camera.gltf --build-geometry "$run/map.fvg" --scene-data "$run/map.fscene"
"$viewer" --check-geometry "$run/map.fvg"
for cut in roots full; do
  "$viewer" "$run/map.fscene" --geometry "$run/map.fvg" --geometry-cut "$cut" --page-order 9141 \
    --scene-camera --output "$run/$cut.png" --hdr "$run/$cut.pfm" \
    pipeline=Frontier frontier_mode=HybridRT tvb2=1 rt_view=Noisy rt_frames=2
done
python3 tests/render/frontier_geometry.py "$viewer" "$run/build" --scene out/sponza/camera.gltf
python3 tests/render/frontier_geometry.py "$viewer" "$run/upload" --test upload --scene out/sponza/camera.gltf
```

- `.fvg` 是小端 FVGP v2。v1 缺少可验证的误差上界，加载时要求重新构建。头部 64 字节，网格、实例、页目录记录分别为 40、12、88 字节。页 ID 高 32 位是网格号加一，低 32 位是网格内页号加一。每页封装一个簇，最多 124 个三角形。目录和每页都有独立校验。目录给出绝对偏移、字节数、局部范围、误差和依赖。常驻粗级集中在载荷起始处，细节页可单独寻址。
- 顶点用 meshoptimizer 编码，解码后每顶点 48 字节，依次为位置、法线、UV 和含方向符号的切线。索引序列包含源顶点号、页内三角索引和叶面的源序号。发光、透射、遮罩和动态等不宜静态简化的网格保留原级。源面序号保留同位置的不同三角形。
- `.fscene` 复用场景缓存，几何数组为空，保存实例、材质、相机和纹理。加载时校验源标识及绑定。环境贴图仍沿用原有运行配置。仅构建 `.fvg` 时可省略 `--scene-data`。命令拒绝覆盖已有归档。
- `roots` 仅读取根页。`full` 先读常驻页，再按源序号恢复叶面，沿用源场景的 meshlet 顺序和 RT 面序。使用 `--page-order 0` 顺序回放，4294967295 逆序，其他值指定打乱顺序的种子。此处的静态切面用于检验数据，不能与旧式 `vg_lod_px` 或 `vg_rt_px` 叠加。
- HDR 伴随 JSON 中的 `geometry_reads`、`geometry_read_bytes` 是实际读取的页数和压缩载荷，`geometry_pages` 是本次切面使用的页数。`mesh_copies` 与 `mesh_upload_bytes` 记录基础网格的上传指令和字节数。连续的源面可能来自不同叶页，因此同一页可以有多段。纹理、附加 meshlet 索引和 BLAS 需另行计量。

## 簇依赖和误差

```sh
cmake --build build-frontier-arm64 --target MGIPViewer frontier_dag_tests
ctest --test-dir build-frontier-arm64 -R '^frontier_dag$' --output-on-failure
python3 tests/render/frontier_dag.py "$viewer" "$run/dag" --scene out/sponza/camera.gltf
```

每个网格的页按从叶到根的次序保存。每组的父页共享一个完整的子页区间。区间必须在组边界结束，层数严格递减，所有区间有序且连续地覆盖非根页。CPU 参照遍历只在子区间全部驻留时细化，缺页时保留整组并请求缺失子页。

构建时锁定每组有向边界的端点，抵消相反半边后按源顶点号检查方向与重数。若简化仍改变了边界，该组保留原面。校验时还会对各页重复顶点逐字节比较。对于每个源三角形，在同一个目标三角形上为三个顶点选择匹配点。用相同的重心坐标插值就能覆盖整个源面，距离不超过三个顶点位移的最大值。交换两组的方向取最大值，再加上子级最大误差，向上舍入。这个上界在大平面上可能偏保守。目录按模型空间记录，投影时还要考虑实例缩放。只有完整校验会读回全部冷页重新验证几何，根级预览始终按需解码。

v2 在曲面和 Sponza 上分别使用 649、6645 页，常驻 45、913 页。Sponza 根级为 87164 个三角形，压缩 3953464 B，基础顶点与索引上传 6461856 B。逐面恢复 262204 个三角形的上传量为 12653616 B。三种补页顺序的全精度输出均与原场景逐值一致。

## GPU 遍历

```sh
python3 tests/render/frontier_dag.py "$viewer" "$run/gpu" --gpu --scene out/sponza/camera.gltf
ctest --test-dir build-frontier-arm64 -R '^frontier_dag_gpu$' --output-on-failure
```

`frontierTraverse` 直接使用目录中的组边界、父依赖和保守误差。一次清理和四层计算通过缓冲屏障衔接。只有组首可以展开子区间，父组未展开时子组保持未访问。密集页标记记录完整切面与全部缺页，紧凑队列有独立容量。即使队列容量为零，当前切面仍保留可用祖先，完整缺页集合仍可用于重试。CPU 参照遍历不向 GPU 提供选择结果。

Metal 4 实测 549 个切面，包含全驻留、伪随机缺页、乱序补齐及请求容量 0、1、7 和全容量。共 199 次溢出，逐次按全容量重试，核对请求去重、上限保护、访问次数、回退次数、最大误差及每个所选页。此项验证选择和反馈。实际页面回收及间接绘制另验。

## 异步驻留

```sh
cmake --build build-frontier-arm64 --target MGIPViewer frontier_residency_tests
python3 tests/render/frontier_residency.py "$viewer" "$run/residency" --scene out/sponza/camera.gltf
```

驻留管理分开处理资源类型、稳定 ID、场景代号和内容版本。重复请求提升优先级，重试使用新的流水号。读取线程只访问源数据。渲染线程收取异步结果，合并成有限个上传批次，轮询各自的完成信号。新版本完成后才替换可见映射。场景切换、取消与失败不会错误发布过期资源。几何和纹理共用按 48 字节对齐的缓冲池，BLAS 和 TLAS 使用原生资源句柄与各自的生产队列。构建临时对象和结构本身的持有期分开。

`frontier_residency_tests` 读取归档后先固定根级，每轮使用 GPU 遍历生成的缺页集更新驻留。双验证层下重复三次，曲面和 Sponza 每次分别核对 2862096 和 33873312 字节的 GPU 回读。三轮均有队列溢出，完整恢复 604、5732 个细页。另测真实坏页、短读、取消、跨场景晚到、优先级、同号纹理、实际 BLAS 构建及失败后保留旧结构。这里的纹理检查验证传输，采样和镜面反馈在 T 项单测。

### 分帧页表

在 `FrontierPagePool::begin` 传入本帧有序的逻辑页名，获得不可变的 GPU 表。每行 64 字节，包含资源 ID、场景代号、流水号、字节数、类型、版本、偏移、有效及固定标记、原生 AS 标识和保留位。表满时返回空视图，调用方可以延用上个切面。未提交的视图可丢弃，已提交的视图必须提供所有读者的实际提交信号。只有全部队列完成后才能复用表和旧地址。槽位重新发布时更换代号，拒绝旧 CPU 视图。正常分配、提交和退役不会等待队列，关闭时会等待持有资源的提交。

回归用例在 576 字节的池中让三帧同时持有三页。图形和计算队列实际读回页表，光追实际读取顶点及索引构建 BLAS。测试按顺序延迟管理器对三个完成信号的观察，校验回读的旧表、回收字节及地址复用。峰值 576 字节，根页没有被淘汰，正常路径的等待次数为 0。测试中的延时由队列观察器控制，实际 GPU 延迟需另外采样。

## 按投影误差绘制

`--geometry-cut stream` 只预热根页。用 DiagnosticRaster 和 `vg_lod_px=6 frustum=1 occlusion=1 tvb2=1 atlas=1` 观察按簇剔除，`vg_lod_px=0` 要求所有叶级到位。非等比缩放用变换的最大伸长上界，多实例共享几何时取最严格的可见深度界限。GPU 以投影误差选择整个依赖组，子级未到齐时继续画父级。主机异步轮询结果，保留最后一份完整切面，按本帧页表写入绘制范围。GPU 结合视锥及 HiZ 压紧间接绘制。阴影使用相同的页地址和层级，保留镜头外的遮挡物。

用 `MGIP_FRONTIER_STREAM_TRACE=1` 导出每帧的页号，`tests/render/frontier_lod.py` 独立检查簇覆盖、缩放、移动、回访、硬件光栅与 VB2、阴影及遮挡开关。几何池分别报告分配量、占用和传输量。受限预算和光追联动见下文的联合压力测试。

`vg_transition=1` 默认启用。运动中，已细化的组在投影误差低于目标的 80% 时才退出，粗级超过 110% 才进入。静止三帧后回到指定误差，避免来回接近同一视点时停在不同层级。按已完成的 GPU 遍历分三批、每次只替换完整依赖组。切面版本改变时清除过期的深度预通道地址，按变动页在前后视图的投影并集标记 12×6 区域。速度与 TAA 在标记范围内拒绝旧表面，其他位置继续重投影。回归脚本为 `tests/render/frontier_lod_transition.py`。

## 多级材质纹理

为 Frontier 设置 `vt_stream=1`。默认 `vt_mb=0` 全驻留，正值表示以 MiB 计的物理纹理上限。`vt_pages=1` 是原有静态底色对照，两者互斥。源图保留在 CPU 端。RGBA8 图在原有描述符槽使用线性表，按颜色空间共用两张物理图集。KTX2 以及最长边不超过 32 的小图保留原始绑定。图集与表只有一级物理 mip，全部虚拟 mip 使用和普通上传相同的奇数面积过滤。sRGB 的 RGB 在过滤前解码，透明度、法线、金属粗糙度与遮蔽图逐通道线性处理。

通用图集页内 64×64，Metal 稀疏页内 62×62，四边各包一像素，余数页也按原始 mip 宽高环绕。最长边 ≤ 32 后，余下各级连同各自边界打包到一个常驻槽。每个三线性采样点从所需级别开始逐级查表；缺失时用原始 UV 在下一级重新寻址。光栅从原始 UV 偏导计算足迹，硬件和 VB2 的着色、遮罩、阴影走相同查表。独立 PT 首交用相邻射线与同一三角平面的交点计算 trilinear 梯度，次级射线沿用各自的锥体 mip。

`tests/render/frontier_virtual.py` 同时比较未分页的 GPU 路径与独立 CPU 积分。包含五种图、负 UV、重复、385×193 奇数尺寸、跨页、七个距离、遮罩投影、全驻留与仅常驻尾部。统计 `vt.logical` 为源 mip 总字节，`vt.allocated` 包含表、图集最后一行空位及直接绑定，未计设备对齐、驱动开销与 CPU 副本。

### 屏幕与射线反馈

`vt_storage=Auto` 在开启 `vt_stream=1` 且指定正预算时探测硬件。Metal 4 需要设备报告支持 placement sparse，两种 RGBA8 格式均支持 16 KiB 的 64×64 页，且每种格式的虚拟范围能装入 256×256 页的寻址空间。自动模式不满足条件时使用紧凑图集。显式 `Sparse` 不满足条件会返回错误。显式 `Atlas` 保留跨后端路径。全驻留的自动模式采用图集。

稀疏纹理给每个逻辑页确定固定虚拟位置。初始只上传常驻尾部，页从 GPU 表发布前按堆偏移绑定。换出先等待纹理读者的队列信号，再解映射、重映射、拷贝并更新表。Metal 4 的资源状态屏障保证映射对复制可见。图集直接改写物理槽和表项。两者均在图形队列提交，异步可见性队列使用 GPU 等待。CPU 只等即将复用的帧槽。

主视命中优先。同一类按两倍屏幕访问加次级访问排序，已驻留页的得分乘 9/8。每批上限 32 页。两条工作线程处理 RGBA8 后备数据，使用现有页池的取消、去重与退休逻辑。独立 PT 在同一轮累积里冻结纹理版本。收敛帧没有发射射线时保留先前请求。新版本发布才重启该轮采样。

`MGIP_FRONTIER_STREAM_TRACE=1` 额外导出每帧页号、入选权重、槽位、换入与淘汰集合。默认报告保留请求、命中、缺页、回访、传输和版本。命中与缺页按一份已完成的 GPU 反馈中去重的页计数，`screen` 与 `rays` 按采样点计。高负载会使反馈晚于输出。请以 `feedback` 核对来源帧。硬件路径另记 `maps` 与 `unmaps`，不含初始化映射。

```sh
python3 tests/render/frontier_texture_feedback.py "$viewer" "$run/feedback" --sparse
```

`--sparse` 要求确实选中硬件并复测图集。没有硬件支持时省略该参数，只验收通用路径。生成的两组镜面场景中纹理面都在相机背后。其中一组用点光源，排除显式采样发光面产生的请求。另一组测试发光网格的直接光和 BSDF 采样共用纹理表。

### 纹理超订、遮罩与收敛

```sh
python3 tests/render/frontier_texture_stream.py "$viewer" "$run/travel" --sparse
python3 tests/render/frontier_texture_stream.py "$viewer" "$run/lighting" --sparse --lighting
```

仅需要透明度时，深度、阴影、VB2 和射线优先查询每级 mip 的无损调色板与 1、2、4 或 8 位索引。索引表按实际字节计入 `vt.tables`。预算连表和尾部都放不下时，仍走普通分页，检查 `packed_masks` 与 `masks` 是否相等。此次 1025×513 遮罩使用 175,360 B。换页期间逐像素比较接收面和首交深度，另跑关闭阴影的控制组来确认受测区确有遮挡。

主视面和次级光线同时争夺一组物理页。反馈先保留主视需要的页，空间不足时将尚未命中的次级请求合并到共同祖先。主视集合稳定后连续三次读回仍有竞争才继续提高请求层级。采样继续读取当前可用的最细 mip。统计中 `last_misses` 表示当前请求未命中数，`last_fine_misses` 表示原始足迹未命中数。两者不能混用。回到 A 时 Hybrid 遮罩的 Atlas 和 Sparse 分别还有 258 和 374 个原始细页未驻留，`ray_floor=5`。

M3 Ultra 上用 2.3 MiB 对照全驻留，A → B → A 每站 28 帧，两段各移动 7 帧。20 组实际请求在 3–11 帧内清零，主视 3–7 帧，稳态边缘梯度幅度比为 0.9999918–1.0000236，最大接缝 MAE 为 0.00000377。首交错面和遮罩漏光均为 0，最后 10 帧的额外闪烁为 0。另测带纹理发光面的 Hybrid 原始 HDR，六组共 432 帧。Noisy、DirectDiffuse、IndirectDiffuse 三项稳态平均绝对误差最大分别为 0.008627、0.006259 和 0.002393。控制光照误差仍需足够的物理页，实际请求清零本身不保证图像无误差。


### 光追几何页

```sh
python3 tests/render/frontier_ray_stream.py "$viewer" "$run/ray-stream"
```

`--geometry-cut stream` 支持 PathTracing 和 HybridRT。启动阶段等待根页和必需的代理结构。后续每批最多构建 256 个 BLAS，静态页在设备允许时根据实际查询值压缩。材质表引用光栅页池的相同字节地址和原绘制的材质。只有配套的实例表、材质表与 TLAS 全部就绪才能切换光栅、阴影和光追使用的页集。已提交帧继续持有对应页表及原生对象，最后一个读者完成才释放。独立 PT 只在两轮累积之间发布新版本。

`vg_blas_mb` 为驻留 BLAS 的单项 MiB 上限。默认 0 表示不设单独上限。支持在 `--sequence` 的每帧覆盖。低于必要成本时保留根页，报告 `stream.rt.pinned` 和 `pressure`，恢复预算后重新细化。此值不包含等待退休的旧对象、压缩源和构建临时区。单帧输出可能仍使用代理，应核对 `stream.ready`、`last_misses`、`pending` 和 `rt.pending` 并在固定视角等待收敛。

`MGIP_FRONTIER_STREAM_TRACE=1` 记录每帧活动页、展开的源 draw/页和每页构建次数。测试专用的 `MGIP_FRONTIER_FAIL_BLAS`、`MGIP_FRONTIER_FAIL_TLAS` 在首次细化中分别抛弃一次真实完工的候选结构，检验上一代画面与恢复。根页不足以初始化设备时直接报告失败。测试也核对运行期超订、回访、压缩收益、退休计数和连续相机移动下的多次采样。


### 光栅与光追对齐

```sh
python3 tests/render/frontier_ray_alignment.py "$viewer" "$run/align" --masked out/ddgi-check/frontier-masked.gltf
```

遮罩版 Sponza 以 257×145 回放 x=9、3、−3、9 四个机位，包含狮头暗墙、布帘与植被。每站比较末 8 帧的线性数据。页集和版本在同一输出内配对，跨进程按实际页号核对，不要求异步加载的中间帧数相同。除光栅与光追同时更换页表外，反射运动按原绘制记录索引上一帧的变换。新旧包围盒的投影决定速度失效范围，世界坐标范围用于缓存局部失效。几何换页本身不触发全局历史重启。流送 PT 首交与光栅共用各向异性材质采样器，独立发射射线和计算 UV 导数。

M3 Ultra 的 2 px LOD 下，三种主视属性 Albedo、Normal、Depth，三种光照 DirectDiffuse、IndirectSpecular、Noisy，以及 Visibility，VB2 对硬件在各站稳态帧均相同。PT 与 VB2 深度差超过 0.1 的像素从 205、279、152、205 降至 2、1、5、2。保留余差。太阳阴影图的两种光栅结果 MAE 最高为 0.000824。薄片测试同时检查镜中背向相机的光源和透过零厚度介质的蓝光。

对全量的差异仍有离群值。返回机位第 205 帧坐标 (173,2)，源场景和全部叶页的间接高光为 (483.75,372.5,194.625)，1 px 与 2 px 的流送页集均为 (0.00808,0.00666,0.00425)。同页集的硬件与 VB2 结果一致，主视深度、颜色和法线一致。单独关闭环境光不影响此峰值，单独关闭点光后降至 0。此项归于次级反射对近似几何的敏感性，保留原始 HDR、不抹去峰值。各站 8 帧均值图的最大 Noisy MAE 为 0.001400，逐帧最大为 0.009640。


## 骨骼与流送页的同步更新

`python3 tests/render/frontier_ray_motion.py <viewer> <新目录>` 会生成含两个关节、两组权重、多个 primitive、法线贴图和动态发光体的 glTF。用 `--build-geometry` 保存的场景元数据现在是 v22，支持旧的静态 v21 `.fscene`。要读取旧模型的骨骼需从 glTF 重新生成档案。以 `--geometry-cut stream` 回放同一场景内的绝对位姿。序列中的节点 ID 是加载后场景节点下标，`rotations` 使用 glTF 的 xyzw 顺序。

```json
[{"camera":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,6,1],
  "translations":[{"node":3,"xyz":[-1.83,0.3,1]}],
  "rotations":[{"node":4,"xyzw":[0,0,0.6,0.8]}],
  "deformations":[{"node":6,"stretch":[1.25,0.9,1]}]}]
```

宿主应用父子层级与逆绑定矩阵，按原始顶点求线性混合蒙皮和法线逆转置。应用可提交已采样的关节姿态。查看器不自动选择动画片段。通用求值网格沿用固定拓扑输入，每个节点限一个独立 primitive，骨骼网格可有多个 primitive。第一次变形只固定相关网格的精确叶页，其他网格仍按屏幕误差选择。CPU 在完整源顶点顺序生成切线，散布到重复的簇边界顶点。48 B 顶点的末段同时保存前一位置和压缩切线，兼容原来的无切线 Blender 标记。静止后更新一次前一位置，后续不再上传。

页的原地更新等待已有读者退出，渲染提交等待几何上传和 AS 更新的 GPU 信号。第一次从压缩静态 BLAS 切到可更新 BLAS 后只对变形页 refit，刚体只改实例。局部缓存失效覆盖姿态前后的包围盒。发光体发生变化时按新面积重算采样概率并清除旧照明。更新 CSM 所用的页和阴影内容版本，保留独立的 Android 单投影体路径。

在 M3 Ultra 上，常规与 API、GPU 验证层各测 864 帧加 258 帧连续切换。姿态与单独烘焙的原场景对比，6 个姿态三模式 Albedo MAE 为 0，法线最大 MAE 0.00000265。开启阴影期间至少 2,611 个像素和关阴影对照相差超过 0.025，硬件与 VB2 最大 MAE 0.000298。镜像水平位移与解析投影差小于 0.000786。PT 与 HybridRT 各有 72 次 TLAS 更新、6,192 次 BLAS refit、24 次并发 LOD 切换。S01、S02 在相同二进制上复跑通过。证据见 `out/frontier-goal/S03/ce074a1-{sun,sunlayers}` 和 `out/frontier-goal/{S01,S02}/ce074a1-posecheck`。

## 统一驻留预算

在几何 `--geometry-cut stream` 或纹理 `vt_stream=1` 会话内启用观测。以下参数单位都是 MiB，默认 0 表示没有附加上限。用序列中的 `vg_resident_mb` 改动运行中的预算。

| 参数 | 作用 |
| --- | --- |
| `vg_geometry_mb` | 限制单个几何缓冲区，按 48 B 向下对齐。低于根页或首次姿态的精确叶页下限时报错 |
| `vt_mb` | 规定创建时的物理纹理容量。保留直接纹理、页表和合并的尾页 |
| `vg_blas_mb` | 另设 BLAS 载荷上限，保留可用代理 |
| `vg_resident_mb` | 在固定开销和不可驱逐资源以外，按等额分配剩余空间。小于份额的池让出余额 |

- `residency` 统计当帧的逻辑载荷。几何按对齐后仍占用的段计，共享纹理按物理槽计，BLAS 按驻留对象计。纹理 `logical` 累加原图至 1×1 的各级字节，BLAS `logical` 只统计已查询过的未压缩大小。临时构建、压缩与旧版本重叠由 `transition` 加到 `charged`，`retiring_pages` 和 `building` 仅作明细，不重复相加。固定成本包括历史、信号、队列、反馈、上传、遍历、场景表、TLAS 和 scratch。以观察到的固定开销高水位预留后续帧。
- `memory.tracked` 按底层资源地址计实际分配，延迟释放直到最后读者退出。峰值按事件先后计算，不叠加各组独立峰值。Metal 使用资源分配大小和稀疏堆容量，D3D12 接入分配查询，后者待实机确认。`memory.device` 是另行采样的设备统计，包含其他分配，不能和 tracked 相加。逻辑预算收缩可释放整个 BLAS，几何和纹理创建时预留的池仍保留物理容量。要减少预留应同时限制两个物理池。
- 拒绝细分时保留完整父级，分组准入不拆散兄弟。正在构建和渲染的版本继续占用，收缩期允许 `draining`，低于必要成本时记录 `below_floor` 和字节缺口。首次姿态需要额外的固定空间时，在有限池内先退回可用代理，回收细节，再固定新网格，后续姿态复用。恢复全驻留图集时按原地址补齐缺页，避免归一化坐标舍入改变采样。

`python3 tests/render/frontier_joint_budget.py <viewer> <新目录> --sparse` 逐帧核对原生分配和页面、版本、上下限。M3 Ultra 两轮分别含 36 帧校准、75 帧变形和三次 240 帧收缩恢复。超订末 64 帧没有新增上传、构建或驱逐。Atlas 经 128、50.0314、0.25、128 MiB 后，活动槽为 186、33、3、186，几何为 126、98、45、126 页。几何池和纹理池单独限为 0.83、1.6 MiB 的一组，以及 Sparse 组，恢复时 Albedo 也逐像素相同。API 和 GPU 验证通过。测试中的 96 MiB 上限约束这个小场景的受跟踪资源峰值，设备总量另列在 `joint.json` 与每帧伴随文件。

## 联合压力下的页分配与可见性

几何池足以容纳整个归档时，每个页有固定的对齐地址。硬上限小于归档时，根页和固定的变形页先按实长分配。细节页按最大的对齐细节页大小划槽，换入前先预留完整槽位。逻辑计费包括这部分填充，尾部不足一个槽的字节不能用来接纳下一页。这个策略牺牲部分装填率，避免回访时总空闲量充足却没有连续地址。只有最后一个读取该页的提交完成后，槽位才能复用。检查 `pending_geometry` 可单独判断几何作业是否排空，`pending` 还包括同池的其他作业。

在 Metal 上，每次录制后排空该线程的自动释放池。改变内部尺寸前，等所有帧槽提交完成，再从自动驻留集合移除过期资源。仅凭尺寸已改或一个较早提交已完成，不能释放其他帧仍可能访问的对象。`FrontierResize` 日志中的 `wait_ms` 是切换期间 CPU 等待帧槽的时间，不能当作稳态 GPU 帧时间。

深度金字塔以内部渲染尺寸建图。Hi-Z 也按这个网格计算覆盖范围、边界余量和采样地址，LOD 误差仍按显示像素计。读取 `stream.culling` 时使用对应提交的帧槽和完成令牌。参考 PT 不执行此剔除。可见性回归同时检查输入数量等于当帧选中页数，以及可见、视锥外、被遮挡三类数量之和等于输入。

### 复跑

以下命令在仓库根目录使用新的输出目录。计时用 Release，不开验证层和其他 GPU 负载。运行后查看 `bins.json`、`ties.json`、`hiz.json`、`travel.json` 和 `report.json`。

```bash
viewer=build-frontier-arm64/MGIPViewer
mkdir -p out/frontier-goal/F02
run=$(mktemp -d "out/frontier-goal/F02/$(git rev-parse --short HEAD)-XXXXXX")
python3 tests/render/frontier_bins.py "$viewer" "$run/bins"
python3 tests/render/frontier_hiz.py "$viewer" "$run/hiz" --scene out/sponza/camera.gltf
python3 tests/render/frontier_phase2.py "$viewer" "$run/suite" --scene out/sponza/camera.gltf
MTL_DEBUG_LAYER=1 MTL_SHADER_VALIDATION=1 MTL_SHADER_VALIDATION_REPORT_TO_STDERR=1 \
  python3 tests/render/frontier_scene_joint.py "$viewer" "$run/travel-validation"
MGIP_FRONTIER_DENOISER=metalfx python3 tests/render/frontier_scene_performance.py \
  "$viewer" "$run/timing" --scene out/sponza/camera.gltf
```

在支持硬件稀疏纹理的 Metal 4 设备上，`frontier_phase2.py` 串行执行 15 组单项回归和连续回访。每次使用新目录，`suite.json` 保留每组命令、退出状态、用时和 Viewer 指纹。单项失败仍继续，最终返回非零。只复跑回访可用 `--only travel`，计时和验证层另跑。

`frontier_hiz.py` 在 960×540 输出的 50% 和 75% 内部分辨率下，逐像素对照开关 Hi-Z 时降噪前的深度、法线和底色。原场景 VB2、硬件光栅、全细节流送共 18 组。原先 480×270 的原场景有 484 个深度像素不同，720×405 时有 7,394 个。流送版分别有 449 和 6,782 个。修复后四项降为零，流送版两档仍分别剔除 60 和 58 页。原始失败和修复后数据见 `out/frontier-goal/F02/ce074a1-{bad-grid,stable-hiz}`。

`frontier_scene_joint.py` 对每档运行四轮往返，单次上传后连续记录 1,024 帧。每个停靠点都要核对几何覆盖、页表、纹理、光追结构、剔除、设备分配和画面。运动中与停稳后的误差分别报告。该用例使用 HybridRT 的 Albedo 通道检查几何与材质，完整光照、降噪、动态尺寸及开销另用 Sponza 的 Beauty 通道测量。
