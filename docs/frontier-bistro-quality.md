# Bistro 写实渲染设计
FrontierRenderer　/　Bistro West　/　设计提案 v1

让人先看见拱廊下的暖光、窗后的空间和石板上零散的反光。切换模式后，时间、天气、灯位和材质保持不变。HybridRT 可以让遮挡、反射和反弹光更准确，VB2 可以改变几何处理成本。

## 01　同机位对照

以下为改动前的 Frontier 基线（7bfdbd0），未做二次调色。观察左侧两扇窗、蓝色踏板车下方、前景石板与拱廊内侧。图像用于定位差异，目标画面仍需单独制作和验收。原始资产与拍摄方法见 [West 基准场景](frontier-vb2.md)。

|切换项|显示 RGB MAE|观察|
|---|---|---|
|硬件光栅 → VB2，固定 Raster 光照|0.00407|整体接近，仍需检查细线、叶片、材质交界和运动|
|硬件光栅 → VB2，固定 HybridRT 光照|0.00368|普通材质解析路径可作第一版基线|
|Raster → HybridRT，固定硬件光栅|0.11299|前景路面显示亮度均值 51.5 → 13.3，店面 103.8 → 45.2，按 0–255 计|
|Raster → HybridRT，固定 VB2|0.11271|两种可见性前端均出现明显差异|
|关闭 Raster 的 TAA、GTAO、SSR、Bloom，再对比无 Bloom 的 HybridRT|0.10903|仅调整这几项仍有明显差异，下一步需要分离各项光照贡献|

RGB MAE 是两张显示图逐像素、逐通道绝对差的均值，范围 0–1。显示亮度使用加权 RGB，不能换算为场景 EV。该组数字描述模式差异，无法判定哪一张更真实。64 spp 路径追踪图还带有明显噪点，暂作光照方向参考。

## 02　先确定要拍出什么
主镜头建议采用雨后有阳光的午后街口。可切回干燥路面做中性检验。太阳、天空、玻璃后的咖啡厅与拱廊形成三层空间，灯串保留颜色，雕花、招牌、门框和石缝都有可辨细节。

|观察位置|期望看到|需要避免|
|---|---|---|
|街道前景|砖缝蓄水、石块顶部较干。掠射角反光连贯，粗糙区依然能看出石材|整片镜面、均匀油亮、法线闪点、屏幕边缘反射突然消失|
|左侧咖啡厅|灯泡、灯罩、墙面暖光和玻璃后的桌椅能分开辨认|窗户整块发白、关掉 Bloom 就丢失室内光、灯穿墙|
|蓝色踏板车与桌椅|车漆有宽窄两层高光，轮胎压地，细腿在阴影区仍有接触|轮胎悬浮、接触黑圈、车漆和橡胶像同一种塑料|
|拱廊与右侧浅墙|日照亮部保留石灰墙颗粒，拱廊有间接光渐变和微弱暖色反弹|靠提高全局曝光救暗部、暗区死黑、全画面铺灰|
|遮阳篷、藤蔓、灯串|布料逆光透色，叶片双面有厚薄，电线和小灯移动时连续|硬纸片、细物消失、拖尾、镜头轻微移动就闪烁|

## 03　三种入口，四组验收
产品保留 Raster、HybridRT、VB2 三个入口。内部把可见性和光照独立配置。VB2 首次单独启用时使用 Raster Quality，从已有模式切入时保留当前光照。PathTracing 用于标定。现有 DiagnosticRaster 保留用于调试。

|入口|可见性与材质解析|光照与合成|降级行为|
|---|---|---|---|
|Raster Quality|硬件光栅 + GBuffer|簇状直接光、软阴影、预计算 GI、局部反射、SSR、公共透明和后处理|无需硬件光追。SSR 失效时用局部探针，再回退天空|
|HybridRT Quality|硬件光栅 + 同样的表面数据|ReSTIR DI、光追阴影、漫反射 GI、GGX 反射、分信号降噪、公共透明和后处理|缺少硬件能力时显式回退 Raster Quality，显示原因|
|VB2 + Raster|可见性缓冲 + 材质解析|复用完整 Raster Quality|分箱不可用时走普通解析。透明和未支持的材质走硬件补绘|
|VB2 + HybridRT|可见性缓冲 + 相同表面数据|复用完整 HybridRT Quality|优先保留光照模式。VB2 失败先回硬件光栅，避免悄悄改变光照|

共享顺序建议为场景与动画 → 可见性 → 表面与运动向量 → 分支光照与必要降噪 → 不透明 HDR → 透明与按深度计算的雾 → 时域重建 → 镜头效果与显示变换。全帧时域重建只有一个责任方。切换保留相机、场景时间与曝光，重置不兼容的历史和光照缓存。

## 04　Feature 清单
P0 为三条路径同时交付的基础画质。P1 为写实版验收前必须补齐的细节。P2 留给镜头表现和性能优化。一个功能只有在两种光照与两种可见性组合下均有明确行为，才算完成。

