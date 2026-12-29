# MGIP Native Viewport

Blender 5.2。Windows x64 默认使用 Mobile 和 Vulkan。macOS 的 Metal 4 构建支持 Mobile、HMobile 和 Frontier。插件只负责交互式渲染视口，不提供 F12 离线渲染。

## 安装

1. 关闭使用旧 MGIP 插件的预览。在偏好设置中禁用并移除旧版 mgip_live.py，重启 Blender，避免已加载的 DLL 占用文件。
2. 用偏好设置的“从磁盘安装”选择 MGIP-Live.zip，启用 MGIP Live。压缩包内的 mgip_live 目录包含 __init__.py 和 MGIPNative.dll（macOS 为 MGIPNative.dylib）。Windows DX12 包还包含同一构建生成的 MGIPShaders.cbor。请完整解压安装，更新前保存并退出所有使用该插件的 Blender 实例，避免旧 DLL 与新着色器混用。也可以单独安装 mgip_live.py，在插件偏好设置中选择本机构建的 MGIPNative.dll。只使用可信的本地库。更换 DLL 后需要重启 Blender。
3. 在渲染属性中把渲染引擎切换为 MGIP。在 3D 视图按 Z 选择“渲染”，或者点击右上角的渲染着色球。默认跟随当前视角，小键盘 0 切换到活动相机。场景至少需要一个可见三角网格，建议添加 Sun 光源。
4. 切换回实体模式后会释放不再使用的视口会话。大型场景初次加载或几何重建时，建议等待首帧完成后再关闭视口。

## HMobile 渲染预览

在渲染属性中选择 MGIP → Pipeline → HMobile，按 Z → Rendered。支持硬件查询且包含 MSC 着色器的构建默认使用 DDGI (RT probes)，搭配 GTAO、SSR、TAA 和 Bloom。统计行显示 RT DDGI。三个跟随相机的 9×5×9 探针网格间距分别为 1.5、3 和 6 个引擎单位，每帧分别分配 43、43 和 42 个更新名额。外层沿 X、Z 轴覆盖相机两侧各 24 个单位，沿 Y 轴各 12 个单位，最外一格逐渐过渡到环境光。每个探针发射 64 条主射线，阴影查询另计。命中直接读取 GPU 场景材质，无需导出 glTF 或烘焙 SDF。当前的硬件路径使用距离矩估计可见性，尚未进行墙内探针重定位。

点击 3D 视口顶栏的 Probes，或在 Shader Editor 顶栏选 MGIP → Probes。Near、Far 和 Outer 分别显示三层。Both 沿用原来的前两层，All 显示全部三层。球面颜色来自探针辐照度图集，受场景深度遮挡。渲染属性的 Debug → Probe brightness 只调整探针球的显示亮度。选 Shaded 返回正常着色。

Ray Tracing → DDGI multi-bounce 默认开启。探针命中表面时，使用本层和更粗层尚未写入的历史辐照度，按 0.8 的反馈系数传播漫反射。切换开关时会清空旧探针历史。Viewer 可用 `probe_multi_bounce=false` 对照单次反弹。视口停稳后，多次反弹最多追加 29 帧，单次反弹最多追加 12 帧。每帧主射线预算不变，命中着色会增加探针采样。全金属材质没有漫反射，检查砖墙等非金属表面时请核对 Metallic。

HMobile 开启 RT DDGI 时，可在 Debug → View 或 Shader Editor 顶栏选择以下视图。命令行使用例如 `debug_view="DDGI Cascades"`。排查时建议关闭 TAA 和 Bloom。

- DDGI Irradiance 显示探针辐照度除以 π 的结果，未乘表面颜色或金属度。
- DDGI Visibility 显示有效探针按三线性权重混合的距离可见性。前两种视图均乘以探针覆盖权重，不含回退环境光。
- DDGI Cascades 用红、绿、蓝分别表示Near、Far 和 Outer 的权重，白色表示回退光照。三种视图仍经过显示变换。

旧工程中显式保存的开关继续生效。RTGI、RTAO 或 Direct lighting 任一开启会优先使用屏幕光追路径，统计行显示 HybridRT。查看探针时请关闭这三项并勾选 DDGI (RT probes)。关闭全部光追选项可回到 Raster。

