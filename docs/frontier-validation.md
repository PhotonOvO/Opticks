# Frontier 实机验收与复现

[清单与证据索引](frontier-goal.md) · [统一光照](frontier-capabilities.md) · [场景虚拟化](frontier-streaming.md) · [Metal 构建](frontier-metal.md) · [Windows 与 Bistro](frontier-vb2.md)

## 证据边界

| 编号 | 必需记录 | 不能据此认定通过的情况 |
| --- | --- | --- |
| X01 | Windows 上基线与候选的真实 D3D12 构建、CTest、默认画面、调度、联合用例及版本差异检查 | 只生成了 DXIL、EXE、DLL 或 Blender 插件 |
| X02 | 两端各两轮原始采集和同端重复报告，再配对比较 REBLUR。另列原生 MetalFX 与反馈历史 | 仅比较两种 Mac 滤波器、参数不匹配或使用旧采集 |
| X03 | Windows Bistro West 一小时、两端联合压力测试、Mac 运动和真实呈现。保存最慢帧、缺失数据、验证层、超时及内存记录 | 短跑、离屏吞吐代替窗口、重复帧计入插帧或只看平均 FPS |
| X04 | 在新目录重建，按下列命令复跑，核对 F01、F02、X01–X03 的通过证据 | 依赖个人脚本或缺少任一前置项 |