### P0　统一场景、表面和光能
|Feature|Raster Quality|HybridRT Quality|VB2 额外要求|
|---|---|---|---|
|场景与灯光标定|同一世界尺度、线性 HDR、日照方向与角直径、天空旋转、灯光单位、色温及衰减。统一灯光清单|主表面与次级命中共用灯表、天空与发光约定。面光源与发光几何避免重复计能|灯光、灯罩和发光材质的 ID 不随可见性顺序变化|
|PBR 材质|统一 GGX、Fresnel、能量补偿、金属度、粗糙度、法线、AO、自发光、颜色空间|共用材质解码与 BRDF。次级射线按足迹选 mip，法线偏移避免漏光|保留几何与着色法线、切线符号、UV 导数、正反面、实例和材质 ID。紧凑格式逐项核对|
|表面细节与远景|各向异性过滤、法线方差修正粗糙度、遮罩 mip 覆盖率、稳定 LOD|主表面一致，阴影与次级命中遵循相同的 alpha test 与双面规则|透视正确插值与解析梯度，跨三角形边界不串值，遮罩不漏底|
|太阳、局部灯与接触|稳定级联软阴影，静态缓存与动态层。局部灯阴影图集和接触阴影。门框、栏杆、灯罩参与遮挡|ReSTIR DI + 光源面积采样和可见性检测，限制遮挡变化后的历史，直接光只合成一次|相机外投影物仍参与阴影。细小投影和遮罩与硬件路径一致|
|漫反射 GI|静态多次反弹烘焙 + 带可见性的辐照度探针供动态物体采样。室内外分区防漏，GTAO 仅补近场缺失|多次反弹 RT GI + 独立漫反射降噪。缓存按场景版本失效，已包含的遮挡避免再乘 AO|同一世界坐标、法线和深度，解析后的表面必须能接收完整 GI|
|镜面反射|分层深度 SSR + 盒投影局部反射探针 + 天空，按置信度平滑过渡。重点布点在店内、街口和拱廊|按粗糙度和重要度发射 GGX 射线。保留命中距离、虚像重投影、失遮挡拒绝和独立镜面降噪|相同的粗糙度、涂层、深度与反射法线，反射中不缺前端剔除的物体|
|玻璃与透明|透明前向通道读取不透明 HDR，统一 IOR、Fresnel、厚度吸收、近似折射与深度次序|补齐公共透明合成，复用 RT 反射或探针。定义主射线与次级射线的透射规则，防止双重反射|透明可共用硬件前向通道。遮罩仍写深度，透明单独标记历史可信度|
|运动与抗锯齿|亚像素抖动、完整相机和物体速度、邻域限制、遮挡历史剔除、亮点保护|降噪负责光照信号，主表面轮廓另做统一重建。已有整帧时域重建时跳过额外 TAA|用同一个表面点和前后帧变换求速度。覆盖刚体、蒙皮和变形，避免复用错误 ID|
|曝光与输出|锁定曝光用于比较。漫游用对数直方图、百分位裁剪、非对称适应速度。统一预曝光、柔和 Bloom、AgX 和显示编码|共享同一输出链。降噪历史随预曝光比例校正，HDR 高光保留到色调映射|切换时延续测光值，热切换不能出现黑帧、全屏变亮或色调变化|

### P1　把 Bistro 的材质和空间做出来
|Feature|制作与渲染要求|三条路径共用的验收点|
|---|---|---|
|路面干湿分层|用材质标签、世界尺度噪声、缝隙高度和朝向生成覆盖率。湿石变暗并收窄高光，积水层法线趋平，保留干区|关闭湿润度后石板本身也要可信。相机平移时反射不跟屏幕滑动|
|车漆、铜件与旧墙|车漆透明涂层与底漆分开，金属氧化区改变粗糙度和金属度。墙面增加尺度正确的细法线、边缘磨损和局部污渍|车身有两层高光，粗糙墙面无塑料感。遮挡细节不烘进底色两次|
|布篷、绿植和细线|薄布透色、纤维掠射光、叶片双面透光与厚度，遮罩覆盖率稳定，微风形变有上一帧位置|叶片和灯线在远处不闪白，布篷下保留偏暖的透射，阴影与可见轮廓同步|
|店内与拱廊布光|检查窗后是否有足够的真实几何。逐盏校准吊灯、灯扇、吧台与壁灯，匹配灯罩出口、半径和遮光，统一更新 GI 与反射缓存|单独关灯时对应墙面响应消失。开灯后窗框与室内桌椅仍有分层，墙后无光斑|
|空气透视与层次|街道使用轻量高度雾和方向散射，室内用区域权重限制雾密度。玻璃和背景按各自距离合成|远景对比度自然降低，店内无白幕，玻璃边缘无雾线|
|动态物体一致性|刚体、蒙皮与风动植被统一当前和上一帧姿态。同步阴影层、反射可见性和 RT 加速结构|步行者或测试角色经过窗前时，本体、投影与倒影同相，离开后无残影|

