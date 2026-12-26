# HMobileRenderer 在 iPhone 和 iPad 上的 60 分钟测试

当前 Bistro 固定 720p → 1080p 的迭代顺序、画质对照和严格验收见 [HMobile 高画质稳定 60 FPS 长任务](hmobile-60-task.md)。

## Mac 准备

使用 Xcode 26 或更新版本，安装 Metal Toolchain，选择 iOS 26 真机。沿用仓库的 Slang 和 CMake 依赖。准备一个只含场景与其依赖的独立目录。构建会将整个目录复制进 App 的 Scene 文件夹，保留 glTF 的相对路径。不要传仓库根目录或包含构建目录的路径。也可以使用单文件 GLB。

硬件 DDGI 还需要 Mac 主机上的 dxc、Metal Shader Converter 的 libmetalirconverter 和 metal_irconverter/metal_irconverter.h。CMake 找不到它们时会停止配置，避免跑到无光追的回退路径。

推荐在仓库根目录运行以下命令。脚本生成并打开 Xcode 项目，默认启用 Tile Deferred 和 MetalFX。基线固定以 1440×810 渲染，重建至 1920×1080，随后按比例适配屏幕。CSV 的 display 尺寸表示 Metal 输出尺寸。固定分辨率时探针预算仍可随温度和负载调整。

```sh
assets="$PWD/../Opticks/resources"
if [ ! -d "$assets/scene/GLTF_Bistro_ML" ]; then
  assets="$PWD/../Opticks/OpticksAgent/resources"
fi
python3 tools/prepare_bistro_ml.py "$assets/scene/GLTF_Bistro_ML" build/BistroDance --mobile
python3 tools/android/bake_camera.py tools/android/BistroML.camera build/BistroDance/camera.bin
python3 tools/android/prepare_dance.py "$assets/animation/stormtrooper" build/BistroDance --ml
HMOBILE_ENVIRONMENT="$assets/texture/environment/lilienstein_4k.ktx2" bash platforms/ios/configure.sh "$PWD/build/BistroDance/bistro.gltf"
```

Bistro ML 512 使用 GLTF_Bistro_ML 的完整网格及移动端 ASTC 贴图，保留最长边不超过 512 的 mip 层级。准备脚本在构建目录修复异常法线和切线，源资产保持不变。相机从场景目录读取 camera.bin，120 秒循环。切换场景版本时清理旧 App 产物，独立记录成绩。

动画构建与 Android MobileRenderer 复用相同的 Bistro ML 开场轨迹、角色位置、SKN1 和 Ozz 0.14 播放器。首次配置要下载 Ozz，也可以在 CMake 配置时用 `-DFETCHCONTENT_SOURCE_DIR_OZZ=/path/to/ozz` 指定已有源码。每次先重新生成基础 glTF，再执行一次 prepare_dance.py。配置时检测到 `actor.skin` 就启用 GPU 蒙皮。静态对照请另用不含角色文件的目录并跳过 prepare_dance.py。

角色在开场约 8 秒内位于镜头前，随后相机沿场景轨迹离开。使用 `--actor-view --short` 可固定开场镜头观察循环舞蹈，结果单独写入 Documents/actor-view.csv。正常短测可使用 `--short --720p --balanced`。CSV 的 `skinned_actor` 记录是否提交骨骼姿态，不表示角色一直在视野内。动画和静态成绩分开统计。

iOS Bistro 默认按对象包围盒剔除，不生成 meshlet。用 `--meshlets` 可恢复细粒度剔除做对照，CSV 的 `meshlets` 列记录此选项。Apple Tile 路径中 SceneAsset 阴影绘制复用 MeshPool 的顶点和索引缓冲，间接绘制使用各网格的 firstIndex 和 vertexOffset，保留原始网格精度。

iOS 使用三个静态阴影级联和一个角色动态层。骨骼形变发生在顶点着色器中，静态光追加速结构不包含角色，避免用绑定姿势遮挡间接光。角色接收场景照明并投射动态光栅阴影。资源的 License.txt 和 Ozz 许可随包保留，发布前需核实角色资源授权。

configure.sh 的可选第二个参数为额外平移的场景节点索引，默认 -1 不额外平移节点。例如传入 42 会沿局部 X 轴平移第 42 个节点。选择可见的非发光网格节点，避免移动场景根节点。动态测试要求至少 95% 的显示帧包含 TLAS refit。纯变换通过图形队列的环形暂存缓冲上传相邻实例区间，发光体和材质变更仍需等待旧帧读者完成。

同一 App 可以通过 Xcode Scheme 的 Arguments Passed On Launch 分别运行以下模式。重建方式三选一，另可指定测试时长。默认短测 30 秒（`--short`），写入 Documents/short.csv。短测使用 `python3 tools/hmobile_report.py --short --fixed-1080p short.csv`。长测需显式传 `--soak`。

