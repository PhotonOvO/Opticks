# Opticks 高画质 60 FPS 进展 · 2026-12-26

**iPad M4 的 P5 已通过短测与一小时帧率验收。** 同一安装连续三轮 30 秒通过帧率、GPU 与画质配置检查。每轮 1801 个实际呈现样本，59.999 FPS、1% low 59.998、零丢帧、无超长间隔、温度最大 Nominal。GPU 与 Tile 覆盖至少 99.94%。内存单列，三轮运行期峰值为 1180.3–1183.8 MiB，均未通过 1 GiB。

## 一小时连续验收

2026-12-26 18:54:38 启动同一 P5 Release，固定 1280×720 → 1920×1080 MetalFX，保留 HUD、骨骼动画、多灯、硬件 DDGI 和多次反弹。沿用 compact 静态几何，未启用动态分辨率、插帧或 meshlet。全程实际呈现计时 3600.000518 秒，包含约 30 次完整 120 秒相机循环。

|同一份 CSV 的区间|平均 FPS|1% low|最差连续 600 间隔 FPS|GPU span P99 ms|Tile 均值 / P99 ms|丢帧|
|---|---:|---:|---:|---:|---:|---:|
|前 120 秒|59.999|59.998|59.998|13.756|4.230 / 5.497|0|
|前 600 秒|59.999|59.998|59.998|13.756|4.309 / 5.556|0|
|全程|59.999|59.998|59.998|13.742|4.283 / 5.556|0|

首次呈现前有 3 个 drawable 未显示，首次呈现后记录 215999 行、215998 个间隔，最长 16.6834 ms，末十分钟 60.000 FPS。温度最高为 Nominal。每行均有硬件探针调度、MetalFX 写入与蒙皮提交，GPU 计时覆盖 100%。首三次剔除耗时 0.162 / 0.022 / 0.020 ms，Tile 为 6.755 / 3.386 / 3.330 ms。相机移动和诊断片段另行检查，长测未录屏。

**内存未通过。** 三段严格报告的唯一失败项均为 `runtime_memory`。含加载峰值 1496.7 MiB，5 秒后采样峰值 1335.8 MiB，结束时 1308.3 MiB。首圈剔除加载 5 秒后进程占用中位数 1179.8 MiB，第 30 圈 1306.1 MiB。同期 Metal 分配中位数为 571.4 MiB。需进一步定位每圈约 4.3 MiB 的增长，单凭这两项无法确定分配来源。

本机记录在 `build/hmobile60/runs/ipad-m4-P5-soak-20261226-185438/`。写完后独立取回两次，文件字节一致。使用完整 hmobile.csv，未拼接中途传输的部分文件。SHA-256 为 `b4407864fcb0f6cf76293d4af3f79a3dc0ecdf152a8ddd35fa1705b0d4a3cd8d`。复核命令保留内存失败退出码。

```sh
run=build/hmobile60/runs/ipad-m4-P5-soak-20261226-185438
python3 -B tools/hmobile_prefix.py "$run/hmobile.csv"
python3 -B tools/hmobile_report.py --720p --sustained "$run/hmobile.csv"
```

## iPad Pro 11-inch M4 独立短测 · 2026-12-26

iPad16,3，iPadOS 27.3.1。按最新要求单列内存，不修改严格报告，不与 iPhone 合并。下表目录统一为 `build/hmobile60/runs/ipad-m4-版本-route-20261226-时分秒/`，各轮有 commands.txt、manifest.sha、short.csv、report.txt，确认两次复制字节一致且不等于上轮。以 short.csv 及 report.txt 为准，旧 timeline 可能把延迟读回的样本错误映射到显示行。用 `python3 -B build/hmobile60/ipad_summary.py` 重算。