### P2　可选镜头效果与成本优化
优先保证原生分辨率下的清晰和稳定，再评估景深、快门运动模糊、轻微暗角、局部体积光、近景石缝视差或精细几何。性能侧独立评估分箱、虚拟几何、纹理流送、反射降采样和远处探针更新。每次只改变一个变量，用同一条漫游和 GPU 分项耗时验证。

## 05　基线能力与优先缺口
|位置|已确认的现状|设计决策|
|---|---|---|
|HMobileRenderer 参考|质量版有湿石、清漆、薄布、玻璃、软阴影、DDGI、局部全景、硬件反射、直方图曝光与成像。咖啡厅另加 15 盏灯，总数 146|复用视觉目标及资产制作方法。提取独立材质标签、灯光清单和烘焙版本，避免沿用特殊通道约定。现有 West 测试场景为 131 盏，先核对场景版本和灯位|
|Frontier Raster|已有簇状照明、阴影、GBuffer、GTAO、SSR、Forward、TAA 与合成。默认走诊断配置，RenderHost 对非 HMobile 关闭 DDGI|新增独立 Quality 预设。先补不依赖硬件光追的间接光和局部反射，再调近场细节|
|Frontier HybridRT|已有直接光复用、漫反射 GI、GGX 反射和降噪。标准图没有 Raster 的 Forward 调度。Viewer 对 Hybrid 关闭 Bloom 和常规 TAA 历史|统一透明合成、主表面抗锯齿和曝光，按信号处理降噪，避免直接把 Raster 的 AO、SSR 和 TAA 全部叠上去|
|Frontier VB2|普通解析已有接近的同机位结果。Windows D3D12 下开启 vb_materials=1 的 Hybrid 测试出现 0xC0000005，关闭分箱的对照完成|普通解析先交付画质对齐。分箱单独定位，修复并通过四组回归前保持可关闭。现有证据不能确定崩溃根因|

## 06　实施次序与过关条件
|阶段|可交付物|进入下一步前|
|---|---|---|
|01　标定|冻结 West 版本、相机、天空、灯表、天气、材质和输出。增加灰球、镜球、灰阶与 AOV，保留诊断模式|四组都能导出底色、几何及着色法线、粗糙度、深度、速度、直接光、间接光、反射、透射和最终 HDR。查清亮度差主要来自哪一项|
|02　共用表面与输出|共用材质求值、灯光单位、透明合成、固定曝光和显示变换，打通 VB2 常规解析|关闭间接光和后效，检查直射、发光和玻璃。切换时物体、窗框和灯位不变|
|03　Raster 完整画质|软阴影、静态多次反弹、探针、SSR 回退与近场 AO，形成无 RT 基线|遮住屏幕边缘仍有反射，店内外有层次，路面与桌椅接触自然|
|04　HybridRT 校准|逐项替换直接光、漫反射、反射与降噪。四组同步接入运动向量、主画面重建和曝光历史|对照高采样参考逐项定位偏差。转头与遮挡变化无明显闪跳、拖影或重复光照|
|05　场景精修|完成 P1 材质、室内布光、空气透视与动态物体，重建受影响的阴影、反射与 GI 缓存|六组镜头在四个组合下都通过。再单独调整自动曝光和镜头风格|
|06　稳定与预算|热切换回归、分箱稳定性与性能分解，保留每条路径的实际执行模式和降级原因|对同一输出分辨率记录 GPU P50、P95、P99、显存峰值与长时间漂移。目标设备与帧预算另行确定|

### 验收镜头与建议指标
固定街口全景、低机位沿石板横移、咖啡厅窗前内外穿越、围绕踏板车半周、拱廊向亮墙转头、仰拍藤蔓与灯串并让动态物体穿过。每组录制静帧、匀速平移、快速转向与静止恢复，四个组合保持相同路径、时间和随机种子。

|检查|首版建议门槛，待基准镜头复核|
|---|---|
|几何与材质|相同光照下硬件与 VB2 的显示 RGB MAE ≤ 0.005，法线编码均值绝对差 ≤ 0.003。按材质遮罩复查细节，单个可见物体丢失即失败|
|光能和颜色|锁曝光、关闭镜头后效。灰卡和稳定漫反射区的线性亮度中位数跨光照差异 ≤ 0.3 EV。用 log₂(Y₁/Y₂) 比较有效非黑区域。镜面、透明和遮挡变化区域另对参考检查|
|参考图|对相同资产和光照生成至少 256 spp 的路径追踪参考，继续加采样验证收敛。材质模型尚未匹配的区域单独标注，不把整图平均误差作为唯一结论|
|时域与切换|锁曝光测试静止抖动、平移、快速遮挡与模式切换，检查速度、反射命中距离、历史权重和曝光曲线。连续帧无黑帧、明显残影或无原因的全屏亮度阶跃|
|性能|先逐项记录几何、阴影、GI、反射、透明、重建与合成的耗时。若选 60 fps 档，整帧预算为 16.67 ms，需在目标机器单独验证持续运行|

## 使用 Bistro 静帧预设