用 `--tile-profile --balanced --720p` 固定开场机位，角色继续播放。每 5 秒依次显示完整光照、基础色、局部光、太阳光、漫反射探针和完整光照。取回 Documents/tile-profile.csv 后运行 `python3 tools/hmobile_tile_profile.py tile-profile.csv`。脚本跳过各段头 0.5 秒和尾 0.2 秒，去重后报告中位数和 P95。每段均包含几何、材质和对应的全屏着色，不能相加，也不用于帧率验收。

`HMOBILE_APPLE_TILE=ON` 是 iOS 探针专用构建。光照片元直接索引常量缓冲中的 DDGI 级联原点、混合中心和滚动偏移，计算着色器仍使用自身的网格数据。Tile 光照保留材质 AO、CSM、聚簇局部光和双方向探针采样，编译时移除未运行的屏幕 AO、SSR、全分辨率 RTGI 和光追直接光分支。若要测试这些路径，请使用通用渲染构建。

Apple Tile 的聚光灯先做射程球与光簇包围盒测试，再用光簇外接球与外锥面做保守剔除，减少片元循环中的无效灯光。外半角达到 90° 或方向退化时只用射程球。用 `--lighting --balanced --720p` 对照 local 和 all-lights 检查漏光，前者使用光簇列表，后者遍历全部局部光源。两个画面经过时域重建，需结合 full 与 repeat 的差异判断。

短测默认在左上角显示黄色性能面板，点按可收起或展开。LIVE 显示最近约半秒的呈现帧率，结束后的 AVG 是全程平均帧率。各 Pass 耗时使用最近可用的性能快照，以毫秒为单位，缺少计时显示 `--`。MetalFX 行表示已经编码重建，像素结果可用下方的光照模式复核。

可选 `--720p` 固定内部渲染为 1280×720，输出仍为 1920×1080。对应的报告使用 `python3 tools/hmobile_report.py --short --720p short.csv`。不传此参数时基线仍为 1440×810。

短测可加 `--quality` 固定每帧最多更新 96 个探针，或加 `--balanced` 将上限固定到 32。两者保留多次反弹并关闭动态分辨率，默认仍按负载调节探针预算。固定模式用于对照，不随温度自动降档，达到临界温度仍会中止。CSV 的 `probe_budget` 是预算上限，`multi_bounce` 表示是否开启多次反弹。

CSV 的 `tile_gpu_ms` 和 `ddgi_gpu_ms` 分别记录每个有效性能快照中的 TileDeferred 和 FlaxDDGI GPU 耗时。缺失时写 0，报告仅对有效且序号不重复的样本计算均值、P99 和覆盖率。旧版 CSV 仍可使用。

面板复用渲染器已有的计时数据，用单个 UIKit 标签每秒刷新约两次，不增加 Metal Pass、同步等待或纹理读回。日志中的 HUD CPU 时间只统计取数、排版和更新标签的同步成本。用 `--short --no-hud` 对照相同路线的帧率和 GPU 时间，可检查包含系统合成在内的整体影响。该开关不控制系统 Metal HUD。

`--lighting` 固定轨迹第 10 秒的机位，分别记录完整、去局部直射、局部直射、太阳直射、逐灯局部直射和完整复测。仅隔离不透明表面的光照，天空和透明物体仍走原路径。Documents/lighting 下的 .rgba16f 为 MetalFX 历史输出，.bgra 为对应呈现纹理，均为 1920×1080。同步读回会影响耗时，不用于性能验收。

| 参数 | 重建方式 | 渲染比例 |
|---|---|---|
| `--adaptive` | MetalFX Temporal | 0.75 / 0.67 / 0.60 / 0.55 |
| 默认或 `--metalfx` | MetalFX Temporal | 固定 0.75 |
| `--taa` | 内部 TAA | 固定 0.75 |

Tile 专用构建仅支持 HMobile，使用硬件光栅和探针 GI。GBuffer 与光照在一个 Metal render encoder 内完成，三张 memoryless MRT 在光照后丢弃。第四张 RGBA16F 附件先存放反向深度的四个字节，随后由光照覆盖为 HDR。真实深度保留给速度、透明和 MetalFX。透明绘制需要其可见性计算，单独执行。自适应模式固定分配最大纹理，调整视口、裁剪区域、速度读取、抖动和 MetalFX 输入内容范围。深度预通道和部分计算工作仍按分配尺寸执行。

以下是普通延迟渲染对照组的独立配置。使用另一个构建目录，不覆盖上面的 Tile 工程。

