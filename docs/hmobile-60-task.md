# HMobile 高画质稳定 60 FPS 长任务

在当前工作区持续实现、真机测试和筛选渲染改动，交付能复现的 Opticks Release 包、源码、画质对照和连续 3600 秒报告。当前验收设备为 iPad Pro 11 英寸 M4。iPhone 18 Pro Max 的历史结果单列。先短测，再长测。30 秒达标不代表一小时稳定。

当前目标按帧率和画质验收。保留严格模式的完整输出，若唯一失败项为 `runtime_memory`，可继续验证帧率，报告中仍须明确标注 1 GiB 未达标。其他失败均须排查并复测。保留从第一帧实际呈现起的所有间隔，区分启动和持续阶段的原因。用同一路线时段跨轮比较，结合 GPU 采样序号检查读回滞后，避免把不同镜头负载或 CPU 等待误算成着色成本。

## 起点与约束

从当前工作树接续。先记录 HEAD、已有差异、资源版本、构建参数和安装包哈希，保护已有未提交修改。只撤销本轮自己的失败实验。沿用 build/ios60、现有公司签名的 build/company/Opticks.app 和 org.opticks.HMobileSoak，核对签名与设备后安装。所有产品显示名用 Opticks。证书、描述文件、设备标识和捕获文件留在本机，不提交、不外发。

- 只读使用 ../Opticks/resources 下 GLTF_Bistro_ML，若实际在 ../Opticks/OpticksAgent/resources 则记录解析路径。禁用 out 目录素材和 Sponza。保留 camera.bin 的 120 秒路线。
- 固定 1280×720 → 1920×1080，TileDeferred 与 MetalFX 时序重建逐帧运行。禁用动态分辨率、插帧、meshlet 和 opaque Hi-Z。保留低开销分 Pass HUD，正式测量保持同一 HUD 状态。
- 保留太阳、100 点光、31 聚光、分簇光照、CSM、材质 AO、硬件 DDGI 每帧预算 32 与多次反弹、MobileRenderer 同款舞蹈角色。当前 ASTC 512 与 compact 静态几何作为性能对照。另存去掉 --compact-scene 的完整几何参考，关注道路、灯具轮廓。不得继续靠削减内容达标。

本机已有两轮短测。下表单位为 ms，内存为 MiB。

|build 下记录|FPS|丢帧|Tile 均值 / P99|整帧 GPU span P99|5 秒后采样峰值 / 含加载峰值|
|---|---:|---:|---:|---:|---:|
|cellroute.csv|60|0|5.117 / 6.988|16.036|1021.2 / 1336.9|
|cellroute2.csv|60|0|5.110 / 7.021|16.315|1021.0 / 1337.0|

两轮均未通过 GPU 门槛。阅读 build/trace25 下 analysis.md、specialization.md、cells.md 和对应捕获。早期第 25 秒回放 Tile 约 61%，fragmentHdrMain 约 40%，opaque fragment 约 15%。这些比例随版本、机位与性能档变化，不能直接乘到最新真机时间。已有 FP32 专用路径、四探针插值和 cell 空间优化。不要无依据重复 FP16 BRDF、降低各向异性或复用粗糙反射的失败实验。

## 执行顺序

1. 复测当前 A，按路线时间对齐 GPU 尾部帧、Tile、DDGI、CPU、温度与内存。用 --hold-25 固定重机位对比首尾 5 秒，另测 --actor-view。先确认计时覆盖和成本归属。不能仅据后段变慢断定降频或内存瓶颈。
2. 首攻 TileDeferred。用新捕获核对 fragmentHdrMain 的纹理访问、FP32、临时寄存器、占用率和分支。先定位 DDGI 漫反射占比，再尝试独立开关的 2×2 quad 共享低频漫反射。只在同材质、法线相近且共面时共享，边缘逐像素回退，镜面独立。确保跨 lane 读取在一致控制流下执行且数据有效，覆盖天空、辅助 lane 与屏幕边界。若收益不足或漏光，撤掉实验，转查灯列表、阴影采样和 G-buffer 带宽。Tile 均值 4 ms、P99 6 ms 作为探索目标。
3. 按新数据重排后续实验。独立检查 finalColor 寄存器溢出、DDGI 距离更新与射线开销。针对加载峰值排查纹理解码、上传暂存、BLAS 构建临时资源重叠，按 GPU 完成点释放，检查常驻内存是否随路线循环增长。
4. 每轮只改一个变量。固定设备、系统、亮度、供电、热状态、相机、编译和 HUD，按 A/B/B/A 交替。记录两次配对差值和原始结果。收益须可重复并超过 A 自身波动，检查整帧尾延迟和其他 Pass 是否回退。无结论则重测或换假设，保留最佳已验证版本。捕获、验证层、录屏和控制台附加只用于诊断。
5. 独立留存同帧截图和运动片段。查开场舞蹈与脚底接触、25 秒阴影交界、多灯高光、招牌细节、树叶闪烁、运动遮挡后的拖影与漏光。用光照分解检查局部光贡献，用 Metal 捕获核对 MetalFX 编码和输出。HUD 每 Pass 可读且无新增同步读回，单独用 --no-hud 核实开销。画质回退即淘汰。短测有余量后优先恢复可见轮廓，每次画质提升重新过关。

## 验收与接续

按 [iOS 测试手册](hmobile-ios-60.md) 构建。以下命令在已安装对应版本后执行，每轮使用新的 RUN 目录。等待本轮写完并核实时间与样本，避免读到上轮 CSV。

```sh
mkdir -p "$RUN"
xcrun devicectl device process launch --device "$DEVICE_ID" --terminate-existing org.opticks.HMobileSoak --balanced --720p --short --compact-scene
# 等待场景加载、30 秒采集及文件关闭后再复制
xcrun devicectl device copy from --device "$DEVICE_ID" --domain-type appDataContainer --domain-identifier org.opticks.HMobileSoak --source Documents/short.csv --destination "$RUN/short.csv"
python3 -B tools/hmobile_report.py --720p --sustained --short "$RUN/short.csv"
```

- 同版移动路线连续三次 30 秒严格通过，含热机复跑。再检查完整 120 秒路线和连续 10 分钟热稳定性。可用同一次长测的前两分钟与前十分钟分段复核，逐段重算指标并核实实际时长，不能将短测拼接。
- 最终用 --soak 替换 --short，取 Documents/hmobile.csv，报告去掉 --short。要求连续至少 3600 秒，全程、末十分钟及任意连续 600 个呈现间隔均至少 59.5 FPS，1% low ≥58，超过 33.33 ms 占比 <0.01%，零丢帧，无 Critical。GPU span P99 ≤16 ms，GPU 与 Tile 覆盖均 ≥99%。保留原有 TLAS、硬件追踪和 MetalFX 写入检查。检查所有画质证据后再签收。
- 内存按 1 GiB 即 1024 MiB 计算。严格模式要求首帧 5 秒后采样均低于此值。另列含加载历史峰值，目标同样低于 1 GiB。超出时明确标注全生命周期内存未达标，不能用运行期数据替代。
- 每轮存 build/hmobile60/runs/<版本-轮次>/，含命令、补丁、包哈希、原始 CSV、报告和画面对照。维护 docs/hmobile-60-progress.md，记录当前最佳版本、失败假设、证据路径、下一步和阻塞项。每个阶段汇报一次。设备断开时继续离线分析、构建和测试，恢复后从最近未完成的真机步骤接续。任何缺失数据都标为未验证。