用下文的烘焙步骤生成包含 `local_depth.ktx2` 和 `irradiance.ktx2` 的目录。检查用的环境图和场景版本应和烘焙时一致。未指定烘焙目录时仍可运行，Raster 会缺少局部灯遮挡和烘焙反弹光。

```powershell
$env:MGIP_ENVIRONMENT_PATH = (Resolve-Path 'resources/texture/environment/lilienstein_4k.ktx2').Path
$env:MGIP_FRONTIER_LIGHTING = (Resolve-Path 'build/west-lighting').Path
build/MGIPViewer.exe build/west/west.gltf --scene-camera --bistro-quality --output raster.png
build/MGIPViewer.exe build/west/west.gltf --scene-camera --bistro-quality frontier_mode=HybridRT tvb2=1 --output hybrid-vb.png --hdr hybrid-vb.exr
python tests/render/frontier_bistro_preset.py build/MGIPViewer.exe build/west/west.gltf build/bistro-check
```

`--bistro-quality` 选择 Frontier。用 `frontier_mode=DiagnosticRaster` 或 `frontier_mode=HybridRT` 指定光照，用 `tvb2=0/1` 切换可见性。命令行中单独指定的参数始终优先。预设采用原生尺寸、固定曝光 1、AgX、天空强度 0.3、灯光倍率 1、Bloom 和视锥剔除。Raster 使用 GTAO、SSR、TAA。HybridRT 使用每个波瓣 2 个样本、3 次反弹、物体运动向量与降噪后的时域重建。静帧预热均为 32 帧，分别用 `raster_frames` 和 `rt_frames` 调整。多帧导出的 `frame_ms` 包含预热和读回，不能用来推算持续帧率。

预设在 Raster 与 VB2 + Raster 下启用 `soft_sun=1`。级联阴影先搜索遮挡物，再按投影距离与 HybridRT 共用的太阳角半径计算滤波范围。近接触处保留原有 PCF，远处用固定圆盘采样。搜索距离上限为 24 个世界单位、32 个阴影纹素，靠近级联边界时收缩。细小远处投影可能漏过稀疏搜索。用 `soft_sun=0` 做固定 PCF 对照。HybridRT 和 PathTracing 继续采样太阳圆盘。

`rt_upscale=1` 在原生尺寸做抗锯齿，在较低尺寸做时域放大。已提供重建的原生降噪器不再叠加全帧滤波。检查 JSON 的 `rt_reconstruction_active` 判断本次 HybridRT 是否使用了重建。Raster 的 `raster_history_frames` 记录这次预热中实际写入时域历史的帧数。分项输出强制关闭全帧重建。PNG 用于比较最终显示，线性导出取 SceneColor HDR，在 Raster 中位于 TAA 之前，在 HybridRT 中包含已启用的重建。两者都在 Bloom 和显示变换之前。

四组合回归额外检查一次开启预设的 HybridRT + VB2 法线输出，并报告两组显示差异。对同光照切换 VB2 暂设 RGB MAE 0.005 的回归上限。切换光照只记录数值，写实程度仍需逐镜头检查。

### 在同一场景中切换路径

```powershell
build/MGIPViewer.exe build/west/west.gltf --scene-camera --bistro-quality --frontier-matrix build/roundtrip
python tests/render/frontier_switch.py build/MGIPViewer.exe build/west/west.gltf build/roundtrip
```

第一条命令对当前 `frontier_aov` 连续采集五次，并在指定目录保存 EXR、PNG 和同名 JSON。第二条命令独立测试 Roughness、Normal、Transmission、F0 和 Beauty。添加 `--material-bins` 会对 VB2 启用计算着色器材质分箱，在 HybridRT 下同时读取紧凑表面缓存。每个通道只上传一次场景，顺序为硬件 Raster → 硬件 HybridRT → VB2 Raster → VB2 HybridRT → 硬件 Raster。最后一张文件名含 `-return`。

切换光照时重启抖动和光追采样序列，保留已提交帧号和物理历史图像的读写次序。验收比较各自预热后的图像，检查实际可见性、矩阵、上传次数和历史写入数。测试不覆盖切换后的首帧、相机运动或长时间帧率。

## 07　复现分项测试

使用支持 HybridRT 的 MGIPViewer、固定相机的 West 场景和同一张 HDR 环境图。离线测试需要 Python、NumPy、OpenEXR 和 Pillow。

```powershell
$env:MGIP_ENVIRONMENT_PATH = (Resolve-Path 'resources/texture/environment/lilienstein_4k.ktx2').Path
python tests/render/frontier_quality.py build/MGIPViewer.exe build/west/west.gltf build/quality-check
```

`frontier_aov` 在两条实时光照路径上共用，保留 `tvb2` 选择。单次导出使用 `--hdr out.exr --output out.png`，对照时读取 EXR 和同名 JSON。PNG 经显示变换，仅用于预览。Beauty 使用正常合成。其余选项仅包含不透明与遮罩表面，背景清零，跳过透明、整帧 TAA 和 Bloom。HybridRT 分项取降噪前的信号。