|目录（省略 ipad-m4- 和 -route-20261226）|FPS / 1% low / 最差 600 间隔 FPS|最长间隔 ms / 起始秒|GPU P99 / Tile 均值 / P99 ms|5 秒后 / 含加载 MiB|严格报告失败项|
|---|---|---|---|---|---|
|A0-183637|59.998 / 59.998 / 59.998|16.667 / 0.050|13.757 / 4.003 / 5.140|1197.5 / 1517.1|runtime_memory|
|A1-183759|59.965 / 56.840 / 59.898|33.334 / 0.000|13.725 / 3.914 / 4.950|1190.8 / 1510.8|low, stalls, runtime_memory|
|M1-183843|59.965 / 56.840 / 59.899|33.334 / 0.000|13.746 / 4.037 / 5.242|1289.5 / 1904.1|low, runtime_memory|
|M1-183927|59.965 / 56.839 / 59.899|33.334 / 0.000|13.821 / 4.043 / 5.332|1193.6 / 1904.1|low, runtime_memory|
|A1-184008|59.965 / 56.840 / 59.899|33.334 / 0.000|13.909 / 4.084 / 5.199|1190.9 / 1508.9|low, runtime_memory|
|A1-184052|59.965 / 56.840 / 59.899|33.334 / 0.000|14.208 / 3.741 / 5.205|1190.9 / 1511.6|low, runtime_memory|
|P1-184139|59.965 / 56.840 / 59.899|33.334 / 0.000|14.372 / 3.966 / 5.221|1191.7 / 1507.9|low, runtime_memory|
|P1-184223|59.999 / 59.998 / 59.999|16.667 / 29.167|13.912 / 4.010 / 5.215|1190.9 / 1508.0|runtime_memory|
|P1-184302|59.966 / 56.840 / 59.899|33.334 / 0.000|13.595 / 3.795 / 4.835|1191.6 / 1508.2|low, runtime_memory|
|P3-184408|59.999 / 59.998 / 59.999|16.667 / 1.917|15.374 / 4.290 / 5.644|1191.3 / 1509.0|runtime_memory|
|P3-184451|60.007 / 59.998 / 59.999|16.667 / 2.829|14.344 / 4.047 / 5.150|1191.5 / 1508.9|runtime_memory|
|P3-184531|59.957 / 56.102 / 59.874|37.501 / 0.000|15.382 / 4.279 / 5.655|1191.2 / 1506.6|low, stalls, runtime_memory|
|P4-184646|59.999 / 59.998 / 59.998|16.668 / 0.667|13.858 / 3.985 / 5.305|1190.9 / 1511.4|runtime_memory|
|P4-184730|60.007 / 59.998 / 59.999|16.667 / 13.563|13.978 / 3.869 / 5.080|1190.2 / 1512.3|runtime_memory|
|P4-184809|59.999 / 59.998 / 59.999|16.667 / 5.467|13.765 / 4.005 / 5.334|1192.3 / 1510.1|runtime_memory|
|P5-184855|59.999 / 59.998 / 59.999|16.667 / 27.984|15.375 / 4.282 / 5.649|1183.8 / 1499.9|runtime_memory|
|P5-184938|59.999 / 59.998 / 59.999|16.667 / 19.150|15.307 / 4.304 / 5.652|1180.8 / 1498.3|runtime_memory|
|P5-185017|59.999 / 59.998 / 59.999|16.667 / 7.433|15.356 / 4.244 / 5.650|1180.3 / 1498.1|runtime_memory|

A1/M1/M1/A1 的运行期峰值配对差为 +98.7 / +2.7 MiB，含加载峰值差 +393.3 / +395.2 MiB，M1 未保留。A1 三轮都在第一个间隔达到约 33.334 ms。P1 将前两帧一起排队，未能连续通过，已撤回。VM 诊断包仅构建，未安装。P2 从加载开始用 CADisplayLink 请求固定 60 Hz。P3 在 P2 上增加 issued、undisplayed、startup_builds、profile_frame、profile_slot，未改计时起点或验收阈值。P2/start.patch 和 P3/trace.patch 按顺序应用于 A1。

正式参数为 `--balanced --720p --short --compact-scene`，无控制台附加、抓帧、录屏或验证层操作，默认分 Pass HUD。A1 和 P3 光照及 ICB G-buffer 生成代码一致。场景与原包逐文件相同，包含 1 方向、100 点、31 聚光和 120 秒相机。逐行检查固定 1280×720 → 1920×1080、Tile、MetalFX 写入、硬件探针调度、32 探针、多次反弹、蒙皮提交、专用光照、compact、无动态分辨率、无 meshlet 或 opaque Hi-Z。亮度及供电未独立测量。画面层面的光源贡献、首帧几何、阴影、舞蹈接触和时域质量未通过本轮 CSV 验证。