没有场景灯光时，Lighting 下的 Sun when scene has no lights 会提供一盏暖色预览太阳，统计行显示 Preview Sun。它不创建 Blender 对象，也不会导出到 glTF。添加场景灯光或关闭选项即可停用。命令行 Viewer 可用 `pipeline=HMobile probe_gi=true gtao=true ssr=true taa=true bloom=true preview_sun=true pt_sky=0.5 debug_view=Probes probe_cascade=Near` 对照。

## macOS Metal 4 视口验证

使用打开 Metal 4 的 macOS 构建目录编译 `MGIPBlenderAddon`。以下测试启动独立的 Blender 界面，临时解压插件，导入带透视相机的 glTF，截取相机移动前后的视口。可通过 `MGIP_ENVIRONMENT_PATH` 指定本机的 KTX2 环境贴图。

```sh
cmake --build build-metal4 --target MGIPBlenderAddon
/Applications/Blender.app/Contents/MacOS/Blender --factory-startup --disable-autoexec \
  --python-exit-code 1 --python tools/blender/metal_viewport_test.py -- \
  "$PWD/build-metal4/MGIP-Live.zip" "$PWD/out/sponza/camera.gltf" "$PWD/out/blender"
```

检查日志中的 `MGIP VIEWPORT PASS` 和输出目录的 `atrium.png`、`moved.png`。示例场景路径指向本地测试副本，仓库不包含 Sponza 资源。

在 macOS 上，配置构建时可用 `-DMGIP_BLENDER_ENVIRONMENT=/path/to/lilienstein_4k.ktx2` 打包引擎支持的环境贴图。插件会从动态库所在目录加载它。包含环境贴图时，macOS 插件的 HDR environment intensity 默认值为 0.5，工程中显式保存的值优先。关闭灯光、预览太阳、DDGI 和 HDR 环境时，恒定环境光只反映底色和遮蔽，金属度与粗糙度不会影响它。

在 3D 视口选择 Z → Rendered，并在 Shader Editor 顶栏选择 MGIP → Shaded 查看完整着色。要回归测试无灯光时的金属地板反射，在上述命令的 `--` 和插件路径之间加入 `--shaded --roughness sponza:floor1`，不设置 `MGIP_ENVIRONMENT_PATH`，使用带环境贴图的插件包。用 `--probes` 对照同机位的探针和正常着色。用 `--bounce --roughness sponza:floor1` 关掉光源、环境贴图和屏幕反射，切换地板自发光颜色并检查拱顶反弹光。

## 共享渲染核心和参数

MGIPNative 和 MGIPViewer 链接同一个 mgip_render_host。Blender 提交求值后的场景增量，Viewer 直接读取 glTF 或 GLB。两者共用 RenderScene、RenderSettings、渲染线程、Renderer 创建和读回路径。两个客户端通过 RendererManager 建立无窗口会话，和 Demo 共用同一套运行时，不需要单独的构建模式。两端相机和材质输入可能不同。

选择 MGIP 后，在渲染属性的 MGIP 面板中调整 Pipeline、可见性、屏幕空间效果、后处理及调试视图。src/integration/FeatureCatalog.cpp 定义字段、取值范围、默认值、分组、适用管线及依赖。插件注册时通过 mg_schema 生成 Scene.mgip_render 属性。更新目录后应重新打包并重启 Blender。未提供元数据的功能不会自动出现。

Windows 插件的 Mobile 默认使用 Vulkan，Frontier 使用 D3D12。引擎的 Mobile 也支持选择 Metal 4，HMobile 限定 Metal 4。可用标记表示构建包含后端，设备能力在初始化时进一步检查。Windows 包无法运行 HMobile。跨产品切换会重建渲染器并复用 CPU 场景。Frontier 内切换 DiagnosticRaster、HybridRT、PathTracing 时保留设备和场景，重新选择帧图，重新进入 PT 时重置累积。scene_uploads 统计当前工作线程完整上传场景的次数，mode_switches 统计同一实例内的模式切换次数。它们不统计局部更新或加速结构构建。统计中的 frame_ms 包含原生读回，不能作为纯 GPU 时间。

    MGIPViewer.exe --list
    MGIPViewer.exe scene.gltf pipeline=Mobile gtao=true bloom=true
    MGIPViewer.exe scene.glb --output normal.png pipeline=Frontier debug_view=Normal
    MGIPViewer.exe scene.gltf --once

