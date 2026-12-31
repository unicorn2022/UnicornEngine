<p align="center">
  <img src="Content/Engine/Branding/UnicornAppIcon.png" alt="UnicornEngine Logo" width="140" />
</p>

<h1 align="center">UnicornEngine</h1>

<p align="center">
  基于 <b>C++20</b> 与 <b>Vulkan 1.3+</b> 的现代化模块化实时渲染引擎（参考 UE 架构与命名规范）
</p>

---

## 核心特性

- **三线程渲染架构与剖析**：`GameThread` / `RenderThread`（双缓冲 Linear Arena 命令流 + `FenceRing`）/ `RHIThread` 流水线并行 + 帧槽位背压、零阻塞 GPU-Driven Cluster 剔除统计与可视化三线程时间轴剖析面板
- **Vulkan 1.3+ 现代化 RHI**：Dynamic Rendering、Synchronization2、Timeline Semaphores、Bindless `Set 0`（槽位 GPU 完成回收）、Per-Frame AS `Set 1`、BDA、VMA；`WebGPURHI` 当前为 `[Device/Resource + Clear/Copy Replay Only — 完整 SPIR-V→WGSL 绘制/计算管线回放待实现]`
- **双语言 Shader 系统与契约化**：`HLSL`（`.usf`/`.ush` + DXC 主力）与 `Slang`（`.slang` 一等扩展，如 `ToneMappingACES.slang`）双兼容，全仓 0 裸字节偏移违规（`scripts/tools/check_shader_contracts.py`），统一产出 SPIR-V、反射、缓存与 M18 离线预编译 `Shaders/Compiled/*.spv`
- **两阶段 2×2 渲染管线与 64B PBR 材质**：Visibility（`Forward` / `GPU-Driven Two-Pass Hi-Z` Meshlet 级剔除）+ Deferred Shading（`Standard` / `Clustered 16×9×24`）+ 64B `FGPUMaterialData`（切线空间法线贴图与多散射 BRDF 能量补偿）
- **实时阴影系统**：4 级 CSM 级联阴影（`4096` 图集 + 级联混合 PCF）+ 按需分配的 `2048×2048` 局部点光源 360° 阴影图集（每盏光源独立开关，最多 8 盏同时投射阴影）
- **全局光照与超分/降噪框架**：默认 **ReSTIR GI**（硬件 `VK_KHR_ray_query` + 自发光三角形功率加权 NEE+MIS + 多反弹反馈 + Pairwise MIS）、**SSGI**、**DDGI Probe Volume**（硬件光追/体素回退）与 **Hybrid**；独立可切换 `SVGF / ReLAX / Bilateral` 降噪器及 `TAA`（`DLSS-SR / DLRR` 当前为 `[Fallback Stub，未链接真实 NGX SDK，当前自动回退至 TAA/SVGF，真实现见 docs/开发计划/04-开发计划.md M22-1]`）
- **跨平台游戏导出与打包（M18）**：**Windows `.exe` 独立发布包**已验收（脱离源码与 Vulkan SDK 直接运行）；Android 导出当前 `[仅 Gradle/NDK 工程模板，未实现 APK 编译，真实现见 docs/开发计划/04-开发计划.md M22-2]`；Web 导出当前 `[静态网格 WebGPU 预览页导出，非引擎 WASM 运行时，真实现见 docs/开发计划/04-开发计划.md M22-4]`。提供编辑器 `文件 → 导出游戏...` 弹窗与无头 CLI
- **大气云与 GPU 粒子（M6-1）**：Rayleigh/Mie 物理大气散射 + 24 步 FBM 体积云光线步进与轻度空气透视雾；Compute Shader 驱动持久化 GPU 粒子（浮尘/火烬）+ 软粒子加法混合公告牌
- **双模式与全面中文化**：`UnicornEngine Editor`（ImGui Docking + Windows Per-Monitor V2 高分屏原生缩放 + 中英切换）与独立 `UnicornGame` 模式
- **Falcor 风格可视化特效图**：固定 11 阶段拓扑 + 右键热切换实现/空实现置灰直通 + `Ctrl + 鼠标悬停` 资源/显存详情浮窗 + 输出引脚点击预览
- **场景图、3D Gizmo 与动画序列**：层级场景节点树（增删/复制/拖拽重挂父子）、每节点绑定 `FTransformComponent` 与视口 3D Gizmo（移动/旋转/缩放）、上下文属性检视器、可视化 **Sequencer 时间轴**（位置/旋转/缩放关键帧、线性/平滑/阶跃插值、拖拽改时、自动插帧、`.useq` 存取）