加载 future 未完成时 tick 直接返回，完成后先 upload 并 waitForIdle，再创建记录与提交。FrameExecutor::prepare 在复用槽时调用 resolveCompletedSlot。profile_serial=1 对应首次提交的 DDGI 和 TLAS 阶段，不能直接归给读取该样本时的呈现行。前三个 GPU 样本的 Culling 未获有效时长，Tile 显著偏短，从第四个样本才出现常规 Tile 成本。仅据计时不能判定前几帧的场景是否完整，需要独立检查首批画面。未丢弃已呈现的首帧或裁剪区间。

P3 的前两轮满足帧率门槛，第三轮第一个间隔为 37.501 ms。P4 加 80 ms 固定偏移后，三轮均从 issued=5 才第一次显示，未显示的前四个提交不能视为画质通过，未测得首环姿态连续性，不保留固定延迟或第二条 CADisplayLink。

P5 取 A1 加 P3/trace.patch 和 P5/start.patch。开场问题源于 FrameRecording.cpp 在 prepareFrameRecording 首次分配各槽的间接绘制与计数缓冲之前就发布了句柄。Apple Tile 改为在分配后、记录剔除之前发布，每槽仍只发布一次。P5 首轮前三个 Culling 为 0.151 / 0.022 / 0.021 ms，Tile 为 6.369 / 3.341 / 3.305 ms。第一轮首显 issued=4，第二轮为 3。首条呈现各包含一次启动 TLAS 构建。加载中没有主动提交空场景，首帧之前未显示的 drawable 单独计数。头三次 Tile 异常只在修复前出现。无新增 GPU 等待、读回、固定呈现延迟或帧率计时豁免。

第三轮首显 issued=4。三轮已用本机 `python3 -B build/hmobile60/verify_ipad.py P5` 校验 5403 行、提交与快照差 3、槽序、首显、版本及画质配置。P5 清单 SHA-256 为 `bc02e48d69eaee118ec84a1383681ac77943044b1e8dbad3984160be632258ae`，归档在 `build/hmobile60/runs/P5/Opticks.app`。本机已设置设备环境变量时用 `python3 -B build/hmobile60/ipad_short.py P5 route` 复测。长测沿用当前安装和 HUD，用 `xcrun devicectl device process launch --device "$IPAD_TEST_UDID" --terminate-existing org.opticks.HMobileSoak --balanced --720p --soak --compact-scene`。单独取回新 Documents/hmobile.csv，先验前缀再验全程。

## P5 画面证据

本机 `build/hmobile60/runs/ipad-m4-P5-*` 下的独立采集与计时分开。街角的 `lighting-compact-20261226-185120` 使用同机位与固定曝光。MetalFX 的线性 RGB 输出中，去掉局部光的平均绝对差为 0.05555，完整路径重复时为 0.00967，聚簇与遍历全灯为 0.00098。后两张仍有局部差异，时序累积和诊断模式切换都会影响数据。右侧系统 HUD 写入了 BGRA 画面，计算贡献时使用 HUD 之前的浮点输出。

`clip-opening-compact-20261226-185144` 和 `clip-25-compact-20261226-185252` 各 60 帧。复查开场与结尾样帧，可见舞蹈角色、脚下阴影、彩灯、受光窗户和窄街。HUD 显示 MetalFX 输入 1280×720，输出 1920×1080。120 帧 RGBA16F 的 RGB 均为有限数。相邻帧线性 RGB 平均绝对差范围为 0.02165–0.02607 和 0.00423–0.00559，仅作为突变诊断。片段先积累 32 帧历史，无法据此验证首次显示前的内容。运动中远处招牌和窗框仍偏软。

## 早期 iPhone 记录（设备切换前）


**未通过验收。** 暂时保留原公司签名 A0 为性能对照。目标 iPhone 18 Pro Max（iOS 27.2）在 CoreDevice 中为 unavailable。未安装新包，未用在线 iPad 替代。没有新增实机成绩、新捕获或画质结论。当前不能进入长测。

## 本机留档

起点 HEAD 为 `5d03d39e7e630d1f4dee9b99600030b8cbe4593d`。以下路径相对 `build/hmobile60/runs/`。A0 保存工作树 status、start.patch、CMakeCache.txt、原公司包副本与 files.sha。实际源资源根目录为 `../Opticks/OpticksAgent/resources`。沿用 GLTF_Bistro_ML 的 BistroDance ASTC 512 及舞蹈，Scene 与原包逐文件一致。camera.bin 为 144000 字节，SHA-256 为 `e3f54d1753176fe5347ea3061f2ed206c604f12007c28101258d74b9a43c8a21`。未改原包或源资源。