|输出|定义|
|---|---|
|Raw|未量化、未经过镜头效果的表面辐射亮度，保存为半精度浮点|
|Direct|太阳和局部直接光之和，排除表面自身发光|
|Sun / Local|太阳直接光 / 局部灯和采样发光体的直接贡献|
|IndirectDiffuse / IndirectSpecular|间接漫反射 / 间接镜面反射|
|Emission|当前表面自发光|
|Albedo / Normal / Roughness / Metallic|基础色、映射到 0–1 的世界空间着色法线、粗糙度和金属度|
|ViewDepth / Motion|正视空间深度 / 无抖动的当前 UV 减上一帧 UV|
|Transmission / F0|表面透射系数 / 法线入射时的 RGB 反射率。两者都是材质数据|

West 的外窗使用 `OPAQUE` 与 `KHR_materials_transmission`。两种可见性路径都把透射系数写入自发光缓冲的 alpha。采用高光光泽度工作流时，该通道的负值保存压缩的 F0。Raster 和 HybridRT 一致保留镜面反射，只对漫反射乘以剩余比例。Albedo 保留原始底色。透射系数视图只显示材质参数。要检查实际窗景，请查看 IndirectDiffuse 和 Beauty。

测试检查实际可见性前端、相机矩阵、天空、材质范围、静态速度、法线差异和光照合成。不同分项来自独立进程，报告同时记录跨帧相对绝对误差与超出半精度舍入范围的通道数。默认要求合成的相对 L1 误差不超过 0.2%，且超出舍入范围的通道比例不超过 0.3%。添加 `--strict` 可以要求所有通道均在半精度容差内。添加 `--check-only` 可以复核已有数据。

加 `--matrix` 后，每个通道以 Bistro 预设启动一次 Viewer，在同一场景中切换四组组合再返回硬件 Raster。测试另查 15 张返回图的误差、上传次数、历史和模式切换记录。Raster 固定 3 帧，HybridRT 默认 8 帧。每个通道的实际可见性、重建状态与相机均需匹配。复查时保留 `--matrix`。

```powershell
python tests/render/frontier_quality.py build/MGIPViewer.exe build/west/west-cafe.gltf build/cafe-terms --matrix
python tests/render/frontier_quality.py build/MGIPViewer.exe build/west/west-cafe.gltf build/cafe-terms --matrix --check-only --strict
```

### 静态局部灯遮挡

在能加载环境图的 Frontier 会话中，可选用静态灯光目录。用与渲染完全相同的 West glTF 烘焙，另需安装 embreex。

```powershell
python tools/frontier_bake.py build/west/west.gltf build/west-lighting
$env:MGIP_FRONTIER_LIGHTING = (Resolve-Path build/west-lighting).Path
build/MGIPViewer.exe build/west/west.gltf --scene-camera pipeline=Frontier frontier_mode=DiagnosticRaster frustum=1 tvb2=1 pt_sky=0.3 point_power=1 gtao=1 ssr=1 taa=1 bloom=1 tonemap=AgX --output build/west-vb2.png
```

设为 `tvb2=0` 可检查相同光照下的硬件路径。删除该环境变量并重新启动 Viewer 可对比无图集的结果。HybridRT 和 PathTracing 仍自行发射阴影射线。

图集按点光源、聚光灯两组排列，组内按 glTF 节点遍历顺序存储。每块默认 128²，使用八面体方向映射和四次深度比较。着色器会核对灯位和类型，若不匹配则跳过对应遮挡。源场景的网格、变换、遮罩或灯序改变后需要重新烘焙。适用范围为 West 外部缓冲区、普通三角形和 UV0 遮罩。当前跳过透明混合和蒙皮几何，在灯源端按 `2 × rt_bias + 0.0005` 缩短射线（默认 2.5 mm，单位为米时）。烘焙图集和探针都使用该值，可通过 `--rt-bias` 匹配 HybridRT 的运行参数。对于隔着玻璃的灯源，尚未计算动态投影和玻璃透射。

### 静态漫反射探针

使用 `python tools/frontier_bake.py build/west/west.gltf build/west-lighting --probes --rays 256` 同时生成灯光深度和 `irradiance.ktx2`。进程启动时，Frontier 从同一目录加载数据。仅生成深度时请使用独立目录，避免混用旧版探针。

默认网格为 32 × 16 × 32，首个探针位于世界坐标 (−40, −1, −16)，间距 1.5 m。可用 `--origin X Y Z`、`--spacing` 调整。每个探针最多计算两次漫反射，向六个半球分别积分天空传递系数、单位太阳辐射的反弹贡献和局部灯反弹光。运行时用八个邻居的距离矩、表面朝向和三线性权重插值，在体积边缘过渡到环境图。太阳方向与烘焙不一致时跳过其反弹项。关闭天空后仍应看见太阳和局部灯的反弹光。

此方案适用于固定布光。天空为低频近似。场景几何、灯光、材质变化后需重新烘焙，尤其应检查不同房间共用探针导致的漏光。原有诊断配置不设置 `MGIP_FRONTIER_LIGHTING` 时保持独立运行。

### 局部反射与窗景