## 克隆与场景库（Submodule）

主引擎仓库已将大体积测试场景剥离至独立仓库 [UnicornEngineScene](https://github.com/unicorn2022/UnicornEngineScene.git)（**每个场景一个独立分支，`main` 分支汇聚全部场景**），保持引擎仓库本身极轻量：

```bat
# 仅克隆轻量引擎本体（最快）
git clone https://github.com/unicorn2022/UnicornEngine.git

# 同时拉取全部测试场景至 Content/Scenes/（main 分支）
git clone --recursive https://github.com/unicorn2022/UnicornEngine.git
# 或在已有仓库中初始化：
git submodule update --init --recursive
```

### 缓存分层
- **引擎级缓存**（`<Repo>/cache/`）：引擎公共 Shader SPIR-V 缓存（`cache/Shaders/`）与 PSO 缓存，跨场景共享。
- **场景私有缓存**（`<SceneDir>/Cache/`）：该场景模型的 `.uasset` / LOD / Meshlet 展开缓存（`Cache/Assets/`）以及预留的自定义材质 Shader 缓存（`Cache/Shaders/`），已在场景库 `.gitignore` 中忽略。

### 超大型场景（网盘 ZIP）一键解压与自动重打包
`Bistro`、`SanMiguel`、`ZeroDay` 三个超大型场景及其 `.zip` 压缩包均已通过 `.gitignore` 忽略、托管于网盘（脚本位于场景子模块 `Content/Scenes/` 中）：
```bat
# 将网盘下载的 Bistro.zip / SanMiguel.zip / ZeroDay.zip 放入 Content\Scenes\ 后一键解压
Content\Scenes\UnpackLargeScenes.bat
# 若压缩包在其他下载目录，可指定 --zip-dir
Content\Scenes\UnpackLargeScenes.bat --zip-dir D:\Downloads

# 修改任意三大场景后，自动检测改动并重新打包（排除 Cache/ 与 *.uasset，原子覆盖）
Content\Scenes\PackLargeScenes.bat
# 仅查看当前三大场景目录与 zip 同步状态（只读）
python Content\Scenes\tools\manage_large_scenes.py status
```

## 快速启动

### 编辑器模式（推荐）
直接双击 [scripts/StartUnicornEditor.bat](scripts/StartUnicornEditor.bat) 一键启动中文编辑器（如未编译会自动调用 VS2022/CMake 构建 `UnicornEditorApp`）。

### 游戏模式
直接双击 [scripts/StartUnicornEngine.bat](scripts/StartUnicornEngine.bat) 启动独立游戏运行模式。

### 常用命令行参数
```bat
scripts\StartUnicornEditor.bat --scene Content\Scenes\Sponza\Sponza.uscene --gi hybrid --play-sequence
```

| 参数 | 说明 |
| :--- | :--- |
| `--scene <path.uscene>` | 打开指定 `.uscene` 场景文件（默认优先加载 `Content/Scenes/LuoTianyiDate/LuoTianyiDate.uscene`，次级回退 `CornellBox.uscene` / `Sponza.uscene`） |
| `--save-scene <path.uscene>` | 加载完成后导出保存为 `.uscene` 场景文件 |
| `--model <path>` | 直接导入裸模型（`.gltf/.fbx/.obj/.dae`）并自动生成默认场景树 |
| `--visibility <forward\|gpudriven>` | 覆盖可见性阶段实现 |
| `--lighting <standard\|clustered>` | 覆盖延迟光照阶段实现 |
| `--gi <off\|ssgi\|ddgi\|hybrid\|restir>` | 覆盖全局光照模式（默认 `restir`） |
| `--denoiser <off\|svgf\|relax\|bilateral\|dlrr>` | 覆盖 GI 降噪器实现 |
| `--taa <on\|off\|dlss>` | 覆盖时域抗锯齿/超分实现 |
| `--dlss-quality <dlaa\|quality\|balanced\|performance\|ultraperformance>` | 设置 DLSS/DLRR 质量档位 |
| `--pipeline <raster\|pathtrace>` | 切换顶层渲染管线（光栅化管线 / 独立纯光追 Ground Truth 管线） |
| `--pt-core <unbiased\|restirpt\|direct>` | 选择纯光追核心算法（无偏路径追踪 / ReSTIR PT 时空路径重采样 / 仅直接光照） |
| `--pt-accum <progressive\|off>` | 开关纯光追 FP32 渐进式累积 |
| `--pt-denoiser <svgf\|on\|off>` | 开关纯光追全分辨率 SVGF 降噪阶段 |
| `--pt-spp <1..16>` / `--pt-bounces <1..16>` | 设置纯光追每帧采样数与最大弹射次数 |
| `--pt-accum-frames <N>` | 设置纯光追目标累积帧数 |
| `--no-mesh-shader` | 强制关闭 `VK_EXT_mesh_shader`，验证 Compute 三角形紧缩 + `DrawIndirect` 回退路径 |
| `--rdg-aliasing <on\|off>` | 开关 RDG 瞬态显存别名规划 |
| `--export-platform <windows\|android\|web>` | 无头跨平台导出游戏包（配合 `--out <dir>`、`--game-name <name>`） |
| `--out <dir>` / `--game-name <name>` | 指定导出输出目录与游戏名称 |
| `--lights <0..1024>` | 设置动态点光源数量（默认 16） |
| `--point-shadows <0..8>` | 启动时开启指定数量点光源的 360° 阴影 |
| `--play-sequence` | 启动时自动播放 Transform 动画序列 |
| `--smoke-frames <N>` | 隐藏窗口无头冒烟测试 N 帧并退出 |

### 编辑器常用快捷键
- **场景操作**：`Ctrl+O` 打开场景（`.uscene`） / `Ctrl+S` 保存当前场景（菜单支持导入模型为新场景、另存为）
- **视口漫游**：按住鼠标 **右键 + `W/A/S/D/Q/E`**（`Shift` 加速）
- **Gizmo 模式**：`W` 移动 / `E` 旋转 / `R` 缩放（非右键漫游状态下）
- **动画序列**：`K` 在当前时间点为选中节点插入/更新 Transform 关键帧
- **特效图编辑器**：**右键**阶段节点切换实现/空实现；**`Ctrl + 悬停`** 查看输入/输出/私有资源与 RAM/VRAM 占用（中间输出缓冲预览已移至「属性检视器 → 渲染阶段 → 渲染管线模式 → 输出预览」）
- **游戏模式快捷切换**：`1~4` 切换 2×2 可见性/光照组合，`5~8` 切换 GI 模式，`L` 开关点光源

## 文档

- [模块交互式架构设计网页](docs/架构设计/index.html)（共 18 页离线可交互 HTML：覆盖全部核心、13 阶段渲染模块与剖析/导出/质量门禁体系）
- [开发计划 M1~M6](docs/开发计划/01-开发计划.md) · [开发计划 M7~M12](docs/开发计划/02-开发计划.md) · [开发计划 M13~M18](docs/开发计划/03-开发计划.md) · [开发计划 M19~M24（质量整改、独立纯光追管线与 Linux 支持）](docs/开发计划/04-开发计划.md) · [开发计划 M25~M31（深度审计整改与游戏级新子系统）](docs/开发计划/05-开发计划.md) · [开发计划 M32~M35（游戏子模块、开机动画与《四层领域》实现）](docs/开发计划/06-开发计划.md) · [开发计划 M36~M40（渲染底层审计整改、GPU-Driven 吞吐与真实反射管线）](docs/开发计划/07-开发计划.md)

## 当前进度

- ✅ **Milestone 1**：CMake 工程骨架、`Core` 模块（UE 左手 Z-Up 1cm 数学/日志/TaskGraph/中文本地化）、`RHI`、`VulkanRHI` 1.3、`RenderCore` 三线程与 DXC/Slang 双后端（Validation Errors = 0）
- ✅ **Milestone 2**：`FRDGBuilder` 渲染依赖图（自动 Barrier、死 Pass 裁剪、瞬态显存池、固定阶段特效图与 `Default.ugraph`）、`AssetCore`（Assimp OBJ/FBX/glTF/Collada 导入、meshoptimizer LOD/Meshlet、分模型 `.uasset` 缓存至 `cache/Assets/`）、`ForwardVisibilityPass` + `StandardDeferredLightingPass` + `ToneMappingPass` ACES 管线
- ✅ **Milestone 3**：RHI Compute/Bindless/Indirect 扩展、`FGPUScene` + GPU-Driven Two-Pass Hi-Z Meshlet 级剔除与 `VisibilityResolve`、CSM 4 级级联阴影（`4096` 图集）、`ClusteredDeferredLighting`（`16×9×24` 簇、最多 1,024 动态点光源），2×2 正交管线全组合验证通过
- ✅ **Milestone 4**：`UGameEngine` / `UEditorEngine` 双模式架构、全中文 ImGui Docking 编辑器（Per-Monitor V2 DPI 原生缩放）、Falcor 风格固定拓扑特效图编辑器、内存与 GPU 剖析器及 PIE 零污染运行
- ✅ **Milestone 5**：半分辨率 `SSGI + SVGF`、`DDGI Probe Volume`（含 GTX 1650 等无硬光追设备降级）、`HybridGI` 混合与 `LightingComposite` 合成；修复三线程 CPU-GPU 缓冲竞态与跨帧瞬态池重叠闪烁
- ✅ **编辑器场景图与动画序列**：层级场景大纲、每节点 `FTransformComponent` 与 3D Gizmo、上下文属性检视器、任意光源独立阴影开关、可视化 `SSequencerPanel` 关键帧时间轴（默认点光源全烘焙为无缝循环轨道）
- ✅ **Milestone 6-1**：`FSkyAndCloudPass`（Rayleigh/Mie 物理大气散射 + 24 步 FBM 体积云光线步进 + 空气透视雾）与 `FParticleAndBillboardPass`（多发射器 Compute 驱动持久化 GPU 粒子 + 独立程序化公告牌节点，支持光晕/光环信标/星芒样式与软粒子淡出）
- ✅ **Milestone 6-2**：`FDeferredDecalPass`（OBB 屏幕空间投影延迟贴花，支持纹章圆环/焦痕/科技网格/潮湿水渍覆盖 `GBuffer_AlbedoMetallic / GBuffer_NormalRoughness`）与 `FTranslucencyPass`（从远到近排序前向 Alpha 混合半透明 PBR，支持 IOR 菲涅尔反射与水晶球/玻璃幕板/能量块），均已接入独立场景图节点、3D Gizmo 与关键帧动画
- ✅ **Milestone 6-3**：`FSkeletalSkinningPass`（GPU Compute 4-Bone 线性混合蒙皮，支持待机呼吸/行走摆臂/挥手致意动画）、`FVegetationPass`（双面风场摆动蕨类植被簇与根尖渐变着色）及 `FToneMappingPass` 升级（1/4 分辨率可分离 9-tap HDR Bloom + ACES），至此 **`Default.ugraph` 全部 11/11 固定渲染阶段默认激活**
- ✅ **场景序列化与仓库解耦**：支持 `.uscene` 场景保存/加载（全部节点、层级、相机、动画序列）、Windows 原生打开/导入/保存对话框、场景私有 `Cache/Assets/`（及预留 `Cache/Shaders/`），并将 Sponza 剥离主库历史、迁入独立 Submodule [UnicornEngineScene](https://github.com/unicorn2022/UnicornEngineScene.git)（`sponza` 分支 + `main` 全量汇总分支）
- ✅ **Milestone 7**：基于 `FTaskGraph` 的多线程异步场景/模型导入（并行解析、LOD/Meshlet 构建、纹理解码）与可视化进度条、安全取消机制
- ✅ **Milestone 8**：`FRDGBuilder` 同步闭环（Compute UAV 连续写后读屏障、`FRDGBufferHandle` 一等追踪、WAR 依赖与 Barrier 合批）、`FSceneFrameSnapshot` 三线程竞态根治与零 Vulkan Validation Error
- ✅ **Milestone 9**：Halton 相机抖动、全场景动态/蒙皮运动向量（Motion Vectors）、独立 `TemporalAA` 阶段及自动化无头视觉回归测试（`scripts/run_regression.bat`，SSIM/PSNR 验证）
- ✅ **Milestone 10**：`FRDGBlackboard` + 注册制 `IRenderFeature` 管线重构、实时 RDG DAG 可视化、Linear Arena `FRHICommandList` 零堆分配命令流与 `VulkanRHI` 模块化拆分
- ✅ **Milestone 11**：基于 Assimp v5.4.3 的资产全面数据驱动化（标准 glTF/FBX 骨骼动画、扩展透射/折射材质、数据驱动贴花与通用植被），剥离演示硬编码
- ✅ **Milestone 12**：DDGI 硬件 `VK_KHR_ray_query` 真实几何光追与无硬光追体素回退、动态点光源阴影图集与 C++/HLSL 同源结构契约化（`SharedGpuTypes.h`）
- ✅ **Milestone 13**：修复 `SkyAndCloud` 地平线空气透视雾断层、清理 Sponza 占位件并重拍基准金图，升级 `verify_regression.py` 图像健康度门禁（NaN/Inf、亮度分布、行间梯度突变检测）
- ✅ **Milestone 14**：抽取 `DDGICommon.ush` 修复多反弹命中点采样错位并统一 `1/π` 物理能量单位；ReSTIR GI 接入硬件 `VK_KHR_ray_query` 与 Pairwise MIS，显著抑制遮挡误判与空间复用闪烁
- ✅ **Milestone 15**：落地三线程流水线时间轴剖析 UI 与零阻塞 GPU Cluster 剔除统计；清剿全仓 32 个 `.usf` 裸字节偏移（`check_shader_contracts.py` 0 违规）；补齐 RDG Subresource 屏障、Kahn 拓扑排序、瞬态池 TTL 回收与 VMA 显存别名
- ✅ **Milestone 16**：`FRenderThread` 双缓冲 Linear Arena 命令流与 `FenceRing`、64B `FGPUMaterialData` 切线空间法线贴图与多散射 BRDF 能量补偿，落地首个真实 Slang 着色器 `ToneMappingACES.slang`
- 🚧 **Milestone 17（脚手架/Fallback，真 NGX 接入见 M22-1）**：`DLSS-SR / DLRR` 接口与双分辨率解耦、`DLRRGuidePack.usf` 已搭建；当前未链接真实 NGX SDK，运行期自动回退 `SVGF/ReLAX + TAA`（`[Fallback Stub]`），默认测试场景已接入康奈尔盒与 ReSTIR GI 回归用例
- ✅ **ReSTIR GI 自发光采样与编辑器体验优化**：构建世界空间功率加权 `EmissiveTriangleBuffer`（CDF），实现自发光三角形 NEE+MIS 与屏幕空间多反弹反馈；特效图点击阶段在右侧属性检视器实时调节参数
- 🚧 **Milestone 18（仅 Windows `.exe` 已闭环；Android/Web/WebGPURHI 真实现见 M22-2/3/4）**：导出代码隔离在 `Source/Export/{Common,Windows,Android,Web}`，`FPaths` 支持独立运行根目录与 `GameManifest.json`、离线预编译 `Shaders/Compiled/*.spv`、编辑器 `文件 → 导出游戏...` 异步弹窗与无头 `--export-platform` CLI。其中 **Windows `.exe` 独立包**已实测脱离源码与 `VULKAN_SDK` 启动并零报错渲染；Android 仅生成 Gradle/NDK 工程模板（未产出 `.apk`），Web 为静态网格 WebGPU 预览页（非引擎 WASM 运行时），`WebGPURHI` 为能力声明占位（`[Stub]`）
- ✅ **Milestone 19~21（工程诚实度、并发安全、GPU-Driven 与辐射度学整改）**：真实 VMA 物理显存别名、Linear Staging Ring Buffer、异步 BLAS/TLAS 与双槽 `BindlessTLAS`、Per-Instance 蒙皮 RDG、`VK_EXT_mesh_shader`（`Task+Mesh+PS`）主路径与 Compute 三角形紧缩回退、解析重心差分 `Bdx/Bdy`、光追 Alpha-Masked 裁切、ReSTIR GI 无偏 Pairwise MIS 与前置 `HistM` 限幅、DDGI UV 修复与 `groupshared` 更新、`EnvBRDFApprox` 菲涅尔能量守恒；57 个 Shader 文件契约检查 0 违规、`UNICORN_SYNC_VALIDATION=1` 下 `ValidationErrors=0`、回归测试 10/10 PASS
- ✅ **Milestone 23（独立纯光追 Ground Truth 管线与 UI 顶层管线切换）**：纯光追模式下零光栅化独立执行（`UnbiasedPathTracerPass` 单向蒙特卡洛路径追踪 + **无偏 Talbot RIS-32 自发光采样** + Balance Heuristic MIS / `DirectRayTracingPass` + FP32 `ProgressiveAccumulationPass` + 复用 `ToneMappingACES.slang`）；编辑器支持顶层 **`光栅化管线` | `纯光追管线`** 切换、独立紧凑纯光追节点布局、实时视口 HUD 与曝光滑杆扩展至 `0.1..16.0`；新增 `--gt-compare` 自动化定量对照（CornellBox 256 SPP：`PSNR=16.13 dB`、`SSIM=0.79854`）
- 🚧 **Milestone 22（M22 SDK 第三方 FetchContent 自动拉取）**：
  - 🚧 **M22-3 / M28-3 `WebGPURHI` 原生 `wgpu-native v27.0.4.1`（`[Device/Resource + Clear/Copy Replay Only]`）**：已接入 `wgpuQueueWriteBuffer`、`wgpuQueueWriteTexture`、`FRHISamplerDesc` 映射、`wgpuDeviceCreateShaderModuleSpirV`、`ForEachCommand`（`CopyBuffer` / `BeginRendering` / `EndRendering`）与非阻塞 `wgpuDevicePoll(..., false, nullptr)`，`GetDeviceAddress()` 显式返回 `0`（完整 SPIR-V→WGSL 绘制/计算 BindGroup 管线回放待实现）；
  - 🚧 **M22-1 `NVIDIA DLSS/NGX v310.5.3`**：CMake 自动下载至 `ThirdParty/nvidia_dlss-src` 并自动拷贝 `nvngx_dlss.dll`/`nvngx_dlssd.dll`，已接入 `NVSDK_NGX_VULKAN_RequiredExtensions` 与 `NVSDK_NGX_VULKAN_Init_with_ProjectID` + 能力探测（特征 `EvaluateFeature` 闭环待继续完善）；
  - 🚧 **M22-2 / M22-4**：已提供可选 CMake 选项 `UNICORN_FETCH_EMSDK=ON` / `UNICORN_FETCH_ANDROID_NDK=ON` 按需拉取 `emsdk 3.1.74`、`android-ndk-r27c` 与 `gradle 8.11.1` 至 `ThirdParty/`。
- 🚧 **Milestone 24（Linux 跨平台代码、构建脚本与 CI 已就绪，待 Linux 实机/CI 验收）**：已补齐跨平台 CMake（`UnicornBuildHelpers.cmake` / `$ORIGIN` RPATH）、POSIX 适配层（`LogMacros.cpp` / `Paths.h` / `ThreadTimelineProfiler.cpp` / `VulkanDevice.cpp` `CLOCK_MONOTONIC_RAW` / `ParallelObjImporter.cpp` `mmap` / `ShaderCompiler.cpp` 虚拟 `#include` 展开与 CLI 探测 / `EditorEngine.cpp` Linux 字体与 `zenity` 对话框）、[`scripts/build_linux.sh`](scripts/build_linux.sh) 及 [`.github/workflows/linux-build.yml`](.github/workflows/linux-build.yml)；当前本地环境无 Linux/WSL 发行版，待 CI 或 Linux 实机跑通后方可标记 `✅`
- ✅ **Milestone 25~28（审计整改、物理对齐、AS Refit 与安全工具链）**：修复 `FRenderCommandArena` Chunked FIFO、移除程序化网格、统一光追 Alpha-Mask 裁切、修复 `PathTracing.usf` MIS/阴影与 `EvalPhysicalSky`/IBL 收敛（康奈尔盒 `Mean Luma` 误差 `0.32%`、`PSNR=25.90 dB`）、落地 `ALLOW_UPDATE` AS Refit + `BatchId` 隔离 + Set 1 TLAS 解耦（`LuoTianyiDate` 500 帧零分配/零 `ImmediateSubmit`/`ValidationErrors=0`）、消除 `std::system`/Shell 注入、测试目录迁移至 `Tests/`、拆分 `EditorPanels.cpp` 为 5 个面板单元并推进 `WebGPURHI`（`M25-3` Linux CI Runner 实跑与 Sponza 金图刷新待审阅）
- 🚧 **Milestone 29~31（游戏级运行时子系统基础已落地，待接入可玩客户端与弱网实测）**：已新增输入映射与战术轨道相机（`Source/Runtime/Engine/Input/`）、几何碰撞查询 `FGeometricPhysicsScene`、暗金/青蓝运行态 HUD `Source/Runtime/UI/`、`miniaudio` 3D 音频 `Source/Runtime/Audio/`、动画 `Montage/Notify/Socket`、Burst/Ribbon/Decal 衰减、每实例动态材质覆写缓冲、GPU 稀疏 MorphTarget 蒙皮管道、严格零 GPU 依赖 `Source/Runtime/Gameplay/`（1,000 局确定性 Fuzz + `StateHash` 回放）、`Source/Runtime/Networking/`（**ENet** 权威协议与视野裁剪防作弊）及无头专用服务端 `Source/Programs/FourTiersServer/`（CTest 5/5 PASS；注：可玩 `FourTiersClient` 主循环、LAN 广播、着色器覆写消费与弱网仿真脚本待后续接入）