```sh
cmake -S . -B build/ios60-reference -G Xcode \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=26.0 \
  -DDEMO_ENABLE_METAL4=ON -DDEMO_ENABLE_VULKAN=OFF -DUSE_SLANG=ON \
  -DHMOBILE_SCENE_DIR="/absolute/path/to/BistroML" \
  -DHMOBILE_SCENE="bistro.gltf" -DHMOBILE_SCALE=0.75
open build/ios60-reference/Opticks.xcodeproj
```

选择 HMobileSoak 构建目标（所有模式均生成 Opticks.app），设置自己的 Development Team 和唯一 Bundle Identifier。将 Run 切至 Release，关闭 Metal API Validation、GPU Validation、Capture 和调试器。场景文件更新后 Clean Build Folder 再构建。未指定 HMOBILE_SCENE_DIR 时不创建 App，原有库构建不变。

## 跑分

1. 先短跑，确认画面、材质、运动、阴影和 GI 正常。缺少 camera.bin 时相机绕场景包围盒中心转动，约每分钟一圈，太阳方向固定。指定运动节点时太阳同步旋转。室内封闭模型应先根据场景调整 HMobileSoak.cpp 的 eye 和 center，避免只看到外墙。短跑数据不能通过一小时验收。
2. 冷却后在约 25°C、固定亮度、断开充电器和外部散热的条件下重新启动。记录机型、OS、亮度、场景版本和比例。每次成功初始化会覆盖 Documents/hmobile.csv。应用保持屏幕常亮，后台切换会终止本轮。不要锁屏。
3. 从首帧实际显示开始连续计时 3600 秒。完成后停止提交并保留最后一帧，恢复自动锁屏。首帧后未显示的 drawable 计入 dropped_total，整轮判定失败，但继续采样用于诊断。发生 Critical、硬件 DDGI 被禁用、连续超过 120 帧未显示或时间戳倒退时提前停止。使用 Xcode 的 Devices and Simulators 下载 App Container，取出 AppData/Documents/hmobile.csv。
4. 在仓库根目录运行以下命令。返回码 0 表示数值检查通过，1 表示未达标，2 表示数据无效。

```sh
python3 tools/hmobile_report.py --fixed-1080p /path/to/hmobile.csv
```

对照组和自适应测试去掉 `--fixed-1080p`，结果单独记录。

使用 `--tile-split --balanced --720p --compact-scene` 分析几何和光照。每 5 秒循环 10 个半秒窗口，分别显示完整结果、基础色、仅不透明基础色、仅裁剪材质基础色、天空、局部光、太阳光、漫反射探针、关闭局部光的结果和完整结果。运行 `python3 tools/hmobile_tile_profile.py --split tile-split.csv` 汇总各窗口中间 0.3 秒。该模式保留间接绘制准备和光照阶段，省略部分几何会改变遮挡和天空覆盖率。GPU 频率变化也会影响结果。用正常移动路线对照实际收益。

Apple Tile 全屏光照使用四面体插值。按单元内三个坐标的大小选择 4 个角点，每个角点仍检查有效性、方向和距离可见性。漫反射和反射分别求值。此改动适用于两种几何档，未更改探针更新和其他平台的八角点插值。暗部和高反差遮挡处的结果可能不同，检查移动镜头时应留意漏光和明暗变化。

使用 `--tile-heavy --balanced --720p --compact-scene` 将 Bistro 轨迹锁在第 25 秒，保留动态角色和探针更新。取回 Documents/tile-heavy.csv，运行 `python3 tools/hmobile_tile_profile.py --heavy tile-heavy.csv`。顺序为完整光照、基础色、不透明基础色、裁剪基础色、天空、仅不透明物体完整光照、关闭探针查询、仅漫反射探针、关闭局部光、完整光照。关闭探针查询仍保留环境贴图，不能把差值解释成独立的 DDGI 更新耗时。不可与 `--actor-view` 合用，后者固定在开场位置。

用 `--hold-25 --short --balanced --720p --compact-scene` 连续 30 秒显示同一第 25 秒机位的完整光照，输出 `hold-25.csv`。和 `--actor-view` 的开场机位分别比较首尾 5 秒的中位数。固定相机时动画、探针更新和时序重建仍在运行。交替视图会改变整帧负载，不能用切换前后的绝对毫秒差精确拆分着色器指令耗时。

## Apple Tile 光照对照

普通的 Opticks 真机运行用 Metal 函数常量特化 `fragmentHdrMain`，在编译时去掉光照诊断分支。增加 `--diagnostic-lighting` 会在同一个包内切回带调试分支的版本。分项测试自动使用诊断版。使用 `--lighting` 比较时，完整画面和重复画面走正常管线，分项视图使用诊断管线。两种管线都在初始化时创建。