在烘焙命令末尾加 `--local-probes tools/blender/bistro_west_probes.json` 可生成三扇外窗和街道的静态视图。每个探针以八面体方向编码保存四个 256² 图块，分别为天空传递系数、太阳反弹、局部光与自发光、命中距离与未命中比例。它们位于 `irradiance.ktx2` 的下半部分。1024² 的旧版辐照度图可继续使用。新版 1024 × 2048 图包含 mip 链，单张增加约 10.7 MiB。

配置中的 anchor 是窗面中心或反射盒中心，forward 是朝室内的水平 XZ 方向，half_extent 沿切线、竖直、法线给出半尺寸。inside 为进入室内后的采集偏移，街道反射设为 0。位置单位均为米。修改模型坐标或窗的位置时需要重新测量。

Raster 对透射表面采用 10 mm 平行薄片与 1.5 折射率近似，用静态命中距离校正窗后视差。这个信号和 HybridRT 一样计入漫反射间接光。街道反射在 SSR 失效时按盒内位置、粗糙度混合，盒外回退天空。单次深度校正无法恢复从采集点看不到的表面，窗景不包含后续移动物体。HybridRT 继续使用射线。

### 咖啡厅补光场景

`tools/frontier_cafe.py` 在原 glTF 旁生成 `west-cafe.gltf`，共用原二进制与贴图。已存在同名副本时会停止写入。灯位和功率来自 dev_hmobile 的 99735fd 版本，四盏吊灯、两盏风扇灯、四盏吧台灯和五盏壁灯均作为实际点光源参与遮挡与反弹。原有节点和灯光索引保持不变。新版本共有 115 盏点光、31 盏聚光和一盏方向光。

```powershell
python tools/frontier_cafe.py build/west/west.gltf
python tools/frontier_bake.py build/west/west-cafe.gltf build/cafe-lighting --local-probes tools/blender/bistro_west_probes.json --rays 256 --lamp-materials LMBR_0000189_glass LMBR_000018b_bulb
$env:MGIP_FRONTIER_LIGHTING = (Resolve-Path build/cafe-lighting).Path
python tests/render/frontier_switch.py build/MGIPViewer.exe build/west/west-cafe.gltf build/cafe-check
build/MGIPViewer.exe build/west/west-cafe.gltf --scene-camera --bistro-quality frontier_mode=PathTracing pt_samples=256 pt_bounces=4 --hdr cafe.exr --output cafe.png
```

对照时使用相同的场景副本和烘焙目录，切换回原版 West 时一并换回原烘焙数据。灯数变化会改变深度图块的排列。不要把新场景的图像差异全部归因于渲染器。

### 路灯玻璃和灯芯

`--lamp-materials` 接受 glTF 中的灯罩和灯芯材质名。烘焙器用包围盒匹配罩内灯芯，再关联距离小于 0.5 m 的唯一点光。West 有 28 个匹配项。沿高度取 16 层，每层 32 个方位，记录发光贴图乘以材质强度后的平均 RGB 与几何半径。数据只使用对应灯的深度图块顶边第 3–39 号纹素，不改变阴影采样区。省略此选项的旧版图集继续有效。

在 Raster 与 VB2 + Raster 中，命中玻璃的像素检查所在灯罩，按视线计算最近可见的灯芯截面，乘上两次玻璃透射与 Fresnel 衰减。只有靠近灯芯投影的像素才做 4 × 4 子像素采样。此项计入 IndirectDiffuse，与点光的直接光分开。HybridRT 和参考路径仍使用原几何。近似限于固定、竖直、接近轴对称的灯芯，不能代替任意多层透明物体的合成。

### 咖啡厅首轮回归

以下为 395a2de 在 Windows D3D12、RTX 5060 Ti、960 × 540 的实测结果。使用上面的 146 灯场景、256 条射线的漫反射探针、四个局部视图、固定场景相机和 32 帧预热。

|切换|显示 RGB MAE|
|---|---|
|Raster → HybridRT，硬件光栅|0.03048|
|Raster → HybridRT，VB2|0.03059|
|硬件 → VB2，Raster|0.00182|
|硬件 → VB2，HybridRT|0.00231|
|完成四组切换后回到硬件 Raster|0.000000061|

另测 15 个分项共 75 张 EXR。硬件和 VB2 的编码法线 MAE 为 0.00072。光照合成相对 L1 最大 0.0257%，默认检查通过。逐通道 `--strict` 检查未通过，单张最多 96 / 1,555,200 个 RGB 分量超出容差。返回图中底色也有个别像素差异。仍需定位这些像素的来源。

### VB2 同深度稳定性

可见性 ID 原先使用压缩间接指令的位置。并发写入顺序改变时，深度相同的三角形可能由另一个绘制项胜出。改为从压缩指令读取原始绘制编号，再通过原始指令取得该帧选中的索引范围。普通解析、材质分箱和紧凑表面使用同一编号。

按上述采集流程在开启灯芯的原路面场景复测，VB2 的直接光拆分和光照合成都通过逐通道检查。硬件光栅的单张最差结果是 2 个像素，即 6 个颜色分量超差，完整 `--strict` 仍报告失败。保留默认阈值。

