# UnicornEngine 架构设计文档（UE 5.9 双队列 RenderGraph + Next-Gen ReSTIR GI 完整实现版）

本目录包含基于当前代码库真实实现（`feat/ue59-restir-gi-pipeline`，36 个原子提交，**94 个契约化 Shader 零裸偏移违规**，**4/4 CTest 全绿**，**不含 Lumen、不含 3DGS**）全量重构的 **19 页离线可交互 HTML 架构设计文档**。

- **离线浏览入口**：直接在桌面或移动端浏览器打开 [`index.html`](./index.html)（零外部 CDN 依赖，支持深/浅色主题切换、章节实时检索与交互式 Canvas 管线拓扑仿真）。
- **核心架构特征**：
  1. **双硬件队列 (`Graphics` + `AsyncCompute`) 16 层 × 26 阶段 RenderGraph (`UE59_ReSTIRGI_26Stage.ugraph`)**：基于 Vulkan 1.3 Timeline Semaphore 自动推导 Fork-Join 与池化 `VkEvent` Split Barrier。
  2. **多视图持久线程 GPU-Driven & Nanite 虚拟几何管线**：单次 Dispatch MPMP 工作窃取 4 叉 DAG 遍历（单遍读取 BVH 同时产出主视图与 16K VSM 脏页阴影簇 `ViewMask`）、端到端 64-bit `VisBuffer64` 零 `MergeSW` 直融、24.8 亚像素 + `4×4` Sub-Tile Early-Hi-Z 软光栅、`8×8` Substrate 3-bit 材质拓扑与 8-bit 主材质 256 桶基数排序，以及 `.uasset v13` 尾部固化 128 KB LZ4 页偏移目录 + 后台双线程 POSIX `::pread()` 零全量内存流式上卡。
  3. **全链路 32B 漫反射/粗糙镜面 ReSTIR GI + 闭环 3 级联 32B SH1 SHARC 世界辐射缓存**：淘汰 64B 历史与 16B Cold 缓冲（利用逆矩阵寄存器即时重构 $x_1$），打通次级命中点 $O(1)$ SHARC 读取、Subgroup Wave 级同体素寄存器归约、4-Probe 置信度加权无锁 CAS 替换、32B SH1 L1 球谐微法线方向梯度、SVGF 方差引导 `0/1/2-SPP` 可变率初始追踪、1/4 棋盘格稀疏异步辐射度重验证与动态 M-Clamp、单赢家 3 步 Hi-Z 延迟可见性预筛，以及粗糙镜面 `K=2` GGX 半角雅可比空间复用 + 虚拟镜像反射点 `x_virt` 曲率自适应双运动向量时域蓄水池复用。

## 章节总目录（19 页）