使用 build/ios60、Release、HMobileSoak、Apple Tile、MetalFX、静态场景、GPU 蒙皮和动态角色阴影。运行参数固定为 `--balanced --720p --short --compact-scene`。下表哈希为包内文件 SHA-256 清单按 C locale 排序后的 SHA-256 前 16 位。各目录留存完整清单。复签脚本在本机 build/hmobile60/sign.sh。原包 ID 为 org.opticks.HMobileSoak，显示名 Opticks。签名材料和设备记录只存本机。

|包|清单摘要|变化及判定|
|---|---|---|
|A0|1aabb79f6d4f4df4|原包，优先复测|
|D0|b07a0b2c066fe8ab|仅移除法线方向 DDGI 查询，保留反射方向和探针更新。仅供成本诊断，禁止验收|
|Q0|484be2169381778a|首次 quad 编译，独立实验|
|A1|10c94a6a6d1e7f33|默认禁用共享。统一长短测 HUD，另增离线画质采集入口|
|Q1|2a089275ff2778e3|相对 A1 只打开 HMOBILE_QUAD_DIFFUSE，用于配对画质和性能检查|
|M1|2147eca3b734b54d|相对 A1 只提前释放 GltfModel 解码数组，未合入默认版|

D0/diffuse.patch 和 Q0/quad.patch 相对起点。A1 基于 Q0 关闭头文件宏，另加 A1/measure.patch。M1/memory.patch 与 Q1/enable.patch 分别相对 A1。使用各目录 build.sh，随后按 build/hmobile60/variant.sh 复制和复签到新目录。原有工作树差异保持，实验默认关闭。

A1 复建后将生成的 shader.light_gpu_driven.slang.metal 和 shader.gbuffer.slang.icb.metal 与首次 A1 归档逐字节对比，均一致。Q1 的相应输出有 9 次 quad_shuffle 和 drawIndex 上限判断。六个包均按清单复核。资源文件有 1 个方向光、100 个点光、31 个聚光，实机上传及点亮数量还要复查。343 张 ASTC 中 ml004.mobile.ktx2 为 640×640，其他最长边不超过 512。原脚本按 mip 级数筛选，非二次幂尺寸可超出名义上限。本轮保留原包数据，未缩小这张贴图。

## 历史数据复算

在仓库根目录执行下列命令，第二轮换成 cellroute2。输出文件必须新建。固定镜头 hold25.csv 较早，缺少 production_lighting，只跑普通报告。

```sh
python3 -B tools/hmobile_report.py --720p --sustained --short build/cellroute.csv
python3 -B tools/hmobile_timeline.py build/cellroute.csv /tmp/cellroute-aligned.csv
python3 -B -m unittest discover -s tests -p 'test_hmobile*.py'
```

两轮均 1800 间隔、60 FPS、1% low 59.999、零丢帧。GPU 和 Tile 各 1799/1801，覆盖 99.89%。序号从 1 连续递增，快照均晚两行。以序号估算源行，保留观测时间，遇到丢帧或缺号就仅按观测时间统计。缺少提交时的相机时间戳，不能精确定位到动画姿态。GPU span 不含最终呈现，record 含等待。

|历史数据|GPU P99 ms|Tile 均值 / P99 ms|最慢约 1% 时间范围 s|尾部中位数 span / Tile / DDGI / record ms|5 秒后 / 含加载 MiB|
|---|---:|---:|---|---|---|
|cellroute|16.036|5.117 / 6.988|19.83–29.78|16.355 / 6.759 / 3.010 / 5.060|1021.2 / 1336.9|
|cellroute2|16.315|5.110 / 7.021|20.02–29.27|17.052 / 6.949 / 3.210 / 4.166|1021.0 / 1337.0|

两轮严格报告均 FAIL gpu，全生命周期内存另行失败。旧 hold25 首末 5 秒中位数，Tile 3.799 → 6.745，DDGI 1.870 → 2.929，span 9.070 → 15.210，record 4.556 → 4.550 ms。温度记录为 Nominal。未取得本轮频率、带宽、线程调度或物理内存趋势，不能据此归因。

## 实验与风险