### 高光与轮廓

硬件 GBuffer、VB2 的普通解析与计算材质共用 `materialFilteredRoughness`。先把感知粗糙度转换为 GGX 的 α，再将法线方差加入 α²，最后转回感知粗糙度。纹理梯度按 2 × 2 像素组计算。相邻像素属于其他三角形时，用当前三角形的透视插值和法线贴图计算辅助像素，避免把背景法线混入细线和叶片的高光。

在固定 West 咖啡厅镜头，硬件和 VB2 的粗糙度平均绝对差由 0.05823 降到 0.00109，P99 从 0.42334 降到 0.01563。逐项测试与热切换测试对粗糙度使用与编码法线相同的 0.003 均值门槛。这个数值只用于同光照下的材质一致性检查。

### 雨后石板

`tools/frontier_rain.py` 接受 West 或 West 咖啡厅副本。它在同一目录生成带 `-rain` 后缀的新场景和贴图目录，遇到重名则停止。几何、相机、灯光和原始贴图保持不变。切回原路面时一并恢复对应的光照目录。

```powershell
python tools/frontier_rain.py build/west/west-cafe.gltf
$scene = "build/west/west-cafe-rain.gltf"
python tools/frontier_bake.py $scene build/rain-lighting --rays 256 --local-probes tools/blender/bistro_west_probes.json --lamp-materials LMBR_0000189_glass LMBR_000018b_bulb
$env:MGIP_FRONTIER_LIGHTING = (Resolve-Path build/rain-lighting).Path
python tests/render/frontier_switch.py build/MGIPViewer.exe $scene build/rain-check
python tests/render/frontier_switch.py build/MGIPViewer.exe $scene build/rain-binned --material-bins
build/MGIPViewer.exe $scene --scene-camera --bistro-quality frontier_mode=PathTracing pt_samples=256 pt_bounces=4 pt_block=4 --hdr rain.exr --output rain.png
```

从 West 切线空间法线积分出可平铺的相对高度场，叠加平滑的水位变化。低洼部分减弱法线起伏，降低漫反射并增加光泽。感知粗糙度在几何高光抗锯齿之前约为 0.13–0.68。水层按 F0 0.0204 的单层材质近似。四个铺路石材质复用三套贴图，通过现有 glTF SpecularGlossiness 路径供各路径读取。该版本是静态天气变体，近距离仍可能看见平铺重复。

固定机位的纹理数据从 1,202,114,560 增到 1,239,863,296 字节，增加 36 MiB。原路面和雨后版均用 146 盏局部灯、固定曝光、同一组玻璃灯罩和 32 帧预热。以下使用最终 PNG 的显示 RGB MAE。

|切换|原路面|雨后|
|---|---|---|
|硬件 → VB2，Raster|0.00042|0.00042|
|硬件 → VB2，HybridRT|0.00105|0.00121|
|Raster → HybridRT，硬件|0.02964|0.03207|
|Raster → HybridRT，VB2|0.02965|0.03203|

前景石板区域取像素 x ∈ [180,610)、y ∈ [390,520)。雨后版在该区域的粗糙度均值从 0.837 降到 0.509。固定机位下，Raster 的反光比 HybridRT 更亮，两者的显示差异比原路面更大。参考图为相同天气下的 256 spp、4 次反弹，仍然有噪点。需继续检查掠射角、屏幕外反射和移动时的亮度稳定性。

### 分区亮度与光照来源

```powershell
python tests/render/frontier_quality.py build/MGIPViewer.exe $scene build/rain-terms --matrix
python tools/blender/frontier_calibration.py build/rain-terms build/rain-check rain.exr --output build/rain-calibration.json
```

脚本检查场景路径、材质及纹理数量、相机、分辨率、光照参数、后端和参考图的采样状态。每种可见性分别对比 Raster、HybridRT 与路径追踪。在同一机位、同样曝光下，用线性 sRGB 计算亮度 Y，再取有效像素中位数。正的 `raster_minus_hybrid_ev` 表示 Raster 更亮。

漫反射对照保留两个模式都满足以下条件的位置。深度有效，透射小于 0.01，金属度小于 0.05，感知粗糙度至少 0.55，各 F0 分量不超过 0.08，发光分量不超过 0.00001。四个相邻像素也要满足条件，且相对深度变化小于 2%，法线点积大于 0.96。用参考亮度大于 0.00001 的样本，至少 64 个才记录 EV。该筛选用于降低边界和明显镜面材质对比较的影响，不能替代放置标准灰卡的标定。

`region_raw_mean_y` 是整个区域在各未降噪通道的平均线性亮度，`raw_mean_y` 只统计筛选后的区域。它们用于排查光照来源。EV 则使用各自的 Beauty EXR。Raster 取 TAA 前，HybridRT 取重建后，两者都在 Bloom 前。不能直接用分项平均值推算 Beauty 的中位数。