Viewer 左键拖动旋转，滚轮缩放，D 循环切换视图，Esc 退出。--once 显示首帧后退出，--output 无窗口输出 PNG。需要保留构建目录的运行库和着色器资源。只构建 Vulkan 时将 DEMO_ENABLE_D3D12 设为 OFF，并省略测试命令中的 Frontier。

## Frontier 路径追踪

Windows 下在 Frontier 模式选择 PathTracing。DiagnosticRaster 用于诊断。PathTracing 需要支持 DXR 1.1、SM 6.6 和资源绑定 Tier 2 的 D3D12 设备。实时预览见下方 [Frontier HybridRT](#frontier-hybridrt)。插件和 Viewer 共享采样数、每次派发的样本数、反弹上限和种子。改变曝光仅影响显示预览。

    MGIPViewer.exe resources/CornellBox/CornellBox.gltf --scene-camera --output preview.png --hdr reference.pfm pipeline=Frontier frontier_mode=PathTracing pt_samples=256 pt_seed=42 pt_block=8 pt_bounces=4 exposure=1

--scene-camera 使用首个透视相机，默认使用环绕视角。--hdr 根据扩展名保存线性 RGB PFM 或无压缩 HALF EXR 与相邻 JSON。源累积纹理为 RGBA16F，导出的 float32 文件保留该精度限制。PNG 包含显示变换。Viewer 默认分辨率为 960×540。渲染时可用新请求打断旧请求，宿主只发布完成的修订。

交互式 Viewer 的 PathTracing 逐批显示采样结果。空格键暂停或继续提交采样，已提交的批次仍可完成。R 键重置累积。使用 `--once` 时等待目标采样数后退出。

`pt_aov` 可选 Beauty、Albedo、Normal、Depth、Roughness、Metallic、Emission。后六种用像素中心射线写入独立纹理，背景为零。法线按世界空间 [−1,1] 映射至 [0,1]，深度为沿相机前向的正距离，最大 65504。切换 AOV 不增加 Beauty 的 SPP，独立启动 AOV 时 JSON 中的 spp 为 0。

    MGIPViewer.exe resources/CornellBox/CornellBox.gltf --scene-camera --output preview.png --hdr normal.exr pipeline=Frontier frontier_mode=PathTracing pt_aov=Normal

参考模式默认关闭环境光。`pt_sky=1` 使用项目中的 `resources/environment/lilienstein_4k.ktx2`，数值为辐射亮度乘数。`pt_sky_yaw=90` 将经度旋转 90 度。请求环境光却没有可用纹理时会报告错误。采样器在球面上使用 8×4 个等立体角分区，以低分辨率亮度和 10% 均匀分布混合选样，读取原始亮度后与 BSDF 样本做 MIS。该实现优先用于离线参考，尚无实时性能结论。

## 数据流

Blender 在主线程读取求值后的网格和变换。插件分批提取角点、法线、UV、材质槽和三角形，原生库拷贝需要的数据。渲染线程不访问 bpy 或 Blender 数据指针。摄像机、变换、灯光与常量材质参数按变化合并，过期的未开始帧共用最新输入。没有 GLB 中转、子进程、标准输入输出通信、临时图像或内置 Editor 依赖。

每个视口使用一个原生会话。原生线程通过公开 RHI 提交与等待读回，按提交令牌确认完成。RGBA8 经内存传给 Blender GPUTexture，属于 CPU 读回再上传。首次进入时按区域宽高比确定尺寸，长边至多 1280 像素，之后缩放显示。切换视口模式可重新确定尺寸。

撤销前不销毁会话。撤销后重新获取对象引用，优先处理最近改动的变换，并核对可见对象集合、材质和网格身份。Blender 批量标记全部网格时，只重新检查本次会话中观察到编辑的网格和当前编辑目标。撤销早于会话的网格操作或复杂修改器依赖有可能需要重新进入渲染模式。结构、网格内容、材质槽和贴图引用变化仍会重建原生场景。后台构建不能取消，退出期间会等待线程结束。

支持可见 Mesh、Sun、Point、Spot、单个 Principled BSDF 的常量参数和直接连接到 Base Color 的外部或打包图片。复杂节点、法线贴图、世界环境、集合实例、链接库重名对象、骨骼与变形动画未做完整适配。插件不修改对象自定义属性，也不管理 Blender 撤销栈。

## 构建与回归

在 Windows x64 MSVC 开发环境的仓库根目录运行，Debug 可以使用另一构建目录。

    cmake -S . -B out/blender -G Ninja -DCMAKE_BUILD_TYPE=Release -DDEMO_ENABLE_VULKAN=ON -DDEMO_ENABLE_D3D12=ON -DDEMO_ENABLE_TRACY=OFF -DBUILD_TESTING=OFF
    cmake --build out/blender --target MGIPBlenderAddon MGIPViewer
    blender --background --factory-startup --python-exit-code 1 --python tools/blender/features_test.py -- <DLL绝对路径> Frontier Mobile
    blender --background --factory-startup --python-exit-code 1 --python tools/blender/smoke.py -- <DLL绝对路径>
    blender --background --factory-startup --python-exit-code 1 --python tools/blender/bistro.py -- <DLL绝对路径> <bistro.gltf绝对路径>

viewport_test.py 需要有窗口的独立测试进程。使用隔离的 TEMP 和 TMP 目录，避免覆盖 Blender 上次退出时的恢复文件。脚本只在工厂启动的测试进程中运行，结束时退出该进程。

    blender --factory-startup --window-geometry 0 0 1152 800 --python-exit-code 1 --python tools/blender/viewport_test.py -- <DLL绝对路径> [bistro.gltf绝对路径]

后台测试测量 960 × 540 原生帧从提交到回复的时间和回调耗时，不含用户显示器呈现。窗口测试检查 GPUTexture、变换、撤销后的恢复和构建次数。测试输出写入 DLL 旁的可写目录。通过标记分别为 MGIP native passed 和 MGIP VIEWPORT PASS，检查验证层时另行开启 VK_INSTANCE_LAYERS 和 VK_LOADER_DEBUG。

### Frontier HybridRT

在 Blender 5.2 的 MGIP 渲染属性中将 Pipeline 设为 Frontier，模式设为 HybridRT，Hybrid output 选 Beauty。切换 3D 视图到渲染着色，移动视角后停留数帧观察重建结果。DiagnosticRaster 可检查可见性，PathTracing 独立保留，画质专项仅用它对照间接光。

macOS 使用 Metal 4 原生库。后台回归分别验证 MTL4FXTemporalDenoisedScaler 和 REBLUR_DIFFUSE_SPECULAR。后台原生帧不能验证 Blender 的纹理呈现和交互。对比时固定相机、灯光、材质、曝光和采样预算，分别看 DirectDiffuse、DirectSpecular、IndirectDiffuse、IndirectSpecular 与自发光。Noisy 的末帧与 Beauty 的时间积分覆盖不同，降噪前后的能量比较方法见[画质验收记录](../../docs/frontier-quality-goal.md)。

Windows 请配置 [NRD 4.18.0](../../roadmap/slices/Frontier-NRD.md)。
Windows 插件包需要 MGIPNative.dll 同目录的 NRD.dll。构建时若存在 resources/environment/lilienstein_4k.ktx2，插件包会一并包含该环境贴图。Windows 优先从 DLL 所在目录定位该资源。若资源缺失，HDR environment intensity 为 0 时两种追踪模式仍可使用场景光源，非零时会明确报错。没有灯光和自发光时需要开启环境光才能照亮场景。

回归时将 ZIP 解压到独立目录，从不含 resources 的工作目录启动 Blender，导入 Sponza 并添加太阳光。依次检查 PathTracing（环境强度 0）和 HybridRT（环境强度 0.4）的视口像素。另用不带环境贴图的 DLL 目录运行 features_test.py 检查关闭环境光的路径。

切换 rt_view 可对比 Noisy、Beauty、
FilteredDiffuse 和 FilteredSpecular。完整参数见 [运行说明](../../roadmap/slices/Frontier-HybridRT.md)。

    MGIPViewer.exe resources/CornellBox/CornellBox.gltf --scene-camera --output hybrid.png --hdr hybrid.pfm pipeline=Frontier frontier_mode=HybridRT rt_bounces=2

### 天空方向

插件在场景入口将 Blender 世界坐标 (X, Y, Z) 转为渲染器的 (X, Z, -Y)，相机视图使用逆变换。局部网格、灯光本地轴和投影保持不变。环境旋转绕 Blender 世界 Z 轴。角度为 +90° 时朝 +X 观察与角度为 0° 时朝 +Y 观察相同。使用包含默认环境贴图和 NRD 的 Windows 插件包验证：

    blender --background --factory-startup --python-exit-code 1 --python tools/blender/sky_test.py -- <MGIPNative.dll绝对路径>