- 既有 build/trace25/cell.gputrace 的 cell-serial.txt 显示低档串行 Tile 6.9143 ms，片元占用率 26.41%，光照 3019 条静态指令、1690 FP32、38 纹理读取、75 分支、111 临时寄存器、零溢出。旧 lowvalue.txt 中 finalColor 的 432 字节溢出单独排查。回放不能代表实时运行。
- Q 只共享低频漫反射。MDI 的 drawIndex 对应单一材质。四个 FP16 通道各保留原深度字节并借高 3 位编码 drawIndex+1。非 MDI 和超过 4094 的索引标为 0，逐像素处理。Q0/tag.py 已穷举每通道 2048 值及 65536 个索引。四个 lane 要求有效、同非零标签、与首像素法线点积大于 0.998、法向偏移小于 0.002 且距离小于 0.05 场景单位。辅助 lane、天空和越界都否决共享。生成 MSL 检查了 9 次 quad_shuffle，均在天空返回前，探针结果初始化后统一广播。反射保留逐像素。仍须验证覆盖率、材质边界、漏光、时域稳定性和实际吞吐。
- 加载时 SceneAssetBuilder 已复制交错顶点和纹理，原解码数组仍跨越去重、LOD 和上传计划阶段。M1 仅缩短此 CPU 数据生命周期。纹理暂存仍由提交完成点回收，BLAS 临时资源和压缩结果在压缩期重叠。尚无证据区分各阶段的峰值，未提前释放在途 GPU 资源。

## 旧画面与分解

`python3 -B tools/hmobile_tile_profile.py --heavy build/heavy25.csv` 得到旧版完整 / 重复 3.793 / 4.039 ms，关闭双向探针解析 2.290 ms，仅漫反射探针视图 2.557 ms，基础色 2.317 ms。各阶段含几何及不同的着色路径，不能相减推算当前漫反射占比，D0 仍需实测。

`python3 -B tools/hmobile_compare.py build/cellframes` 全屏 RGB 绝对差均值以 8 位码值计，完整光照与去掉局部光为 24.945，完整与重复为 6.582，聚簇与全灯遍历为 0.328。后者 P99 为 4，最大差 154 出现在 (1631,287)。原始线性 MetalFX 数据也有局部大差异，见 A0/lighting.csv。诊断视图切换和时域累积会改变画面。可确认旧画面有局部光贡献，不能据此排除漏光或验证 Q1。

## iPhone 恢复顺序（历史计划）

1. 记录供电、亮度、热状态，核对开发者模式与解锁状态。仅在目标在线时运行下列本机脚本。它先验证签名和文件清单，保留启动前文件，等待新 CSV 满 30 秒并连续两次读到相同字节。每次更换版本加 --install。脚本只在本机，尚未跑通设备端。当前重复检查均停在连接，未触发安装。

```sh
python3 -B build/hmobile60/short.py A0 route --install
python3 -B build/hmobile60/short.py A0 hold
python3 -B build/hmobile60/short.py A0 actor
python3 -B build/hmobile60/short.py A0 full
python3 -B build/hmobile60/short.py A0 nohud
```

2. 另用固定 25 秒机位抓帧，检查 fragmentHdrMain、finalColor、CS_UpdateDistance、CS_TraceRays 及 MetalFX 编码。以同源重建基准 A1 和 D0 在短测模式比较，先核对 A0/A1 短测一致性。D0 仅用于诊断。Q1 和 M1 分开与 A1 做 A/B/B/A，后续按两组差值、A 自身漂移及其他 Pass 决定是否保留。未实测前不升级默认版本。
3. 在 A1 与 Q1 上分别用 `--balanced --720p --compact-scene` 加 `--lighting`、`--clip-opening` 或 `--clip-25`，完整几何参考去掉 compact 参数。每次独立保存 Documents/lighting 及启动记录。片段模式预热 32 帧，按 1/60 秒步进相机和舞蹈，同步读回连续 60 帧，每段约 1.39 GiB。每次确认全部文件属于本轮。用 `python3 -B tools/hmobile_compare.py A目录 B目录 --clip 25` 比对全屏 BGRA、线性 RGBA16F 及相邻帧差值变化。逐帧复查舞蹈脚底、道路、灯具、阴影、高光、招牌、树叶及拖影。捕获和读回不能用于计时。
4. 同版同 HUD 路线连续三次严格通过后再启动独立长测。`python3 -B tools/hmobile_prefix.py hmobile.csv` 对同一份数据的前 120 秒及 600 秒分别检查实际时长和全部严格指标。最终仍须执行 `python3 -B tools/hmobile_report.py --720p --sustained hmobile.csv`，另核实含加载峰值和画质。当前新短测通过次数 0，长测未开始。