| 编号 | 文件 | 核心内容覆盖 |
| :--- | :--- | :--- |
| `00` | [`index.html`](./index.html) | 架构总览、三套 `.ugraph`（26 阶段双队列 / 14 阶段光栅 / 5 阶段纯光追）交互拓扑图与全引擎 RDG Pass 总表 |
| `01` | [`01-Core.html`](./01-Core.html) | 左手 Z-Up (`1u=1cm`)、Reversed-Z、动态 Halton(2,3)、LP64/POSIX 兼容、`FTaskGraph`、`FThreadTimelineProfiler` |
| `02` | [`02-RHI-VulkanRHI.html`](./02-RHI-VulkanRHI.html) | Vulkan 1.3 双队列 (`Graphics` + `AsyncCompute`)、Timeline Semaphore、Split Barrier 池、免句柄内存查询、OOM 快照、Bindless Set 0/1、真 VMA 别名、双 BLAS + Refit、`WebGPURHI` 256B 对齐 |
| `03` | [`03-RenderCore.html`](./03-RenderCore.html) | 双/三线程模型、`FRDGBuilder` $O(E)$ 稀疏屏障与跨队列 Fork-Join 自动合成、确定性 Shader 缓存、`SharedGpuTypes.h` + `UE59ExtendedGpuTypes.h` 94-Shader 零违规契约 |
| `04` | [`04-AssetCore.html`](./04-AssetCore.html) | 10 阶段异步导入、UV/法线加权 DAG 简化、`.uasset v13` 128 KB LZ4 页偏移目录与 `pread` 流式解压、`DEVICE_LOCAL` `GPUSceneUpdateScatter` 与双屏障 Wave 自发光 CDF |
| `05` | [`05-Visibility.html`](./05-Visibility.html) | 两阶段实例 Hi-Z、多视图持久线程 MPMP DAG、128KB 虚拟页缺页回退、64-bit `VisBuffer64`、`4×4` Sub-Tile Early-Hi-Z 软光栅、`8×8` Substrate 分桶 + 8-bit 材质基数排序 |
| `06` | [`06-Shadows.html`](./06-Shadows.html) | 16K Virtual Shadow Maps (VSM)、Phase 1 Hi-Z 后 `AsyncCompute` 并发提前标记阴影页、`VSMPhysicalPageRaster` 32-bit 原子微簇软光栅 + 大簇间接绘制、PCSS、屏幕接触阴影与 4 级 CSM |
| `07` | [`07-DeferredLighting.html`](./07-DeferredLighting.html) | UE 5.9 `MegaLightsPass` 随机直接光 RIS + 时空降噪、3-bit `Substrate` 分层材质算子、`groupshared` `ClusterLightCull` (`16×9×24`) |
| `08` | [`08-GlobalIllumination.html`](./08-GlobalIllumination.html) | 全链路 32B Hot ReSTIR GI（零 Cold）、3 级联 Wave 归约 + CAS 替换 + `32B SH1` 球谐方向梯度 SHARC、SVGF 方差引导 `0/1/2-SPP`、1/4 棋盘格异步重验证、单赢家 3 步 Hi-Z 预筛、Bayer 联合双边上采样、DDGI/SSGI |
| `09` | [`09-GIDenoiser.html`](./09-GIDenoiser.html) | 前置去调制 `SVGF`（含向下一帧 ReSTIR Initial 的 `HistoryMoments` 方差闭环反馈）、`ReLAX`、`Bilateral` 与 `DLRR` 互斥耦合 |
| `10` | [`10-LightingComposite.html`](./10-LightingComposite.html) | 粗糙镜面 32B Specular ReSTIR（共享 SHARC 尾跳 + `K=2` GGX 半角雅可比空间复用 + 虚拟反射点 `x_virt` 曲率自适应双 MV 时域蓄水池）、动态八面体天空 IBL 与 Split-Sum 合成 |
| `11` | [`11-DeferredDecal.html`](./11-DeferredDecal.html) | OBB 投影体积反投影贴花、法线夹角防拉伸衰减、4 种混合模式与纯光追原位评估 |
| `12` | [`12-SkyAndCloud.html`](./12-SkyAndCloud.html) | UE 5.9 Hillaire 物理大气双预计算 LUT（`TransmittanceLUT` + `SkyViewLUT` 异步更新）、24 步 FBM 体积云与指数空气透视雾 |
| `13` | [`13-Translucency.html`](./13-Translucency.html) | `SortedForward` 从远到近排序前向透明 PBR、IOR 菲涅尔与 Beer-Lambert 指数体积吸收 |
| `14` | [`14-ParticleAndBillboard.html`](./14-ParticleAndBillboard.html) | RDG 全追踪 `AsyncCompute` GPU 粒子仿真（Burst / Ribbon）与软粒子深度淡出公告牌 |
| `15` | [`15-SkeletalSkinning-Vegetation.html`](./15-SkeletalSkinning-Vegetation.html) | 4-Bone LBS + 稀疏 MorphTarget、半边 1-Ring 无原子切线重算、独立 `AsyncCompute` 闭式阻尼谐振子物理风场 `DynamicWindPass` |
| `16` | [`16-PostProcess-Engine-Editor.html`](./16-PostProcess-Engine-Editor.html) | 紧凑线性 `AlphaGuide` `TSRPass`、NGX DLSS 4 / DLRR、256 桶对数直方图自动曝光、AMD SPD 单遍泛光、薄透镜聚散 DoF、一等 `ToneMappingACES.slang`、通用运行时与 Suzu UI 编辑器 |
| `17` | [`17-Export-Profiler-QA.html`](./17-Export-Profiler-QA.html) | 双队列硬件校准时间轴剖析器、`VK_EXT_memory_budget` + 免句柄显存监控、跨平台导出诚实状态矩阵、94-Shader 契约与 4/4 CTest 门禁 |
| `18` | [`18-PathTracing.html`](./18-PathTracing.html) | 零光栅化 `PathTracing.ugraph`、32B `FPackedMaterialClosestHitPayload`、`ReSTIR PT`（GRIS + PSR）、单向 PT、渐进累积与 `ReBLUR / SVGF / DLRR` |