建议先用 `--hold-25 --short --balanced --720p --compact-scene` 对照固定机位，再去掉 `--hold-25` 对照移动轨迹。对比 GPU 回放使用相同设备、相同性能档和相同编码器。不要将编译器的静态指令数量变化当成每帧 GPU 时间的变化。

## 可见性对照

iOS Tile 默认用视锥剔除。没有遮挡剔除、AO 和 SSR 需求时，跳过 DepthPrepass 和 DepthPyramid，TileDeferred 清除并写入当前帧深度。附加 `--opaque-hiz` 可单独对照物体级 Hi-Z，预处理只绘制不透明物体。遮挡剔除会增加深度预处理成本。对比时同时查看 GPU span、DepthPrepass、DepthPyramid、Culling 和 TileDeferred。CSV 以 `opaque_hiz` 标记请求的模式，单帧遇到快速移动仍可能回退。跳过或没有采样的 Pass 填零，报告仅汇总有效样本。

## Bistro 内存对照

默认共享相同静态网格及其光追加速结构，保留节点变换和原始三角形。使用 `--balanced --720p --short` 测量 30 秒移动路线。增加 `--compact-scene` 时，静态网格改用可用的最简 LOD，动画角色保留原始几何。这个选项不能与 `--meshlets` 同用。近处轮廓可能变化。

若还需降低贴图占用，在上面的场景准备命令中为 `prepare_bistro_ml.py` 加上 `--mobile-max-size 256`，然后照常烘焙相机、添加动画并重新打包。该参数对整个包生效，默认值为 512。使用独立目录保存不同贴图档，以免混用。两档均直接保留原 ASTC mip 数据，256 档近景纹理会变软。

使用 `python3 tools/hmobile_report.py --short --720p short.csv` 查看进程占用。报告单列首次呈现 5 秒后的采样最大值和系统记录的进程历史峰值（含加载，截止最后一次采样）。前者用于比较运行阶段，无法证明启动或任意时刻都在 1 GiB 以内。Metal 分配量和进程占用有重叠，不能相加。内存对照不改变原有验收阈值。

## 指标

- 每行对应一次实际显示。present_s 来自 MTLDrawable.presentedTime。通过 presentAfterMinimumDuration 请求 60 Hz 节奏。未使用插帧。以相邻显示时间差计算 FPS，1% Low 为最慢 1% 帧间隔均值的倒数。
- GPU span 是同一已完成提交中首个至最后一个有效 Pass 时间戳的跨度，可能滞后当前行若干帧。profile_serial 用于去重。无样本填零。它不含最后的呈现，不能代替 Instruments 对整帧的测量。record_ms 包含 record 内等待。
- 每秒采样一次 thermal 和进程 physical footprint。状态 0/1/2/3 对应 Nominal、Fair、Serious、Critical。tier 是独立的预算档。内存趋势、场景画质和实际 Probe 命中仍需人工复核。
- 验收要求时长至少 3600 秒，全程和最后 10 分钟平均至少 59.5 FPS，1% Low 至少 58，超过 1/30 秒的间隔占比低于 0.01%，GPU span P99 不超过 16 ms 且样本覆盖率至少 99%，峰值不超过 2048 MiB，无 Critical，内部宽高各至少为显示尺寸的 55%（允许 1 像素舍入）。
- 报告要求硬件 DDGI 调度覆盖率至少 99%，MetalFX 写入与所选模式一致，TLAS 只构建一次。静态测试要求无 refit。编码统计不能证明实际命中、反弹或图像质量，需检查实机画面。
- 对照组可用 `--taa` 或 `--metalfx`。自适应模式仅供 Tile 专用构建使用。各组统一亮度、运动路径和机身初温。需要额外覆盖动态角色、材质、灯光和实机游戏镜头时，应独立运行对应场景。

## 渲染器接入

创建 HMobile 时只保留 history 屏幕资源。将 HMobileSettings.sustainedTier 设为 HMobilePerformance::tier()，每秒调用一次 sample(thermal, fps, gpuSpanMs)。常规调用不传该字段时保留原有配置。显式 common.renderScale、taa 和 bloom 优先。DDGI 配置和其他 Hybrid 设置一样会保留，退出测试请重建会话或恢复原配置。

四档每帧更新上限为 96、72、48、24，沿用 64 rays/probe 和原级联布局。后两档关闭多次反弹，切换会重置探针历史。多次反弹开启时现有 FlaxDDGIPass 将历史权重限制到 0.2。连续三次 FPS 低于 58.5 或 GPU 跨度高于 13 ms 时降低一档，热状态升高可立即限档。连续 30 次达到 59.5 FPS 且 GPU 低于 11 ms 才恢复一档。缺少 GPU 数据时控制器仍使用呈现帧率，报告会检查数据覆盖率。
