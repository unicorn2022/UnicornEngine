# UnicornEngine 下一步开发与架构演进设计文档（M7 ~ M12）

> **文档状态**：待审阅（Draft for Review - 含 M7 场景导入进度条修订）  
> **参考输入**：
> - `unicornengine.md`（产品演进与画质/资产/测试闭环规划）
> - `unicornengine_architecture_improvement_plan.md`（基于源码审计的 P0/P1/P2 底层重构蓝图）  
> **代码基线**：`UnicornEngine` `main` 分支（Commit `801ebf0`）

---

## 1. 文档定位与核心目标

`UnicornEngine` 已在 M1~M6 阶段完成了三线程 Vulkan 1.3 RHI、`FRDGBuilder`、`GPU-Driven + Clustered` 2×2 渲染管线、`SSGI+SVGF / DDGI / Hybrid / ReSTIR GI`、大气云、GPU 粒子、延迟贴花、半透明、骨骼蒙皮、植被以及中文 ImGui Docking 编辑器。

下一步的核心目标是推动引擎从 **“高规格技术展示品”** 演进为 **“交互流畅、同步严谨、画质稳定、数据驱动、可自动化回归验证的现代化 Vulkan 1.3 渲染引擎”**。

结合最新需求与代码基线审计，整体演进按以下优先级推进：
1. **首个开发任务：异步场景/模型导入与可视化进度条（M7，P0）**：解决打开 `.uscene` 或导入大型模型（Assimp 解析、LOD/Meshlet 构建、纹理加载与 GPU 上传）时主线程阻塞假死、无进度反馈的问题。
2. **稳固底层同步与并发地基（M8，P0）**：修复 RDG 漏同步、三线程数据竞争与现存 Vulkan Validation 报错，达到 `0 Validation Error` + Synchronization Validation 零告警。
3. **画质闭环与视觉回归护栏（M9，P0）**：补齐 Camera Jitter + 全场景 Motion Vectors + 独立 `TemporalAA` 阶段，并落地无头冒烟截图与 SSIM/PSNR 自动化视觉回归测试。
4. **重构管线与 RHI（M10，P1）**：用 `FRDGBlackboard` + 注册制 `IRenderFeature` 打破 `RenderPipeline` 12 槽位硬编码，用 Linear Arena 重构 `RHICommandList`，拆解 `VulkanDynamicRHI.cpp`，并评估/执行线程模型瘦身。
5. **资产全面数据驱动化（M11，P1）**：基于现有 `Assimp v5.4.3` 剥离 M6 演示硬编码（程序化贴花、水晶球枚举、3 段硬编码骨骼动画、蕨类植被），实现标准 glTF/FBX 骨骼、动画与扩展材质即拖即用。
6. **物理真实化与 Shader 工程化（M12，P2）**：DDGI 接入真实几何追踪（`VK_KHR_ray_query` + 无硬光追 SDF/Voxel 回退）、点光源动态阴影图集、C++/HLSL 同源结构共享与跨平台 `ShaderCompiler`。

---

## 2. 当前代码基线审计摘要

以下结论均已与当前仓库源码及实测运行结果核对：

