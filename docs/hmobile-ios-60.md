# HMobileRenderer 在 iPhone 上的 60 分钟测试

## Mac 准备

使用 Xcode 26 或更新版本，安装 Metal Toolchain，选择 iOS 26 真机。沿用仓库的 Slang 和 CMake 依赖。准备一个只含场景与其依赖的独立目录。构建会将整个目录复制进 App 的 Scene 文件夹，保留 glTF 的相对路径。不要传仓库根目录或包含构建目录的路径。也可以使用单文件 GLB。

硬件 DDGI 还需要 Mac 主机上的 dxc、Metal Shader Converter 的 libmetalirconverter 和 metal_irconverter/metal_irconverter.h。CMake 找不到它们时会停止配置，避免跑到无光追的回退路径。

推荐在仓库根目录运行以下命令。脚本生成并打开 Xcode 项目，默认启用 Tile Deferred、MetalFX 和自适应分辨率。

```sh
bash platforms/ios/configure.sh /absolute/path/to/Sponza/Sponza.gltf
```

可选第二个参数为要运动的场景节点索引，默认 -1 表示只移动相机。例如传入 42 会沿局部 X 轴平移第 42 个节点。选择可见的非发光网格节点，避免移动场景根节点。动态测试要求至少 95% 的显示帧包含 TLAS refit。纯变换通过图形队列的环形暂存缓冲上传相邻实例区间，发光体和材质变更仍需等待旧帧读者完成。

同一 App 可以通过 Xcode Scheme 的 Arguments Passed On Launch 分别运行以下模式。每次只传一个，测试前导出上轮 CSV。

| 参数 | 重建方式 | 渲染比例 |
|---|---|---|
| 默认或 `--adaptive` | MetalFX Temporal | 0.75 / 0.67 / 0.60 / 0.55 |
| `--metalfx` | MetalFX Temporal | 固定 0.75 |
| `--taa` | 内部 TAA | 固定 0.75 |

Tile 专用构建仅支持 HMobile，使用硬件光栅和探针 GI。GBuffer 与光照在一个 Metal render encoder 内完成，三张 memoryless MRT 在光照后丢弃。第四张 RGBA16F 附件先存放反向深度的四个字节，随后由光照覆盖为 HDR。真实深度保留给速度、透明和 MetalFX。透明绘制需要其可见性计算，单独执行。自适应模式固定分配最大纹理，调整视口、裁剪区域、速度读取、抖动和 MetalFX 输入内容范围。深度预通道和部分计算工作仍按分配尺寸执行。

以下是普通延迟渲染对照组的独立配置。使用另一个构建目录，不覆盖上面的 Tile 工程。

```sh
cmake -S . -B build/ios60-reference -G Xcode \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=26.0 \
  -DDEMO_ENABLE_METAL4=ON -DDEMO_ENABLE_VULKAN=OFF -DUSE_SLANG=ON \
  -DHMOBILE_SCENE_DIR="/absolute/path/to/Sponza" \
  -DHMOBILE_SCENE="Sponza.gltf" -DHMOBILE_SCALE=0.75
open build/ios60-reference/Opticks.xcodeproj
```

选择 HMobileSoak，设置自己的 Development Team 和唯一 Bundle Identifier。将 Run 切至 Release，关闭 Metal API Validation、GPU Validation、Capture 和调试器。场景文件更新后 Clean Build Folder 再构建。未指定 HMOBILE_SCENE_DIR 时不创建 App，原有库构建不变。

## 跑分

1. 先短跑，确认画面、材质、运动、阴影和 GI 正常。默认相机绕场景包围盒中心转动，约每分钟一圈，太阳方向固定。指定运动节点时太阳同步旋转。室内封闭模型应先根据场景调整 HMobileSoak.cpp 的 eye 和 center，避免只看到外墙。短跑数据不能通过一小时验收。
2. 冷却后在约 25°C、固定亮度、断开充电器和外部散热的条件下重新启动。记录机型、OS、亮度、场景版本和比例。每次成功初始化会覆盖 Documents/hmobile.csv。应用保持屏幕常亮，后台切换会终止本轮。不要锁屏。
3. 从首帧实际显示开始连续计时 3600 秒。完成后停止提交并保留最后一帧，恢复自动锁屏。发生 Critical、硬件 DDGI 被禁用或呈现时间异常时提前失败。使用 Xcode 的 Devices and Simulators 下载 App Container，取出 AppData/Documents/hmobile.csv。
4. 在仓库根目录运行以下命令。返回码 0 表示数值检查通过，1 表示未达标，2 表示数据无效。

```sh
python3 tools/hmobile_report.py /path/to/hmobile.csv
```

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