雨后版 75 张 EXR 的默认检查通过，最大合成相对 L1 为 0.02531%。两组 VB2 的直接光和合成都满足逐通道容差。硬件 Raster 和硬件 HybridRT 的合成分别有 6 和 2 个颜色分量超差，硬件 Raster 的直接光还有 3 个分量超差。完整 `--strict` 仍报告失败。

|区域|硬件 / VB2 有效像素数|硬件 Raster 减 HybridRT|VB2 Raster 减 HybridRT|
|---|---|---|---|
|背光路面|5206 / 5206|+0.226 EV|+0.228 EV|
|日照路面|953 / 962|+0.075 EV|+0.074 EV|
|石墙|139 / 139|+0.255 EV|+0.258 EV|
|咖啡厅|4 / 4|样本不足|样本不足|
|拱廊|6 / 5|样本不足|样本不足|

三个区域的跨光照差异均在建议的 0.3 EV 内。背光路面仍需重点校准。相对 256 spp 的参考图，硬件 Raster 亮 1.064 EV，硬件 HybridRT 亮 0.838 EV。该处筛选后的 Raster 间接漫反射均值为 0.00640，HybridRT 为 0.00471。统计整个路面框时，两者的间接镜面反射均值也从 0.00283 到 0.00173。下一轮需分开核对漫反射能量和积水反射，继续提高参考图采样数并检验收敛。

### 四组离屏短测

```powershell
$env:MGIP_FRONTIER_LIGHTING = (Resolve-Path build/rain-lighting).Path
python tests/render/frontier_bistro_budget.py build/MGIPViewer.exe build/west/west-cafe-rain.gltf build/rain-budget --seconds 10
```

`--seconds` 是每组的最短计时时间。复核已有数据时加 `--check-only`。各组独立启动，使用 32 帧预热、固定机位、原生 960 × 540、固定曝光、普通材质解析。HybridRT 每波瓣 2 个样本、3 次反弹。单独测试一组时对 Viewer 使用 `--benchmark-seconds N`、`--output` 和 `--hdr`。

Windows D3D12，RTX 5060 Ti，Bistro West 雨后版。每组按 120 帧整块完成，计入块末 GPU 排空。吞吐不含加载、预热、最终读回和窗口显示。GPU 时间跨度取图形队列上最早和最晚的有效渲染阶段时间戳，按微秒分桶，分位数采用最近秩。复用帧槽时读取已完成的样本，每组最后两帧未进入分位数。各阶段可能重叠，不能直接相加推算吞吐。

|组合|计时帧数|平均 fps|最慢块 fps|GPU P50 ms|P95 ms|P99 ms|
|---|---|---|---|---|---|---|
|Raster|1200|113.49|112.94|8.779|8.802|8.825|
|Raster + VB2|1080|96.27|96.20|10.347|10.470|10.493|
|HybridRT|240|22.98|22.97|43.485|43.618|43.689|
|HybridRT + VB2|240|22.49|22.49|44.424|44.577|44.597|

Raster 的 GBuffer 阶段由 3.178 ms 增至 VB2 的 4.743 ms。HybridRT 的 DiffuseGI 与 GGX 各约 16 ms，应优先评估两者的射线数、命中着色和时域复用。各组合的完整阶段分位数在 `budget.json`。短测尚未覆盖移动镜头、显存峰值、温度或一小时持续运行。

## 08　对照依据与范围
本页基于 dev_frontier 7bfdbd0 和 origin/dev_hmobile 99735fd。HMobile 只核对源码与场景文档，未在同设备进行画面对拍。本节记录改动前的测试配置。后续实测见各节。

Windows D3D12 · RTX 5060 Ti · Bistro West · 960 × 540 · scale 1 · 固定场景相机 · AgX · exposure 1 · pt_sky 0.3 · point_power 1。Raster 启用 TAA、GTAO、SSR 和 Bloom。HybridRT 为 2 samples、3 bounces、32 帧，基线配置屏蔽 Bloom。VB2 使用普通材质解析。参考图为 64 spp、4 bounces。未把这次静帧测试作为帧率验收。

[HMobile 材质、布光与时域](https://github.com/PhotonOvO/Opticks/blob/99735fdca66918f7b0473963437265a5b544ac06/docs/hmobile-quality.md#L62-L78)　[Frontier 渲染图](https://github.com/PhotonOvO/Opticks/blob/7bfdbd0bfbeb3b6e161b0d0a70bfd535a85689de/src/render/pipelines/FrontierPipeline.h#L69-L115)　[功能开关](https://github.com/PhotonOvO/Opticks/blob/7bfdbd0bfbeb3b6e161b0d0a70bfd535a85689de/src/integration/FeatureCatalog.cpp#L150-L155)　[DDGI 开关](https://github.com/PhotonOvO/Opticks/blob/7bfdbd0bfbeb3b6e161b0d0a70bfd535a85689de/src/integration/RenderHost.cpp#L151)　[VB2 材质解析](https://github.com/PhotonOvO/Opticks/blob/7bfdbd0bfbeb3b6e161b0d0a70bfd535a85689de/shaders/shader.frontier_vb.slang#L258)