| 模块 | 源码位置 | 现状问题与技术债 |
| :--- | :--- | :--- |
| **场景/模型导入与 UI 响应** | [EditorEngine.cpp](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Editor/UnicornEditor/Core/Cpp/Private/EditorEngine.cpp#L478-L532)<br>[SceneSerializer.cpp](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/Engine/World/Cpp/Private/SceneSerializer.cpp#L404)<br>[AssetImporter.h](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/AssetCore/Importers/Cpp/Public/AssetImporter.h) | `OpenSceneFile`、`ImportModelAsNewScene`、`UWorld::LoadSceneFromFile` 与 `FAssimpImporter::ImportStaticMesh` 全部在主线程同步阻塞执行（含 `Assimp` 解析、`MeshProcessor` LOD/Meshlet 构建、`stb_image` 纹理解码与 `GPUScene.UploadFromScene`），导入大场景时编辑器窗口冻结无进度反馈且无法取消。 |
| **RDG 同步与资源追踪** | [RDGBuilder.h](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/RenderCore/RenderGraph/Cpp/Public/RDGBuilder.h)<br>[RDGBuilder.cpp](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/RenderCore/RenderGraph/Cpp/Private/RDGBuilder.cpp#L276-L287) | 1. 仅判断 `Tex.CurrentAccess != U.Access`，相邻 Compute Pass 连续使用 `UAVCompute` 读写同一贴图时会漏插内存屏障（如 Hi-Z、SVGF/ReLAX Atrous、ReSTIR 时空复用）。<br>2. 仅追踪 `FRDGTextureHandle`，缺少 `FRDGBufferHandle` 一等公民追踪与 WAR 依赖边，导致 `GPUDrivenVisibilityPass`、`ClusteredDeferredLightingPass`、`ReSTIRGIPass` 绕过 RDG 手动插 `RHIMemoryBarrier`。<br>3. 未做单 Pass Barrier 合批；`FRDGTexturePool` 复用未记忆 `LastAccess/LastLayout`。 |
| **三线程数据竞争** | [Engine.cpp](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/Engine/Core/Cpp/Private/Engine.cpp#L419-L553) | 1. `UGameEngine::TickAndRenderFrame`（L517-L525）浅拷贝 `TArray<TSharedPtr<FPrimitiveSceneProxy>> FramePrimitives` 传入 RT，GT 下一帧修改 `LocalToWorld` 时 RT 可能仍在读取同一对象。<br>2. `UGameEngine::HandleEvent`（L419-L465）在 GT 无锁直接修改 `Pipeline.GetGraphAsset()`，而 RT 在 `BuildFrame()` 中并发读取。<br>3. RT 在 `AcquireNextImage` 之前调用 `GetCurrentBackBuffer()`，存在与 RHIThread 写入 `CurrentImageIndex` 的非原子竞态风险。 |
| **Vulkan Validation 实测** | `ParticleBillboard.usf`<br>`StandaloneBillboard.usf` | 实测 `UnicornEditorApp.exe --smoke-frames 5` 存在 2 条校验错误：顶点着色器阶段读取 `BindlessBuffers`（Storage Buffer）但未标记 `NonWritable`，且设备未启用 `vertexPipelineStoresAndAtomics`。 |
| **RHI 命令流与后端** | [RHICommandList.h](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/RHI/Public/RHICommandList.h#L55-L99)<br>[VulkanDynamicRHI.cpp](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/VulkanRHI/Private/VulkanDynamicRHI.cpp) | 1. `FRHICommandPacket::FEntry` 为非 `union` 胖结构体（内含 `FRHIRenderingInfo`、`TArray<uint8>`、`FString`、`std::function` 与 6 个资源引用），每条指令录制均伴随构造/堆分配开销。<br>2. `VulkanDynamicRHI.cpp` 单文件超过 2200 行，职责高度耦合。 |
| **渲染管线拓扑** | [RenderPipeline.h](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/Engine/Pipeline/Cpp/Public/RenderPipeline.h)<br>[RenderPipeline.cpp](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/Engine/Pipeline/Cpp/Private/RenderPipeline.cpp) | `FRenderPipeline` 硬编码持有 21 个 Pass 成员变量；`BuildFrame()` 通过字符串 `if/else` 串联固定 12 槽位并手写 `PinInspect` 路由分支，难以支持多视口或自由扩展新 Feature。 |
| **画质与运动矢量基础** | [Scene.h](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/Renderer/Common/Cpp/Public/Scene.h#L130-L157) | `FGBufferTargets::MotionVector`（`R16G16_SFLOAT`）、`FPrimitiveSceneProxy::PrevLocalToWorld`、`FSceneView::PrevViewProjMatrix` 已存在基础定义，但缺少 `ViewProjMatrixUnjittered` / `JitterOffset` 及全场景动态/蒙皮速度写入与独立 `TAAPass`。 |
| **M6 演示硬编码与 DDGI** | [Scene.h](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/Renderer/Common/Cpp/Public/Scene.h#L60-L128)<br>`DDGIRayTrace.usf`<br>`ShaderCompiler.cpp` | 1. `EDecalStyle`、`ETranslucentShape`、`ESkeletalAnimClip`、`FVegetationClusterData` 仍为面向内置 Demo 的硬编码枚举/结构。<br>2. `DDGIRayTrace.usf` 仅与场景 `AABB` 求交并硬编码暖石墙色 `float3(0.46, 0.40, 0.32)`。<br>3. `ShaderCompiler.cpp` 强依赖 `<windows.h>`、`slangc` 固定临时文件名竞态，且 Shader 存在手算字节偏移读 `ByteAddressBuffer` 的情况。 |

---

## 3. 总体演进路线图（M7 ~ M12）

| 里程碑 | 核心主题 | 优先级 | 覆盖模块 | 预计周期 | 关键门禁（Gate） |
| :--- | :--- | :---: | :--- | :---: | :--- |
| **M7** | **异步场景/模型导入与可视化进度条（首期开发）** | **P0** | `AssetCore`、`Engine/World`、`UnicornEditor`、`Localization` | 3~5 天 | 导入大场景时 UI 保持响应、进度平滑推进、CPU 阶段支持取消且原场景无损 |
| **M8** | **RDG 同步闭环、三线程竞态根治与零报错** | **P0** | `RenderCore/RDG`、`Engine`、`VulkanRHI`、粒子 Shader | 1 周 | Sync Validation 0 报错；1000 帧热切压测无 Data Race |
| **M9** | **画质闭环（Motion Vectors + 独立 `TemporalAA`）与视觉回归测试** | **P0** | `Renderer/Features/TemporalAA`、`SceneView`、`Engine/Pipeline`、`tools/` | 1.5 周 | Sponza 移动无闪烁/重影；`run_regression` SSIM ≥ 0.985 |
| **M10** | **管线注册制（Blackboard）与 RHI 架构升级** | **P1** | `Engine/Pipeline`、`RHI`、`VulkanRHI`、`Editor` | 2 周 | 线性命令流录制零堆分配；支持动态 DAG 与多视口 |
| **M11** | **资产管线与 M6 模块全面数据驱动化（基于 Assimp v5.4.3）** | **P1** | `AssetCore`、`Scene`、`SkeletalSkinning`、`Decal`、`Translucency`、`Vegetation` | 2~3 周 | 拖入 Khronos `CesiumMan` / `DragonAttenuation` 即插即用 |
| **M12** | **DDGI 真实光追、点光阴影升级与 Shader 工程化** | **P2** | `DDGI`、`Shadows`、`ShaderSystem`、`GPUScene` | 2 周 | 非 Sponza 场景 GI 色彩正确；点光近景无块状锯齿；跨平台编译就绪 |

```mermaid
flowchart LR
    M7["M7 (P0 首期): 异步场景/模型导入与可视化进度条"] --> M8["M8 (P0): RDG 同步与三线程竞态根治 + 0 Validation Error"]
    M8 --> M9["M9 (P0): Motion Vectors + 独立 TemporalAA + 自动化视觉回归测试"]
    M9 --> M10["M10 (P1): Blackboard 管线注册制 + Linear RHI + Vulkan 拆分"]
    M9 --> M11["M11 (P1): 基于 Assimp 的骨骼/贴花/透射材质/植被数据驱动化"]
    M10 --> M12["M12 (P2): DDGI 真实光追 + 点光动态图集 + Shader 契约化"]
    M11 --> M12
```

---

## 4. 关键架构决策（已确认 + 新增 M7 异步边界）

### 决策 1：渲染线程模型走向（三线程加固 vs 双线程瘦身）—— 已采纳方案 A
- **方案 A（渐进式）**：**M8** 先用 `FSceneFrameSnapshot` + `EnqueueGraphUpdate` + `FRHISwapchainBackBufferProxy` 彻底消除当前三线程 Data Race；**M10** 再评估是否将 `RenderThread` 与 `RHIThread` 合并为统一 `RenderThread`，并在其内部通过 `TaskGraph` 并行录制 Vulkan `Secondary CommandBuffer`。

### 决策 2：glTF/FBX 骨骼动画与扩展材质解析方案 —— 已采纳方案 A
- **方案 A（继续扩展现有 `Assimp v5.4.3`）**：不引入额外 `fastgltf`/`cgltf` 依赖，统一在现有 `AssetImporter` 中扩展 `Assimp v5.4.3`，提取 `aiBone` / `aiAnimation` 以及材质扩展属性（`AI_MATKEY_TRANSMISSION_FACTOR`、`AI_MATKEY_REFRACTI`、`AI_MATKEY_VOLUME_*` 等）。

### 决策 3：自动化视觉回归测试前置（M9）—— 已采纳
- 在 **M9**（M10/M11 大重构之前）先行落地 `--camera-preset` + `--dump-frame` + SSIM/PSNR 自动比对脚本，为后续管线与资产重构提供像素级防退化护栏。

### 决策 4：场景导入异步边界（M7，待审阅）
- **方案（CPU 后台多线程并行 + GPU 主线程安全提交）**：
  - 由 1 个独立协调线程驱动，利用引擎现有的 [FTaskGraph](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/Core/Public/HAL/TaskGraph.h) 工作线程池（本机 17 个 Worker）对 `Assimp` 多模型解析、SubMesh 级 LOD/Meshlet 构建、以及去重后的 `stb_image` 纹理 CPU 解码进行**多线程并行执行**，主线程保持事件循环与 ImGui 渲染不卡顿。
  - 涉及 `VulkanRHI` 纹理创建、`GPUScene.UploadFromScene` 与旧 `EditorWorld` 销毁的阶段，仍在全部并行 CPU 任务汇聚完成后由主线程单帧安全切换（`Flush` -> 替换 `ActiveWorld` -> 上传 GPU），避免多线程 Vulkan 资源创建锁竞争。

---

## 5. 分阶段详细技术设计

### M7（P0，首个开发任务）：异步场景/模型导入与可视化进度条

#### 5.1 两阶段多线程并行导入架构
针对当前 [EditorEngine.cpp](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Editor/UnicornEditor/Core/Cpp/Private/EditorEngine.cpp#L478-L532) 中 `OpenSceneFile` 与 `ImportModelAsNewScene` 同步阻塞主线程的问题，拆分为“后台多线程并行 CPU 阶段 + 主线程 GPU 提交阶段”：

1. **阶段 A（后台协调线程 + `FTaskGraph` 多线程并行 CPU 处理）**：
   - 使用 1 个独立协调线程（避免在 `FTaskGraph` Worker 内部阻塞 `WaitForEvents` 导致线程池饥饿死锁），按流水线阶段向 `FTaskGraph::Get().DispatchTask` 扇出并行任务并 `WaitForEvents` 汇聚：
     1. **多模型并行解析（`ImportingGeometry`）**：对 `.uscene` 中去重后的唯一模型路径并发派发任务；每个 Worker 使用各自独立的 `Assimp::Importer` 实例（互不共享状态）并挂接 `Assimp::ProgressHandler` 上报解析进度与响应取消，或并行反序列化 `.uasset` 缓存。
     2. **SubMesh 级并行 Meshlet / LOD 构建（`ProcessingMeshlets`）**：针对未命中 `.uasset` 缓存的网格，按 SubMesh 粒度派发至 `FTaskGraph` 并行执行 `meshoptimizer` 顶点缓存优化、LOD 生成与 Meshlet 切分，完成后由协调线程汇总并写出 `.uasset` 缓存。
     3. **贴图多线程并行解码（`DecodingTextures`）**：收集去重后的全部材质贴图路径（Albedo / MetallicRoughness / Emissive / Normal），通过 `FTaskGraph` 并发调用 `FTextureImporter::LoadTextureRGBA8`（`stb_image`）解码至 CPU 像素缓冲（`TArray<uint8>`），每完成一张原子递增 `CompletedItems` 并刷新进度，**不在 Worker 线程调用任何 Vulkan 创建接口**。
   - **安全取消**：所有 `FTaskGraph` Worker 定期检查 `FSceneImportProgress::bCancelRequested`；协调线程在退出前必先 `WaitForEvents` 等待已派发任务全部退出，再安全释放临时 `NewWorld`，杜绝悬空指针与数据竞争。
2. **阶段 B（主线程 Tick 安全提交）**：
   - 当协调线程置位 `bCpuReady == true` 时，主线程更新进度状态为 `UploadingToGPU`。
   - 执行 `FRenderThread::Get().Flush()` / `VulkanRHI.FlushRHIThread()` / `VulkanRHI.WaitIdle()`，将并行解码好的 CPU 纹理与网格提交创建 GPU 资源（`CreateTexture`、`GPUScene.UploadFromScene`）。
   - 完成 `EditorWorld` 切换、重置 `Pipeline` 历史与瞬态池，弹出完成提示 Toast 并关闭进度弹窗。
   - 若用户点击“取消”或加载失败，**原 `EditorWorld` 与场景 GPU 资源保持完整无损**。

#### 5.2 线程安全进度数据结构与阶段权重

在 `AssetCore`（如 `AssetImporter.h`）定义线程安全的进度状态与回调：

```cpp
enum class ESceneImportStage : uint8
{
    Idle = 0,
    ParsingScene,        //  0% ~ 10%  解析 .uscene 或校验文件路径
    ImportingGeometry,   // 10% ~ 40%  Assimp 解析 / .uasset 缓存读取
    ProcessingMeshlets,  // 40% ~ 65%  LOD 与 Meshlet 构建
    DecodingTextures,    // 65% ~ 85%  stb_image 纹理 CPU 解码
    UploadingToGPU,      // 85% ~ 98%  创建 GPU 纹理与上传 FGPUScene
    Finalizing,          // 98% ~ 100% 切换场景与重置历史缓冲
    Completed,
    Cancelled,
    Failed
};

struct FSceneImportProgress
{
    std::atomic<uint8> Stage{ 0 };              // ESceneImportStage
    std::atomic<float> Progress01{ 0.0f };      // [0.0, 1.0] 总进度
    std::atomic<uint32> CompletedItems{ 0 };    // 当前阶段已完成子项数（如模型/贴图数）
    std::atomic<uint32> TotalItems{ 0 };        // 当前阶段总子项数
    std::atomic<bool> bCancelRequested{ false };

    std::mutex TextMutex;
    FString TargetName;                         // 正在导入的文件名
    FString CurrentDetail;                      // 当前处理的资产/贴图名
    FString ErrorMessage;
};
```

- **进度映射**：
  - 若命中 `.uasset` 缓存（跳过 Assimp 与 Meshlet 构建），`ImportingGeometry` 与 `ProcessingMeshlets` 阶段直接快速推进至 `65%`，避免进度条倒退或长时间卡在 `10%`。
  - 在 `FAssetImportOptions` 中新增 `std::function<void(float StageProgress01, const FString& Detail)> ProgressCallback` 与 `const std::atomic<bool>* CancelFlag = nullptr`，保持命令行无头模式（`UnicornGame` / `--smoke-frames`）零 UI 侵入。

#### 5.3 编辑器模态进度弹窗 `SSceneImportModal`
- 在 `UEditorEngine` 中新增后台导入上下文（`std::jthread` / `std::thread` + `std::shared_ptr<FSceneImportProgress>`）。
- 导入期间触发 ImGui 居中模态遮罩弹窗（`ImGui::OpenPopup("##SceneImportProgress")`），阻止误操作当前场景，同时窗口消息循环正常响应（可拖动/最小化/刷新）：
  - 显示目标文件名（如 `Sponza.uscene` / `DamagedHelmet.gltf`）。
  - 显示当前阶段本地化文案（`zh-CN.json` / `en-US.json`）与当前处理的子资产名。
  - 平滑插值进度条（`ImGui::ProgressBar` + 百分比）与子项计数（如 `18 / 42`）及已用时间（`00:04.2`）。
  - 提供 **“取消导入”** 按钮（在 `UploadingToGPU` 之前的 CPU 阶段可点击；进入 GPU 提交后禁用按钮并提示“正在上传至 GPU…”）。
- 覆盖所有入口：菜单 `打开场景 (Ctrl+O)`、`导入模型为新场景`、启动时默认加载大型场景（可选）以及未来拖拽导入。

#### 5.4 涉及文件清单
- `Source/Runtime/Core/Public/HAL/TaskGraph.h` & `Private/HAL/TaskGraph.cpp`（复用 `DispatchTask`/`WaitForEvents`，补充轻量 `ParallelFor` 辅助接口）
- `Source/Runtime/AssetCore/Importers/Cpp/Public/AssetImporter.h` & `Private/AssetImporter.cpp`（进度回调、`Assimp::ProgressHandler`、线程安全取消检查）
- `Source/Runtime/AssetCore/MeshProcessing/Cpp/Public/MeshProcessor.h` & `Private/MeshProcessor.cpp`（Meshlet/LOD 构建进度回调）
- `Source/Runtime/Engine/World/Cpp/Public/World.h`、`Private/World.cpp`、`Private/SceneSerializer.cpp`（拆分 CPU 预加载与 GPU 提交接口）
- `Source/Editor/UnicornEditor/Core/Cpp/Public/EditorEngine.h` & `Private/EditorEngine.cpp`（异步任务调度与主线程切换）
- `Source/Editor/UnicornEditor/Panels/Cpp/Public/EditorPanels.h` & `Private/EditorPanels.cpp`（`SSceneImportModal` UI 渲染）
- `Content/Engine/Localization/zh-CN.json` & `en-US.json`（新增各导入阶段本地化词条）

---

### M8（P0）：RDG 同步闭环、三线程竞态根治与零报错

#### 6.1 修复 RDG UAV-to-UAV 漏同步与 Barrier 合批
- **改造位置**：[RDGBuilder.cpp](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/RenderCore/RenderGraph/Cpp/Private/RDGBuilder.cpp#L276-L287)
- **核心改动**：
  1. 引入 `IsUAVAccess()` 与 `NeedsBarrier(Before, After, bIsWrite)`：当 `Before == After` 且涉及 `UAVCompute` / `UAVGraphics` 或连续写（`RTV->RTV`）时，强制生成屏障。
  2. 将 `FRHICommandList::TransitionTexture` / `TransitionBuffer` 扩展为支持 `FRHIBarrierBatch`：在 `FRDGBuilder::Execute()` 进入每个 Pass 前收集该 Pass 全部 Texture 与 Buffer 转换，合并为单次 `vkCmdPipelineBarrier2` 下发。
  3. 为 `FRDGTexturePool::FPoolEntry` 记录 `LastAccess`（以及对应布局），复用池中贴图时不再以 `ERHIAccess::Unknown`（导致 `ALL_COMMANDS` 全管线停顿）作为初始状态。

#### 6.2 补全 `FRDGBufferHandle` 一等公民追踪
- **改造位置**：[RDGBuilder.h](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/RenderCore/RenderGraph/Cpp/Public/RDGBuilder.h)
- **核心改动**：
  - 新增 `FRDGBufferHandle`、`FRDGBufferUsage`、`CreateBuffer()`、`RegisterExternalBuffer()`、`QueueBufferExtraction()`，并在 `FRDGPassExecuteContext` 中提供 `GetBuffer(FRDGBufferHandle)`。
  - 在 `Compile()` 中统一追踪 Texture 与 Buffer 的 RAW / WAW / **WAR（LastReaderPasses）** 依赖边。
  - 逐步移除 `GPUDrivenVisibilityPass`、`ClusteredDeferredLightingPass`、`ReSTIRGIPass` 中手动调用的 `RHIMemoryBarrier`，统一交由 RDG 声明读写依赖。
  - （预留接口）为后续 VMA `vmaCreateAliasingImage` / `vmaCreateAliasingBuffer` 基于 `[FirstPass, LastPass]` 的 Greedy Interval Packing 预留内存池分配接口。

#### 6.3 根治三线程 Data Race
- **改造位置**：[Engine.cpp](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/Engine/Core/Cpp/Private/Engine.cpp#L419-L553)、`VulkanViewport`
- **核心改动**：
  1. **GT → RT 场景快照**：定义值语义 `FSceneFrameSnapshot`（仅包含渲染必需的 `LocalToWorld`、`PrevLocalToWorld`、只读 `UStaticMesh*`/共享引用、可见性与阴影标志），替换 `Engine.cpp` L517 对 `TSharedPtr<FPrimitiveSceneProxy>` 的浅拷贝；长期向 RT 独占 `FScene` + 增量 `FPrimitiveTransformUpdate` 演进。
  2. **管线配置线程安全**：`UGameEngine::HandleEvent`（`1~9` 快捷键）与编辑器 `RenderGraphEditorPanel` 对 `GraphAsset` 的修改统一通过 `EnqueueGraphUpdate(...)` 投递到 RT 帧边界执行，或传递不可变 `FGraphConfigSnapshot`。
  3. **Swapchain 索引原子化**：引入 `FRHISwapchainBackBufferProxy` 逻辑句柄供 RT/RDG 录制，RHIThread 执行 `vkAcquireNextImageKHR` 后再解析真实 `BackBuffers[ImageIndex]`；`CurrentImageIndex` 改为 `std::atomic<uint32>`。

#### 6.4 清零现存 Vulkan Validation Errors
- 修复 `ParticleBillboard.usf` 与 `StandaloneBillboard.usf` 顶点着色器使用 `BindlessBuffers` 的校验错误：在 Vertex Shader 中改用只读 `ByteAddressBuffer` / `StructuredBuffer`（带 `NonWritable` 装饰），或在 `VulkanDevice` 确认硬件支持时按需开启 `vertexPipelineStoresAndAtomics`（推荐前者，兼容性更好）。
- 在 Debug/Smoke 模式下支持开启 `VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT`。

---

### M9（P0）：画质闭环（Motion Vectors + 独立 `TemporalAA`）与自动化视觉回归测试

#### 7.1 相机 Halton 抖动与 `FSceneView` 扩展
- **改造位置**：[Scene.h](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/Renderer/Common/Cpp/Public/Scene.h#L130-L143)、`World.cpp`
- **数据结构扩展**：
  ```cpp
  struct FSceneView
  {
      // 保留现有字段...
      FMatrix ViewProjMatrixUnjittered = FMatrix::Identity();
      FMatrix PrevViewProjMatrixUnjittered = FMatrix::Identity();
      FVector2D JitterOffset = FVector2D::ZeroVector();      // 当前帧 NDC 偏移
      FVector2D PrevJitterOffset = FVector2D::ZeroVector();  // 上一帧 NDC 偏移
  };
  ```
- **实现要点**：采用 8 帧或 16 帧周期的 `Halton(2, 3)` 序列生成亚像素抖动，仅注入主几何/G-Buffer/Visibility 投影矩阵；UI、3D Gizmo 与后处理保持无抖动。

#### 7.2 全场景 Motion Vectors Pass
- 确保 `FGBufferTargets::MotionVector`（`VK_FORMAT_R16G16_SFLOAT`）在以下路径完整输出屏幕空间 $\Delta uv$：
  - **静态几何**：利用当前深度重建世界坐标，分别乘以 `ViewProjMatrixUnjittered` 与 `PrevViewProjMatrixUnjittered` 计算（可在统一全屏 `MotionVectorPass` 或 G-Buffer/VisibilityResolve 中完成）。
  - **动态刚体**：使用 `FGPUSceneInstance::WorldMatrix` 与 `PrevWorldMatrix`。
  - **骨骼蒙皮与植被**：M9 阶段先保证现有骨骼/植被写入有效速度，M11 接入独立 `PrevSkinnedVertexBuffer`。

#### 7.3 独立 `TemporalAA` 阶段与 `TAAPass` 接入
- **阶段定位**：将 `TemporalAA` 作为独立渲染阶段槽位（`FRenderStageRegistry` / `Default.ugraph`）置于 `ParticleAndBillboard` 之后、`PostProcess`（`ToneMappingPass`）之前，**不与后处理阶段混杂**；`PostProcess` 保持专注 HDR Bloom + ACES ToneMapping。
- **可热切与调试**：支持 `TAAPass` 与 `NullRenderPass`（关闭/直通）在特效图编辑器中右键热切换，并暴露输出引脚供 PinInspect 预览对比。
- **核心算法**（HDR 线性空间执行）：
  1. **历史重投影**：3×3 邻域内选取 Closest Depth 像素的速度矢量采样 `HistoryColor`（5-tap Catmull-Rom 滤波）。
  2. **防鬼影（Variance Clipping）**：将当前帧 3×3 邻域转至 `YCoCg` 空间，计算均值 $\mu$ 与标准差 $\sigma$，将历史颜色裁剪至 $[\mu - \gamma\sigma, \mu + \gamma\sigma]$（$\gamma \in [1.0, 1.25]$）。
  3. **混合与锐化**：基于亮度权重与历史有效性进行时域混合（默认 $\alpha \approx 0.9$），接入轻量化 RCAS 锐化（位于 `TAAPass` 内部独立完成，不耦合到 `ToneMappingPass`）。

#### 7.4 自动化视觉回归测试基建
- **CLI 扩展**：在 `UnicornEditorApp` / `UnicornGame` 现有 `--smoke-frames <N>` 基础上新增：
  - `--camera-preset <index>`：固定机位（覆盖室内 GI、室外大气云、近景阴影、动态蒙皮/半透明）。
  - `--dump-frame <output.png>`：预热 $N$ 帧后将最终 Swapchain/ToneMap 输出回读保存为 PNG。
- **回归脚本**：新增 `tools/verify_regression.py` 与根目录 `run_regression.bat`：
  - 批量渲染并对比 Golden Reference 与当前构建产物，计算 **SSIM** 与 **PSNR**，失败时输出差异热力图（Diff Heatmap）与 Markdown/HTML 报告。
  - 门禁：`ValidationErrors == 0`、无崩溃、静态机位 $\text{SSIM} \ge 0.985$（或 $\text{PSNR} \ge 35\text{ dB}$）。

---

### M10（P1）：管线数据驱动化（Blackboard + 注册制）与 RHI 架构升级

#### 8.1 `FRDGBlackboard` 与工厂注册制 `FRenderPipeline`
- **改造位置**：[RenderPass.h](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/RenderCore/RenderGraph/Cpp/Public/RenderPass.h)、[RenderPipeline.h](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/Engine/Pipeline/Cpp/Public/RenderPipeline.h)
- **核心设计**：
  - 引入 `FRDGBlackboard`，在帧内保存 `FGBufferTargets`、各阶段输出 `FRDGTextureHandle` / `FRDGBufferHandle` 及 `PublishPin(Name, Handle, Mode)` 注册表。
  - 扩展 `FRenderPass` 增加 `Initialize`、`Shutdown`、`ResetHistory`、`Setup(FRDGBuilder&, FRDGBlackboard&, const FRenderExecutionContext&)`。
  - `FRenderPipeline` 移除硬编码 Pass 成员与 `BuildFrame()` 中的 `PinInspect` 字符串分支，改为持有 `TMap<FString, TUniquePtr<FRenderPass>> ActivePasses`，通过 `FRenderStageRegistry` 按 `.ugraph` 动态实例化。
  - **编辑器动态 DAG**：`RenderGraphEditorPanel` 改为从当前帧实际编译出的 RDG 节点与资源边实时渲染 DAG，打破固定阶段拓扑限制，为多视口（主视口 + 材质预览视口）铺平道路。

#### 8.2 RHI Linear Arena 命令流与 `VulkanDynamicRHI` 模块拆分
- **命令流重构**（[RHICommandList.h](file:///d:/MyProject/GameEngine/UnicornEngine/Source/Runtime/RHI/Public/RHICommandList.h)）：
  - 用 `FLinearCommandAllocator`（按 `GMaxFramesInFlight` 轮转）+ `FRHICmdHeader` 紧凑变长命令包替换胖 `FEntry`。
  - 命令流内仅存原始指针/Handle，由 `FRHICommandPacket::KeepAliveRefs` 统一去重保活，帧末单次 `Offset = 0` 重置，实现录制期零逐条堆分配。
- **`VulkanDynamicRHI` 拆分**：将 2200+ 行单文件按职责拆分为 `VulkanDevice.cpp`、`VulkanSwapchain.cpp`、`VulkanBindless.cpp`、`VulkanResources.cpp`、`VulkanPipelines.cpp`（引入 `VkPipelineCache` 磁盘持久化）、`VulkanBarriers.cpp`、`VulkanCommandRecorder.cpp`。
- **线程模型评估**：结合 M9 回归与压测数据，决定是否将 `RenderThread` 与 `RHIThread` 合并为统一 `RenderThread` + `TaskGraph` 并行录制 `Secondary CommandBuffer`。

---

### M11（P1）：资产管线与 M6 模块全面数据驱动化（基于 `Assimp v5.4.3`）

| 模块 | 现状硬编码 | 目标数据驱动架构 |
| :--- | :--- | :--- |
| **骨骼蒙皮** | `ESkeletalAnimClip`（Idle/Walk/Wave 3 种程序化动作） | 基于现有 `Assimp v5.4.3` 扩展 `AssetImporter`，完整解析 glTF/FBX 骨骼（`aiBone`、`OffsetMatrix`）与关键帧动画（`aiAnimation` T/R/S 通道）；独立 Compute Pass 输出 `SkinnedVertexBuffer` 与 `PrevSkinnedVertexBuffer`，复用主几何/Hi-Z/Shadow 管线。 |
| **延迟贴花** | `EDecalStyle`（4 种 Shader 内置图案） | 抽象 `UDecalComponent`（OBB、Material/Texture Bindless 索引、混合模式、排序权重），从 Bindless 池采样真实 Albedo/Normal/ORM 贴图。 |
| **半透明与材质** | `ETranslucentShape`（水晶球/玻璃板/能量块） | 通过 `Assimp v5.4.3` 解析 `KHR_materials_transmission`、`KHR_materials_ior`、`KHR_materials_volume` 等扩展材质属性；引入 `ShadingModelID`（`DefaultLit`、`ClearCoat`、`Subsurface`、`Unlit`）与 `FShaderPermutationKey` 按需变体编译。 |
| **通用植被** | `FVegetationClusterData`（程序化蕨类簇） | 支持任意 glTF/FBX 资产标记为 `Foliage` 实例，走 GPU Instancing + Hi-Z 剔除；以顶点色或局部高度作为风场权重，由全局 `WindParams` 驱动顶点偏移。 |
| **Demo 解耦** | 演示枚举混杂在核心 `Scene.h` | 将内置演示辅助逻辑迁出至 `Samples/DemoHelpers`，保持核心 `FScene` 纯净。 |

---

### M12（P2）：DDGI 真实几何光追、动态点光阴影与 Shader 工程化

1. **DDGI 真实几何追踪**：
   - **硬件 RT 路径**：启用 `VK_KHR_acceleration_structure` + `VK_KHR_ray_query`，在 `FGPUScene` 构建 BLAS/TLAS 并 Bindless 绑定；`DDGIRayTrace.usf` 使用 SM 6.6 `RayQuery` 命中真实三角形并索引 `FGPUMaterialData` 计算真实反弹色与阴影。
   - **无硬光追回退路径**：为 `UStaticMesh` 生成低分辨率 Mesh Distance Field（3D 纹理）或场景 Voxel/Surface Cache，通过 Sphere Tracing 替代现有场景 AABB 假求交与硬编码暖石墙色。
2. **点光源动态图集分配器**：
   - 将当前均分 48 面的固定 2048×2048 图集升级为基于相机距离与屏幕占比的动态 Tile 分配器（`512²` / `256²` / `128²`），并结合 `Vogel Disk + Interleaved Gradient Noise` 软阴影过滤改善近景锯齿。
3. **Shader 布局契约化与跨平台编译**：
   - 在 `RenderCore/Common/Shaders/` 建立 C++/HLSL 同源共享头文件（`#ifdef __cplusplus`），用 `StructuredBuffer<FGPUSceneInstance>` 配合 `-fvk-use-scalar-layout` 彻底消除手算魔数偏移。
   - `ShaderCompiler.cpp` 剥离 `<windows.h>` 硬依赖；`FSlangShaderCompiler` 优先接入 `libslang` 内存编译，或为 CLI 临时文件引入哈希 + 线程 ID 避免并发覆盖。

---

## 6. 阶段验收标准（Definition of Done）

| 阶段 | 量化验收指标 |
| :--- | :--- |
| **M7** | 导入 `Sponza.uscene` 与大型模型时，通过 `FTaskGraph` 多线程并行完成模型解析、SubMesh Meshlet 构建与贴图解码（显著缩短冷导入耗时），编辑器窗口全程可响应；冷导入与 `.uasset` 缓存命中均平滑展示阶段进度条；CPU 阶段点击“取消导入”可安全汇聚 Worker 并完整保留原场景。 |
| **M8** | 开启 Standard + Synchronization Validation 连续运行 1000 帧（含 GI/Denoiser 热切），`ValidationErrors == 0` 且无 RAW/WAW/WAR Hazard；RenderDoc 中每个 Pass 前仅 1 次合批 `vkCmdPipelineBarrier2`。 |
| **M9** | Sponza 开启 SSGI + 体积云快速移动镜头无明显闪烁与重影，独立 `TemporalAA` 阶段支持实时热切换与引脚预览；`run_regression.bat` 2 分钟内完成 4 机位回归，静态机位 `SSIM >= 0.985`。 |
| **M10** | 10,000 实例压测下线性命令流录制期逐条命令堆分配为 `0`；新增 RenderFeature 无需修改 `FRenderPipeline` 主循环；支持主视口 + 独立预览视口同时运行。 |
| **M11** | 从 Khronos `glTF-Sample-Assets` 拖入 `CesiumMan` / `Fox`（骨骼动画）与 `DragonAttenuation`（透射材质），零 C++ 代码修改即可正确加载、播放动画并参与阴影与 GI。 |
| **M12** | 在 Cornell Box / 室外开放场景 / 自发光室内场景开启 DDGI，间接光色彩随几何与材质实时变化，无固定暖石墙偏色残留；Shader 编译跨平台安全无竞态。 |

---

## 7. 审阅确认清单

请审阅本次新增的 **M7（异步场景/模型导入与可视化进度条）** 设计与调整后的 `M7 ~ M12` 路线图：
- [x] **M8 ~ M12 已确认项**：Assimp v5.4.3 扩展、独立 `TemporalAA` 阶段、M8 同步/竞态根治、M9 视觉回归前置、M10 线程模型渐进演进。
- [ ] **M7 多线程导入边界确认**：独立协调线程 + `FTaskGraph` Worker 池并行执行 CPU 解析/Meshlet/纹理解码 + 进度条与取消，主线程负责 GPU 上传与 `EditorWorld` 安全切换。确认后即可立即开始实现 **M7**。