每轮使用新目录。保留原始日志、读回文件、资源与代码哈希、测试清单、设备、驱动和工具链。独立的参考 PT 不经过 REBLUR 或 MetalFX。测时关闭验证层和其他 GPU 测试，记录实际设备、系统版本和显示模式。阈值见各脚本及[总清单](frontier-goal.md#如何判定通过)。

### 核对清单与证据路径

在仓库根目录运行第一条命令检查 45 个任务的编号、进度、联合验收依赖、证据格式与文档链接。第二条命令需要保留各次测试产物的本地目录，展开证据中的路径并检查文件或目录非空。两条命令都执行错误输入测试。索引保留失败对照与部分验证，不能证明数值合格，也不会自动修改复选框。

```bash
python3 tests/render/frontier_evidence.py
python3 tests/render/frontier_evidence.py --artifacts out/frontier-goal \
  --output out/frontier-goal/X04/ce074a1-evidence/index.json
```

## X01 同源输入与 Windows 版本对照

从仓库根目录运行。`MGIP_ENVIRONMENT_PATH` 指向同一张 `lilienstein_4k.ktx2`。依赖 Python 3、NumPy、Pillow。输入需要 `out/ddgi-check` 中的 `camera0`、`camera3`、`wallcamera2`、`frontier-masked`，以及 `out/sponza/camera.gltf` 和各自的本地资源。可通过 `--views` 和 `--scene` 指定其他目录。

```bash
python3 tests/render/frontier_platform.py pack out/frontier-inputs.zip
```

### 从原始 Sponza 导出重建相机

只有原始导出时，可用以下步骤替代上面的打包命令。保留原始 `sponza.bin` 和 `textures/` 的相对位置。`prepare` 将原始文件读入，生成带相机和五盏灯的测试场景，另存四个预览视角，包含两种叶片材质启用 MASK 的变体。输出目录必须是新目录。该步骤只针对 A01 所用的 glTF，其他输入继续用显式的 `--views` 与 `--scene`。

```bash
p=tests/render/frontier_platform.py
python3 "$p" prepare out/sponza/sponza.gltf out/frontier-scenes
python3 "$p" pack out/frontier-inputs.zip \
  --views out/frontier-scenes --scene out/frontier-scenes/camera.gltf
```

| 固定输入 | SHA-256 |
| --- | --- |
| 原始 `sponza.gltf` | `c2f310e5e99e7d6a68f37a963dd43f3212adb602eb8edf767aa818da383653c0` |
| 原始 `sponza.bin` | `fdd2bada1ff2ff2eb082f7f2ef0b42a03e3e6357875cba1d64fc1e0b7a6f265b` |
| 五份 glTF、BIN 及 48 张贴图的排序哈希清单 | `ac994bccb10f6df36b27436af9462be106248383412845d83dfe2961198bbd4c` |
| `lilienstein_4k.ktx2` | `bce9cfb4b040ca116eb1ce75754919b5a8fd749122a1a6c6a630b846fb76e569` |

重建时先核对 54 个文件的清单，写入后逐个回读。环境图在打包时单独读取。用相同源码和环境图分别打包历史输入与重建输入，两个 ZIP 的内容逐字节一致。不能将这些散列当作新一版源码包的散列。

### Windows 原生采集

包中有 `baseline`、`candidate`、`assets` 和 `manifest.json`。基线固定为 `ce074a14bf5901139feb7e2a01dd39a719e07860`。包含未提交代码和测试，不要提交包、场景或采集文件。在获授权的两台设备解压同一份包。配对前核对 ZIP 和清单哈希。下文除特别说明均在解压根目录操作。

Windows 在 x64 开发者终端使用 [Windows 构建环境](renderer.md#windows-x64)、Ninja、Vulkan SDK、DXC、Slang 和 NRD 4.18.0。`MGIP_NRD_ROOT` 指向带 DXIL 的官方 SDK。保留两个构建目录以及 `system.json`、`gpu.log`、命令和逐项输出。

```powershell
$run = "D:/runs/frontier-01"
python collect.py check
python collect.py negative-tests
python collect.py capture $run --nrd $env:MGIP_NRD_ROOT --addons
$exe = "$run/candidate/build/MGIPViewer.exe"
$env:MGIP_ENVIRONMENT_PATH = (Resolve-Path assets/lilienstein_4k.ktx2).Path
python candidate/tests/render/frontier_timeline.py $exe "$run/timeline" --test trace
```

`timeline/trace.json` 必须记录图形队列的共享时钟和其他实际使用队列的逐帧校准值。`frontier_timeline.py` 用整数复算每个时间戳和区间并集。计时不可用的设备保留原始日志及失败记录，单独说明受影响区间。其他画质和吞吐测试继续运行。

核对 `baseline` 和 `candidate` 各自的 CTest、实际后端、降噪器、相机、采样、路径计数、`views`、`scheduling` 和 `capabilities`。检查 `revisions/versions.json`、差异图和所有回归项。`--addons` 另外构建两版插件，逐字节核对两版插件各自的原生库、Python 入口、环境纹理、NRD 库、许可证和着色器包，再用候选版的读取器核对每个入口及特化变体。若共享代码、着色器、构建开关、测试或资源变更，重新打包和采集。不要对个人机器已有的临时构建做跨版本推断。

版本对照还会写入 `revisions/systems/systems.json`。检查 28 个能力输出和 8 个调度输出的相机矩阵、材质输入、执行路径、采样参数及实际后端。其中 34 组使用同一内部尺寸，逐对保存 HDR 和显示图差异。Beauty 和 Noisy 沿用原始通道异常变黑占比 0.002 的上限。动态分辨率和帧预算的尺寸决策由本次运行的时序决定，只单列数据。脚本同时用实测记录构造 9 个错误输入，防止把未收敛的 PT、诊断用的中心采样、错误的滤波器或改变的预算当作配对结果。PT Albedo 是首交属性，不累积 Beauty 样本。需要重新对比已有的输出时执行下列命令。

```powershell
python candidate/tests/render/frontier_baseline.py "$run/candidate/capabilities" --reference "$run/baseline/capabilities" --backend d3d12 --systems "$run/recheck-systems" --scheduling "$run/baseline/scheduling" "$run/candidate/scheduling"
```

`--addons` 还会输出两版 `interfaces.json`，按源码名、阶段、入口和特化选项比对，报告保存在 `revisions/interfaces.json`。脚本同时检查逻辑绑定、实际使用的寄存器区间、线程组大小和光追材质字段。材质数组元素的步幅由基线的 96 B 增至 144 B，新增 `optical`、`sigma`、`layerTextures` 的偏移依次为 96、112、128 B。HybridRT 和独立 PT 的两种反射都须符合主机布局。以下命令可在 Windows 上重新核对导出的文件。

```powershell
python collect.py interfaces "$run/baseline/interfaces.json" "$run/candidate/interfaces.json" "$run/revisions/recheck.json"
```

### Mac 上的 Windows 构建预检

这一步可独立发现 C++、SDK 接口、链接和插件打包错误。它使用 D3D12 单后端和 LLVM-MinGW，保留上面的 MSVC 实机流程。使用已配置的 `MGIP_METAL_NRD=ON`、`BUILD_TESTING=ON`、`DEMO_ENABLE_VULKAN=OFF` 的 Arm64 Release 构建及其源码依赖。指定解压后的 LLVM-MinGW UCRT 根目录，`dxc` 和 `libdxcompiler.dylib` 必须能被主机工具找到。以下在源码仓库根目录执行。

```bash
python3 tests/render/frontier_cross_build.py build-frontier-arm64 "$LLVM_MINGW_ROOT" out/win64-preflight
```

可传 `--agility /path/to/microsoft.direct3d.d3d12.1.619.6.nupkg` 复用本地 SDK 包。工具用单独的 NRD 副本构建 Win64 DLL，保留嵌入的 DXIL。使用 Windows 构建生成的 SPIR-V 和 HLSL，通过 Mac 主机工具执行相同的打包与反射代码，验证归档、原生插件和 ZIP 字节一致，检查导出、依赖及 Agility DLL。`preflight.json` 的 `native_windows_executed` 始终为 `false`。交叉构建中的 Viewer 使用构建机编译器路径，不作为 Windows 采集程序。

本轮预检的记录位于 `out/frontier-goal/X01/ce074a1-preflight/preflight.json`。LLVM-MinGW UCRT x64 Release 和 Agility SDK 1.619.6 生成了 Viewer、原生插件、着色器打包程序、NRD.dll 和 11 个测试程序。主机校验器读取真实 CBOR，核对 64 个入口和 80 个含反射信息的 DXIL 变体。重新校验可在预检命令末尾加 `--verify-only`。在先前归档副本上，格式错误、截断、尾部垃圾、不完整清单和错误的 SPIR-V 均被拒绝。仍缺 Windows 驱动、两次原生 CTest 与 D3D12 采集。

## X04 独立 Mac 构建与最小回归

使用 Apple Silicon 原生 Shell、带 Metal 工具链的 Xcode、Slang、DXC、Metal Shader Converter、Ninja 和 CMake。先解压输入包，确保当前目录下有 `candidate/CMakeLists.txt`。可按项目文档显式配置本地依赖路径。清除个人脚本搜索路径，检查解包前后代码和资源未被修改。

```bash
set -euo pipefail
unset PYTHONPATH
export MGIP_ENVIRONMENT_PATH="$PWD/assets/lilienstein_4k.ktx2"
export MGIP_STRICT_HDR=1
python3 collect.py check
python3 collect.py negative-tests
for nrd in OFF ON; do
  b=build-default
  extra=(frontier_dag_tests)
  if [[ $nrd == ON ]]; then b=build; extra+=(frontier_nrd_tests); fi
  cmake -S candidate -B "$b" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES=arm64 -DDEMO_ENABLE_METAL4=ON -DDEMO_ENABLE_VULKAN=OFF \
    -DBUILD_TESTING=ON -DDEMO_ENABLE_TRACY=OFF -DMGIP_METAL_NRD="$nrd" \
    -DMGIP_BLENDER_ENVIRONMENT="$MGIP_ENVIRONMENT_PATH"
  cmake --build "$b" --target MGIPViewer MGIPBlenderAddon \
    metal4_tvb2_tests metal4_readback_tests runtime_gltf_source_tests runtime_scene_update_tests \
    renderer_selection_tests pass_execution_tests frame_history_tests rt_framework_contract_tests \
    frontier_shader_archive_tests frontier_budget_tests frontier_residency_tests "${extra[@]}"
  ctest --test-dir "$b" --no-tests=error --output-on-failure
done
export MGIP_FRONTIER_DENOISER=metalfx
for t in replay joint scene_joint; do
  python3 "candidate/tests/render/frontier_$t.py" build-default/MGIPViewer "default-$t"
done
MGIP_FRONTIER_DENOISER=reblur python3 candidate/tests/render/frontier_joint.py build/MGIPViewer nrd-joint
python3 collect.py check
```

默认 Metal 构建独立使用 `MTL4FXTemporalDenoisedScaler`。`MGIP_METAL_NRD=ON` 增加可选 REBLUR。`frontier_replay.py` 生成诊断场景，检查独立 PT、首交属性、回访和拒绝行为。`frontier_joint.py` 逐项检查真实工作量。`frontier_scene_joint.py` 在全驻留与受限驻留下各连续运行 1,024 帧。详细测试见[流送回归](frontier-streaming.md#复跑)。

## X02 固定输入与配对

两台机器各采两轮。Windows 使用 X01 输出的候选程序，Mac 使用上面的双滤波构建。每个目录只写一次。构建脚本会检查 CMake 源目录、Release 配置、启用的后端和源码清单，重新构建 `MGIPViewer`，记录构建日志和程序摘要。全部用例完成且再次核对输入之后才生成 `capture.json`。只留下 `progress.json` 的目录无效。

```powershell
$script = "candidate/tests/render/frontier_parity.py"
$exe = "$run/candidate/build/MGIPViewer.exe"
python $script negative-tests
python $script capture $exe assets "$run/dx1" --backend d3d12
python $script capture $exe assets "$run/dx2" --backend d3d12
```

```bash
p=candidate/tests/render/frontier_parity.py
python3 "$p" negative-tests
for i in 1 2; do
  python3 "$p" capture build/MGIPViewer assets "metal$i" --backend metal
  python3 "$p" capture build/MGIPViewer assets "fx$i" --backend metal --native
done
python3 "$p" compare metal1 metal2 metal-repeat --mode repeat
python3 "$p" compare fx1 fx2 fx-repeat --mode repeat
python3 "$p" compare metal1 fx1 filter-delta --mode filters
```

保留 `dx1` 和 `dx2` 的完整目录。将二者放到上述 Mac 解压目录后运行下面一条命令。传入顺序固定，左侧为 Windows，右侧为 Mac。脚本重新检查每份原始文件和同端重复测量。

```bash
python3 "$p" compare dx1 metal1 dx-metal --mode cross --repeat dx2 metal2
```

| 对照 | 覆盖和判断 |
| --- | --- |
| 105 组配对输入 | 四个视角，硬件光栅、异步与串行 VB2，阴影、Bloom、最终颜色，64 spp PT、10 个首交通道，HybridRT 可见性、运动、反射运动、直接和间接漫反射与镜面分量、降噪前后颜色 |
| 时序与采样 | 镜面场景连续 17 帧，比较像素与相邻帧变化。窗口场景和粗糙对照各用 8 个相同种子，在两端分别估计独立 PT、原始照明的方差及配对均值差的 95% 区间。粗糙度 0.60 拒绝缓存，0.85 必须实际写入并命中 |
| 13 组 MetalFX | 原生滤波与 Metal REBLUR 同输入单列，生成差异图和数值。`filters` 模式不能产生跨后端通过标记 |
| 固定内部尺寸 | 960×540 输出，分别固定 50%、75%、100%，核对实际内部尺寸。另测 156 帧动态控制器的反馈、压力和超支，按帧比较控制器记录，不混合不同内部尺寸的像素 |
| 原始误差 | 法线和首交属性 MAE ≤ 0.003，运动 ≤ 0.001，深度与线性辐射 ≤ 0.01，显示值 ≤ 0.03，串行对照 ≤ 0.0001，异常变黑占比 ≤ 0.002，时序变化 MAE ≤ 0.02，矩阵绝对容差 10⁻⁶ |

先核对 `protocol.json`、`build.json`、`device.json` 和日志中的真实路径，再读 `comparison.json` 的 `controls`、`images`、`aggregates`、`feedback` 和 `issues`。检查固定阈值与同端噪声，查看误差峰值、关键局部和高亮。只有 `cross` 模式可以产生 `cross_backend_passed=true`。即使同端重复无差异，也需审查跨后端配对结果。

### 等深覆盖、法线和暗部复测

从仓库根目录运行，指向带 NRD 的 Release 程序。A01 的路径取原始能力测试目录，必须包含相同输入和重建设置。若基线在另一台机器上，复制相应的 `reblur-systems` 目录，并保留全部 PFM、PNG 和 JSON 文件。

```bash
viewer=build-frontier-arm64/MGIPViewer
a01=out/frontier-goal/A01/ce074a1-OxFs2K
mkdir -p out/frontier-goal/X02
run=$(mktemp -d out/frontier-goal/X02/coverage-XXXXXX)
python3 tests/render/frontier_bins.py "$viewer" "$run/order" --diagnostic
python3 tests/render/frontier_normals.py "$viewer" "$run/frames"
python3 tests/render/frontier_dark_regions.py "$viewer" "$run/regions" \
  --reference "$a01/reblur-systems" --scene out/sponza/camera.gltf
python3 tests/render/frontier_coverage.py "$run/regions" --scene out/sponza/camera.gltf
python3 tests/render/frontier_dark_confirmation.py "$viewer" "$run/confirmation" \
  --discovery "$run/regions" --scene out/sponza/camera.gltf
```

- `diagnostic.json` 核对 530 次等深绘制、覆盖在前方的透明面和带镂空的面。VB2 与硬件各运行两种剔除设置，逐像素比较 8 组连续 12 帧。开启统计时硬件 GBuffer 应报告 `coverage=hardware attributes=mdi`。不要设置仅供排查旧路径的 `MGIP_FRONTIER_LEGACY_MDI`。
- `orientation.json` 比较同一组正反面板的两份输入，第二份把顶点法线取反。两份的索引、UV 与切线相同。使用非均匀缩放、镜像实例和法线贴图。逐条检查 PT、两种硬件光栅、普通与分组 VB2，以及 DiagnosticRaster 的 VB2。每条路径的两份输出须逐值相同。线性法线另与解析值比较，沿用 B01 的 0.012 上限。
- `edges/roughness.json` 用一个绘制命令提交两个有公共边的三角形。顶点法线不同，两面粗糙度均为 0.2。检查光栅、分组与参考 PT，要求每个像素误差不超过 0.005，诊断显示图逐值一致。另加交错的法线纹理，要求光栅过滤后的峰值大于 0.3，逐像素对硬件的误差仍不超过 0.005。PT 输出未做几何抗锯齿的材质值。
- `regions.json` 在 A01 与候选的默认种子下选出变暗位置，再用 8 个独立种子比较内联、波前与独立 PT64。每个种子另测固定在像素中心的 PT64。该诊断使用 `MGIP_REF_TERMS=16`，仍消耗两个主光线随机数。正式版本和跨端配对会拒绝这种参考图。线性与显示图均保留原始变黑判据、整图分母、最大连通块、置信区间和逐种子记录。
- `frames/coverage/cutouts.json` 检查横向和纵向的 16 条镂空条纹。长轴与短轴的纹理足迹不同。测试在每个方向分别选取 2,032 个实心和 2,032 个空洞像素。对照 PT、HybridRT 三条路径的首交深度和 DiagnosticRaster 三条路径的底色。两个选区不允许漏绘或误绘，全部像素的前后景分类必须与硬件光栅一致。
- `first-hits.json` 记录两组 PT 对照中任一组发现的异常像素，含首交材质、可见性、直接光与间接光分量。`coverage.json` 在整幅图上查找法线方向相反的首交点，按原始 glTF 在 CPU 上分别复算连续坐标和 1/256 像素网格的覆盖。只有命中不同三角形且两边深度都在各自半精度深度的一个 ULP 内时，才能归因于覆盖。该复算限定于 A01 的不透明、双面 Sponza 场景。任何归因均不从原始比较中扣除像素。

分组材质的第二轮计算原先直接读取相邻像素的法线。C15 仅当两个像素属于同一条绘制指令的同一三角形时才复用法线。跨边界时在当前三角形上外推伙伴像素的法线，保留纹理梯度。未分组的全屏解析在两种 API 上采用同一规则。`coverage.json` 还比较 Sponza 的硬件和分组 VB2 粗糙度，按完整图像计算 MAE，上限 0.005，另列最大值、P99 和差值大于 0.1 的像素数。

`confirmation.json` 独立复核这批暗点。脚本校验程序、输入和相机，从原始路径输出重新生成选区，随后换用 8 个没有参与选点的种子。抖动 PT 和中心诊断各 512 spp。HybridRT 的三个对照依次为原配置、每个分量固定 8 条射线、固定 8 条射线并停用路径复用及引导。最后一组保持直接光配置。用实际射线直方图检查采样量，按整图和原选区分别报告暗点与重现数。均值差的 95% 区间使用 8 组配对估计，同一帧中的像素不算独立试验。每个选点另存逐种子最大通道、RGB 均值和出现高亮的次数。结果用于分析参考噪声及采样差异，不能覆盖旧版原始变暗比例。

### Mac 滤波器与阴影边界

在解压目录对 `wallcamera2` 使用相同的曝光、采样设置和 8 个种子。对每个种子和分辨率分别跑 128 spp 的独立 PT，并采集两种滤波器的 Beauty 与 Noisy。HybridRT 每个分量各 2 样本，3 次弹射，连续 8 帧。脚本要求两个 Noisy 读回逐值相同，并保存每组与 PT 的整图差异热图。

```bash
python3 candidate/tests/render/frontier_filter_edge.py build/MGIPViewer edge --scene assets/wallcamera2.gltf
```

在 320×180 图上，取地面 `y=[146,166)`，亮区 `x=[185,193)`，暗区 `x=[145,153)`。960×540 图的坐标乘 3。对线性 RGB 全部通道取平均，亮区减暗区为亮暗差。下表为 C11 的 8 组均值，比值按均值相除，区间为各次相对 PT 的配对差值的 95% Student t 区间。

| 分辨率 | 输出 | 亮暗差 | 占 PT 的比例 | 与 PT 的差值区间 | 整图线性 MAE |
| --- | --- | ---: | ---: | --- | ---: |
| 320×180 | PT | 0.32970 | 100% | — | — |
| 320×180 | Noisy | 0.32035 | 97.2% | [−0.01815, −0.00056] | 0.01264 |
| 320×180 | REBLUR | 0.17655 | 53.5% | [−0.16137, −0.14494] | 0.01516 |
| 320×180 | MetalFX | 0.31800 | 96.5% | [−0.02034, −0.00307] | 0.00491 |
| 960×540 | PT | 0.33121 | 100% | — | — |
| 960×540 | Noisy | 0.34584 | 104.4% | [−0.02468, 0.05394] | 0.01125 |
| 960×540 | REBLUR | 0.29759 | 89.8% | [−0.03762, −0.02963] | 0.00853 |
| 960×540 | MetalFX | 0.31988 | 96.6% | [−0.01526, −0.00740] | 0.00377 |

REBLUR 在低分辨率下把这处阴影过渡抹宽，MetalFX 更接近参考。该测量针对指定相机与地面位置，完整数据保存在 `out/frontier-goal/X02/ce074a1-c11-edge`。两端对照依然只在相同通道及滤波器之间执行，不能用这些同机数字替代 Windows 的配对误差。

## X03 长测与真实呈现

Windows [West 原场景](frontier-vb2.md#single-acceptance-run) 使用 Bistro ML、West 相机、黑色环境、相同的 1,024 像素纹理代理及 256 样本 Cycles 参考。原场景的质量门槛不变。使用 `--scale 0.8 --seconds 3600`，检查 `west_hour`、`min_block_fps` 和 `blocks_below_60`。需实际渲染 768×432 到 960×540，至少一小时，每个 120 帧区间均达到 60 FPS。新的联合配置同样要在 Windows 连续测一小时。

```powershell
$env:MGIP_ENVIRONMENT_PATH = (Resolve-Path assets/lilienstein_4k.ktx2).Path
python candidate/tools/blender/frontier_accept.py $exe D:/fixtures/west --output "$run/west" --scale 0.8 --seconds 3600
python candidate/tests/render/frontier_soak.py $exe "$run/joint-hour" --scene assets/camera.gltf
```

在 Mac 解压目录分别执行。`WEST` 指向按 West 流程生成的固定目录，含 `west.gltf`、几何、贴图和 `cycles.exr`。仅 West 脚本另需 OpenEXR。`--mac-views` 不启动 Windows 长测。Mac 的窗口测试需要可用的图形会话，`pixels` 还需要系统允许读取测试窗口。请勿并行执行时间测试。窗口测试使用 `--native-present` 创建可见窗口。最小化、切换桌面或完全遮挡会使显示回调缺失或返回零。可在 `render.log` 查找 `[FrontierVisibility]` 的状态变化。需要后台运行时使用带 `--output` 的离屏测试或 `frontier_soak.py`，不能据此推断实际刷新率。

```bash
v=build/MGIPViewer
t=candidate/tests/render
for filter in metalfx reblur; do
  python3 candidate/tools/blender/frontier_accept.py "$v" "$WEST" \
    --mac-views "$filter" --output "west-$filter"
done
python3 "$t/frontier_blender.py" build/MGIPNative.dylib blender --programs
python3 "$t/frontier_blender.py" build/MGIPNative.dylib blender-validation --validation --programs
python3 "$t/frontier_present.py" "$v" motion
MTL_DEBUG_LAYER=1 MTL_SHADER_VALIDATION=1 MTL_SHADER_VALIDATION_REPORT_TO_STDERR=1 \
  python3 "$t/frontier_present.py" "$v" motion-validation
python3 "$t/frontier_present.py" "$v" startup --test startup
python3 "$t/frontier_present.py" "$v" pairs --test pairs
MTL_DEBUG_LAYER=1 MTL_SHADER_VALIDATION=1 MTL_SHADER_VALIDATION_REPORT_TO_STDERR=1 \
  python3 "$t/frontier_present.py" "$v" pairs-validation --test pairs
python3 "$t/frontier_present.py" "$v" pixels --test pixels --scene assets/camera.gltf
python3 "$t/frontier_present.py" "$v" timing --test timing --scene assets/camera.gltf
python3 "$t/frontier_soak.py" "$v" pilot --seconds 16 --negative-tests --scene assets/camera.gltf
python3 "$t/frontier_soak.py" "$v" joint-hour --scene assets/camera.gltf
```

- `motion` 校验形变、反射、切镜和每个 drawable 的身份及回调顺序。`startup` 交替启动原帧与插帧窗口 16 次，每次 24 帧。超时后补到的回调仍判失败。显示时间为零的帧单列为丢弃。
- `pairs` 在呈现前回读两张 BGRA8 纹理，跟踪 42 个源帧中移动红色标记的质心。初始帧和切镜帧要求两张图逐字节相等。其余 40 对中至少 90% 的插帧位置须落在相邻源位置的 30% 到 70% 之间，全部不得外推，仅允许在每次重置后的前两帧内重复源图。`pair-results.json` 给出逐帧数据。读回会等待 GPU，不使用这次的耗时评估性能。
- `pixels` 检查合成器截图。`timing` 单独采集真实显示回调，禁用回读和验证层。原帧与插帧各测三轮，每轮预热 120 帧、测量 600 个源帧。`rendered_fps` 只计真实显示的源帧，`unique_fps` 加上额外显示的插值帧，去除重置复制、每次重置后两帧内的插值输出和重合时刻。另报间隔分布和最差帧。插帧模式要求至少 90% 的额外刷新和有效配对，插值位置中位数在 30% 到 70% 之间。两种模式均要求至少 95% 的源帧实际显示。
- `frontier_soak.py` 使用单次连续提交，离屏、无插帧，预热 120 帧后按 120 帧分组。核对每次提交、实际引导和复用、驻留、最终剔除、内存峰值及每组吞吐。前后各五分之一分组的中位数漂移上限分别为设备 16 MiB、进程 64 MiB。Metal 另查 2 GiB 设备采样峰值。保留全部日志、`request.json`、`wall_time.json`、`soak.json` 和末帧 HDR。`complete_hour` 是时长字段，还需 `errors` 为空，单列 `target_met` 的 16.67 ms 目标。
- `--negative-tests` 在短跑记录副本上验证删帧、重复、计时缺口、错误配置及过期剔除等异常。正式长测保留原始记录，复查可加 `--report-only`。离屏吞吐、GPU 图时间和真实显示更新率是三项不同测量。
