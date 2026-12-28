# UnicornEngine 渲染引擎架构设计文档

> **文档状态**：v1.10（全中文 UI 示意图与固定阶段默认管线已同步定稿，待启动 M1 实施）  
> **目标平台**：Windows x64（预留 Linux 抽象层）  
> **核心技术栈**：C++20 / Vulkan 1.3+ / HLSL (主力, DXC) + Slang 双兼容 -> SPIR-V / CMake  
> **参考架构**：Unreal Engine 5（三线程、Scene/Proxy 隔离、RHI、RDG、命名规范）+ NVIDIA Falcor（可视化 Render Graph）

---

## 目录

1. [设计愿景、核心目标与技术栈选型](#1-设计愿景核心目标与技术栈选型)
2. [UE 对齐命名规范与工程目录结构](#2-ue-对齐命名规范与工程目录结构)
3. [三线程渲染架构（Game / Render / RHI Thread）](#3-三线程渲染架构game--render--rhi-thread)
4. [Vulkan RHI 与 Bindless 底层抽象](#4-vulkan-rhi-与-bindless-底层抽象)
5. [资产管线与模型导入系统（OBJ / FBX / glTF）](#5-资产管线与模型导入系统obj--fbx--gltf)
6. [核心渲染管线（可见性阶段 + 延迟着色阶段）](#6-核心渲染管线可见性阶段--延迟着色阶段)
7. [全局光照算法（SSGI & DDGI）](#7-全局光照算法ssgi--ddgi)
8. [额外特效子系统设计](#8-额外特效子系统设计)
9. [双运行模式（Editor Mode & Game Mode）](#9-双运行模式editor-mode--game-mode)
10. [Falcor 风格可视化特效图与默认渲染管线](#10-falcor-风格可视化特效图与默认渲染管线)
11. [分阶段实施路线图与审阅确认清单](#11-分阶段实施路线图与审阅确认清单)

---

## 1. 设计愿景、核心目标与技术栈选型

### 1.1 定位与取舍原则

UnicornEngine 是一个基于 **C++20** 与 **Vulkan 1.3+** 的现代化、模块化实时渲染引擎。设计的核心原则是 **“形似 UE、神取精髓、轻量可控”**：

- **保留并对齐 UE 的核心设计**：
  - 严格对齐 UE 的类型前缀与命名习惯（`U`/`A`/`F`/`I`/`E`/`T`/`S`、`b` 布尔前缀、`PascalCase`、`.usf/.ush` Shader 后缀）。
  - 保留 UE 经典的 **Game / Render / RHI 三线程模型** 与 **Scene / SceneProxy 数据隔离机制**。
  - 保留与后端无关的 **RHI 抽象层** 与 **RDG（Render Dependency Graph）** 自动资源生命周期、Barrier 推导及显存别名规划机制。
- **剔除非渲染核心负担（不照抄 UE）**：
  - 不引入 UnrealHeaderTool（UHT）代码生成与庞大反射系统，改用轻量级 C++ 宏/模板元数据注册（专为序列化、Details Inspector 与 Render Graph 自省服务）。
  - 不引入蓝图虚拟机、网络复制（Replication）、混沌物理（预留 `IPhysicsScene` 抽象接口，支持后续无缝接入 `JoltPhysics` 等后端）与庞杂的编辑器工具集，确保编译速度快、代码结构清晰、调试链路短。

### 1.2 需求追踪矩阵

| 编号 | 用户定制化需求 | 对应架构模块 | 详见章节 |
| :--- | :--- | :--- | :--- |
| R1 | 游戏线程、渲染线程、RHI 线程三线程模型 | `Core` / `RenderCore` / `VulkanRHI` | [第 3 章](#3-三线程渲染架构game--render--rhi-thread) |
| R2 | 支持 OBJ、FBX 等常见模型导入 | `AssetCore`（`Assimp` + `meshoptimizer`） | [第 5 章](#5-资产管线与模型导入系统obj--fbx--gltf) |
| R3 | 两阶段管线：Visibility（Forward / GPU-Driven）+ Deferred Shading（Standard / Cluster-Based） | `Renderer`（标准 G-Buffer 契约 + 2×2 正交组合） | [第 6 章](#6-核心渲染管线可见性阶段--延迟着色阶段) |
| R4 | 全局光照：支持 SSGI、DDGI 两种 GI 算法 | `Renderer/GI`（支持单开或 Hybrid 混合） | [第 7 章](#7-全局光照算法ssgi--ddgi) |
| R5 | 粒子、Billboard、贴花、半透明、云、植被、骨骼动画 | `Engine` 组件层 + `Renderer` 特效 Pass | [第 8 章](#8-额外特效子系统设计) |
| R6 | 至少支持编辑器模式、游戏模式两种运行模式 | `UGameEngine` / `UEditorEngine`（`WITH_EDITOR` 隔离） | [第 9 章](#9-双运行模式editor-mode--game-mode) |
| R7 | Falcor 风格可视化特效图 UI（输入/输出/私有资源与 RAM/VRAM 占用/`Ctrl+Hover` 提示/默认管线） | `UnicornEditor/RenderGraphEditor` + `FRenderPassDesc` | [第 10 章](#10-falcor-风格可视化特效图与默认渲染管线) |
| R8 | 命名风格参考 UE 并保持对齐 | 全局编码规范 | [第 2 章](#2-ue-对齐命名规范与工程目录结构) |

### 1.3 核心技术栈与第三方库选型

| 领域 | 选型 | 选型理由 |
| :--- | :--- | :--- |
| 语言与构建 | C++20 + CMake 3.28+ + Ninja | 现代化语言特性（`concepts`、`std::span`、`std::jthread`），快速增量编译 |
| 图形 API | Vulkan 1.3+（`volk` 动态加载） | 启用 Dynamic Rendering、Sync2、Timeline Semaphores、Bindless、BDA |
| 显存分配 | Vulkan Memory Allocator (`VMA`) | 成熟稳定的 Vulkan 显存池、对齐与 Transient Aliasing 支撑 |
| 窗口与输入 | `SDL3`（或 `GLFW`） | 跨平台窗口、事件、Vulkan Surface 与高 DPI 缩放支持 |
| 数学库 | 自研 UE 风格封装（`FVector`/`FMatrix`/`FQuat`/`FRotator`）底层基于 `GLM` 或 SIMD | 采用 **UE 标准左手坐标系、Z-Up（1 单位 = 1 cm）**，对外保持 UE API 语义一致 |
| Shader 管线 | `IShaderCompiler` 双后端：`HLSL`（`.usf`/`.ush` + `DXC`，核心管线主力）+ `Slang`（`.slang` + `libslang`，一等扩展）→ 统一 `SPIR-V` + `SPIRV-Reflect` | Vulkan SDK 1.3.296+ 同时自带 DXC 与 Slang，无额外 SDK 负担；核心管线贴近 UE，新算法可自由选用 Slang |
| 模型导入 | `Assimp` | 统一覆盖 OBJ / FBX / glTF / Collada 等主流格式，解析几何、材质、场景层级与骨骼动画 |
| 物理抽象（预留） | `IPhysicsScene` 接口 + `FNullPhysicsScene` 默认空实现 | 预留 `JoltPhysics` 插件位，保持当前渲染引擎轻量无重型物理依赖 |
| 几何优化 | `meshoptimizer` + `MikkTSpace` | 顶点缓存/Overdraw 优化、自动 LOD 生成、**Meshlet 构建**、标准切线空间 |
| 纹理与压缩 | `stb_image` + `tinyexr` + `KTX-Software`（libktx） | 支持 PNG/JPG/TGA/HDR/EXR 与 GPU 原生压缩格式（BC5/BC6H/BC7） |
| 序列化与配置 | `nlohmann/json`（`.ugraph`/配置文件）+ 自研二进制归档 `FArchive`（`.uasset`） | 文本格式便于 Diff/调试，二进制缓存保证秒级加载 |
| 编辑器 UI | `Dear ImGui` (Docking) + `imgui-node-editor` + `ImGuizmo` + `ImGuiFreeType` + `Noto Sans SC` | 轻量高效、支持多面板停靠/节点编辑/3D Gizmo；搭配 `FLocalizationManager` 与开源中文字体实现默认简体中文 UI 与运行期中英切换 |
| 性能剖析 | `Tracy` + Vulkan Timestamp Queries | CPU 三线程火焰图与 GPU Pass 级耗时实时采样，直接回传特效图 UI |
| 日志与测试 | `spdlog`（封装为 `UNICORN_LOG`）+ `GoogleTest` | 线程安全异步日志；核心数学/图编译/剔除逻辑单元测试 |

---

## 2. UE 对齐命名规范与工程目录结构

### 2.1 UE 对齐命名规范

| 类别 | 规范 | 示例 | 说明 |
| :--- | :--- | :--- | :--- |
| 资产 / 对象 / 组件类 | 前缀 `U` | `UWorld`, `UStaticMesh`, `USkeletalMeshComponent` | 由对象生命周期系统管理的可序列化对象或组件 |
| 场景实体类 | 前缀 `A` | `AActor`, `ADirectionalLight`, `ACameraActor` | 可放入 `UWorld` 并拥有 `Transform` 的场景对象 |
| 渲染 / 底层 / 值类型 | 前缀 `F` | `FScene`, `FPrimitiveSceneProxy`, `FRDGBuilder`, `FVector` | 结构体、工具类、RHI/渲染核心类型、数学类型 |
| 纯虚接口类 | 前缀 `I` | `IAssetImporter`, `IRHIResource`, `IRenderGraphNode` | 不含具体数据成员的抽象接口 |
| 强类型枚举 | 前缀 `E` | `EVisibilityMode`, `EDeferredLightingMode`, `EGIMode` | 统一使用 `enum class` |
| 模板 / 容器 / 智能指针 | 前缀 `T` | `TArray`, `TMap`, `TSharedPtr`, `TRefCountPtr` | 对 `std::vector` 等做 UE 语义别名/封装，保持风格统一 |
| UI 面板 / 控件 | 前缀 `S` | `SRenderGraphEditor`, `SViewportPanel`, `SDetailsPanel` | 编辑器界面控件类 |
| 布尔变量 / 成员 | 前缀 `b` + PascalCase | `bEnableGPUDriven`, `bCastShadow`, `bIsVisible` | 强制执行，避免语义歧义 |
| 变量 / 函数 / 类名 | PascalCase | `UpdateTransform()`, `LightGridBuffer`, `FrameIndex` | 局部/成员变量均采用 PascalCase |
| 成员变量作用域 | 无 `m_` 前缀（仅布尔加 `b`） | `VertexCount`, `bInitialized` | 与 UE 官方规范完全一致 |
| 宏与编译开关 | 全大写下划线 | `WITH_EDITOR`, `UNICORN_LOG`, `ENQUEUE_RENDER_COMMAND` | 断言对齐 UE：`check`, `checkf`, `ensure`, `verify` |
| Shader 文件 | `.usf`/`.ush`（HLSL 核心主力）/ `.slang`（Slang 一等扩展） | `VisibilityResolve.usf`, `BRDF.ush`, `CustomPass.slang` | 按文件后缀自动路由至对应编译器，最终统一产出 SPIR-V |
| 资源文件后缀 | `.uasset` / `.umap` / `.ugraph` | `SM_Chair.uasset`, `Main.umap`, `Default.ugraph` | 二进制缓存、场景文件、特效图 JSON 描述 |

### 2.2 核心宏与容器别名约定

```cpp
// Source/Runtime/Core/Public/CoreMinimal.h 示意
#pragma once

// 容器与智能指针别名（初期直接映射 STL，保持接口简洁且可随时替换内存分配器）
template<typename T> using TArray = std::vector<T>;
template<typename K, typename V> using TMap = std::unordered_map<K, V>;
template<typename T> using TSet = std::unordered_set<T>;
template<typename T> using TSharedPtr = std::shared_ptr<T>;
template<typename T> using TWeakPtr = std::weak_ptr<T>;
template<typename T> using TUniquePtr = std::unique_ptr<T>;
template<typename T> using TOptional = std::optional<T>;
using FString = std::string;
using FName = uint64_t; // 配合全局 FNamePool 做 O(1) 字符串哈希比较

// 日志与断言（对齐 UE）
#define UNICORN_LOG(Category, Verbosity, Format, ...) ...
#define check(Expr) ...
#define checkf(Expr, Format, ...) ...
#define ensure(Expr) ...
```

### 2.3 模块依赖分层

模块间保持严格的单向依赖（DAG），Runtime 模块绝不反向依赖 Editor 模块，保证 Game Mode 发布构建完全剔除编辑器代码：

```mermaid
flowchart TB
    Core["Core (Math / Containers / TaskGraph / Logging / FArchive)"]
    RHI["RHI (FDynamicRHI / FRHICommandList / Resource Interfaces)"]
    VulkanRHI["VulkanRHI (FVulkanDynamicRHI / VMA / Bindless / Sync2)"]
    RenderCore["RenderCore (Shader Compiler / FRDGBuilder / RenderThread)"]
    AssetCore["AssetCore (Importers / Meshoptimizer / Meshlet / Cook Cache)"]
    Renderer["Renderer (FScene / Visibility / Deferred / GI / Effects)"]
    Engine["Engine (UWorld / AActor / Components / UGameEngine)"]
    Editor["UnicornEditor (UEditorEngine / ImGui / RenderGraphEditor)"]
    Game["UnicornGame (Standalone Game Entry)"]

    RHI --> Core
    VulkanRHI --> RHI
    RenderCore --> RHI
    AssetCore --> Core
    AssetCore --> RenderCore
    Renderer --> RenderCore
    Renderer --> AssetCore
    Engine --> Renderer
    Engine --> AssetCore
    Editor --> Engine
    Game --> Engine
```

### 2.4 工程目录树

工程目录对渲染与特效模块采用 **“先按特效/算法纵向隔离，内部再划分 `Cpp/` 与 `Shaders/`”** 的组织方式，确保每个特效的 C++ 实现与对应 Shader（`.usf`/`.ush`/`.slang`）完全内聚，互不混杂：

```text
UnicornEngine/
├── CMakeLists.txt
├── cmake/                              # 工具链与第三方依赖配置
├── Docs/
│   └── EngineArchitectureDesign.md     # 本架构设计文档
├── Content/
│   ├── Engine/
│   │   ├── RenderGraphs/               # 内置特效图（Default.ugraph, ForwardStandard.ugraph 等）
│   │   ├── Localization/               # UTF-8 语言包（zh-CN.json 默认中文, en-US.json）
│   │   ├── Fonts/                      # 中文字体（NotoSansSC-Regular.ttf）与图标字体（Lucide / FontAwesome）
│   │   ├── Materials/                  # 默认材质、网格图标、噪声贴图
│   │   └── Meshes/                     # 基础几何体、SkySphere
│   └── Samples/                        # 测试场景与 OBJ/FBX/glTF 示例资产
├── cache/                              # 引擎生成的缓存目录（Assets / Shaders / Pipelines，已加入 .gitignore）
├── ThirdParty/                         # volk, VMA, SDL3, assimp, meshoptimizer, ImGui, Tracy...
└── Source/
    ├── Runtime/
    │   ├── Core/                       # Public/ & Private/：基础类型、数学、FArchive、线程池、日志、FLocalizationManager / FText
    │   ├── RHI/                        # Public/ & Private/：后端无关 RHI 接口与命令列表
    │   ├── VulkanRHI/                  # Public/ & Private/：Vulkan 1.3+ 实现、VMA、Swapchain、PSO Cache
    │   ├── RenderCore/                 # 保持单一 UE 风格模块，内部同样按子功能分目录并区分 Cpp/ 与 Shaders/
    │   │   ├── RenderingThread/
    │   │   │   └── Cpp/                # Public/ & Private/：RenderThread, ENQUEUE_RENDER_COMMAND, FFrameEndSync
    │   │   ├── ShaderSystem/
    │   │   │   └── Cpp/                # Public/ & Private/：IShaderCompiler, FDxcShaderCompiler, FSlangShaderCompiler, SPIRV-Reflect, HotReload
    │   │   ├── RenderGraph/
    │   │   │   ├── Cpp/                # Public/ & Private/：FRDGBuilder, FRenderPass, FRenderPassDesc, FRenderGraphAsset
    │   │   │   └── Shaders/            # Blit.usf, CopyTexture.usf, PinDebugVisualize.usf
    │   │   └── Common/
    │   │       ├── Cpp/                # Public/ & Private/：FRenderResource, FRenderTargetPool, GlobalUniforms
    │   │       └── Shaders/            # FullscreenTriangle.usf, Platform.ush, CommonTypes.ush
    │   ├── AssetCore/                  # 同样按子功能分目录，内部区分 Cpp/ 与 Shaders/
    │   │   ├── AssetTypes/
    │   │   │   └── Cpp/                # Public/ & Private/：UStaticMesh, USkeletalMesh, USkeleton, UAnimSequence, UMaterial, UTexture
    │   │   ├── Importers/
    │   │   │   └── Cpp/                # Public/ & Private/：IAssetImporter, FAssimpImporter, 纹理导入 (stb/tinyexr/KTX2)
    │   │   ├── MeshProcessing/
    │   │   │   └── Cpp/                # Public/ & Private/：坐标系归一化 [左手 Z-Up/1cm], MikkTSpace, meshoptimizer (LOD/Meshlet)
    │   │   ├── TextureProcessing/
    │   │   │   ├── Cpp/                # Public/ & Private/：Mipmap 生成、BC 压缩、HDRI→Cubemap 烘焙
    │   │   │   └── Shaders/            # EquirectToCube.usf, MipGen.usf
    │   │   └── AssetRegistry/
    │   │       └── Cpp/                # Public/ & Private/：FAssetRegistry, FAssetStreamManager, .uasset 二进制缓存归档
    │   ├── Renderer/                   # 先按特效/算法分目录，每个目录内再分 Cpp/ 与 Shaders/
    │   │   ├── Common/                 # 跨特效共享基础设施
    │   │   │   ├── Cpp/                # Public/ & Private/：FScene, FGPUScene, FSceneRenderer, FDefaultRenderGraph
    │   │   │   └── Shaders/            # HLSL/Slang 兼容公共头文件（Common.ush, BRDF.ush, Bindless.ush, GPUScene.ush, Math.ush）
    │   │   └── Features/               # 先按目标/特效分组；同目标多实现放同一父目录下，各实现内再分 Cpp/ 与 Shaders/
    │   │       ├── Visibility/         # 可见性阶段（共享 G-Buffer 契约，特效图可热切换）
    │   │       │   ├── Common/         # Cpp/：共享接口与 G-Buffer 输出契约（可选）
    │   │       │   ├── Forward/
    │   │       │   │   ├── Cpp/        # Public/ & Private/：FForwardVisibilityPass, FMeshDrawCommand
    │   │       │   │   └── Shaders/    # DepthPrePass.usf, BasePass.usf
    │   │       │   └── GPUDriven/
    │   │       │       ├── Cpp/        # Public/ & Private/：FGPUDrivenVisibilityPass
    │   │       │       └── Shaders/    # InstanceCull.usf, MeshletCull.usf, BuildHiZ.usf, VisibilityResolve.usf
    │   │       ├── DeferredLighting/   # 延迟着色阶段（统一消费 G-Buffer，特效图可热切换）
    │   │       │   ├── Standard/
    │   │       │   │   ├── Cpp/        # Public/ & Private/：FStandardDeferredLightingPass
    │   │       │   │   └── Shaders/    # DirectionalLight.usf, LocalLightVolume.usf
    │   │       │   └── Clustered/
    │   │       │       ├── Cpp/        # Public/ & Private/：FClusteredDeferredLightingPass
    │   │       │       └── Shaders/    # ClusterAABBBuild.usf, ActiveClusterMark.usf, ClusterLightCull.usf, ClusteredLighting.usf
    │   │       ├── GlobalIllumination/ # 全局光照阶段（支持单开或 Hybrid 混合）
    │   │       │   ├── SSGI/
    │   │       │   │   ├── Cpp/        # Public/ & Private/：FSSGIPass
    │   │       │   │   └── Shaders/    # SSGIRayMarch.usf, SSGITemporal.usf, SSGISpatialDenoise.usf
    │   │       │   └── DDGI/
    │   │       │       ├── Cpp/        # Public/ & Private/：FDDGIPass (Probe Volume + RayQuery / Cubemap Fallback)
    │   │       │       └── Shaders/    # DDGIRayTrace.usf, DDGIUpdateIrradiance.usf, DDGIUpdateVisibility.usf, DDGIEvaluate.usf
    │   │       ├── Translucency/       # 半透明阶段（默认 SortedForward，可选切换 WBOIT）
    │   │       │   ├── SortedForward/
    │   │       │   │   ├── Cpp/        # Public/ & Private/：FSortedTranslucencyPass
    │   │       │   │   └── Shaders/    # TranslucencyForward.usf
    │   │       │   └── WBOIT/
    │   │       │       ├── Cpp/        # Public/ & Private/：FWBOITTranslucencyPass
    │   │       │       └── Shaders/    # WBOITAccumulate.usf, WBOITComposite.usf
    │   │       ├── Shadow/
    │   │       │   ├── Cpp/            # Public/ & Private/：FShadowPass (CSM + Local Shadow Atlas)
    │   │       │   └── Shaders/        # ShadowDepth.usf, ShadowFilter.ush
    │   │       ├── LightingComposite/
    │   │       │   ├── Cpp/            # Public/ & Private/：FLightingCompositePass
    │   │       │   └── Shaders/        # LightingComposite.usf
    │   │       ├── DeferredDecal/
    │   │       │   ├── Cpp/            # Public/ & Private/：FDeferredDecalPass
    │   │       │   └── Shaders/        # DeferredDecal.usf
    │   │       ├── Particle/
    │   │       │   ├── Cpp/            # Public/ & Private/：FParticleRenderPass
    │   │       │   └── Shaders/        # ParticleEmit.usf, ParticleSimulate.usf, ParticleSort.usf, ParticleRender.usf
    │   │       ├── Billboard/
    │   │       │   ├── Cpp/            # Public/ & Private/：FBillboardRenderPass
    │   │       │   └── Shaders/        # Billboard.usf
    │   │       ├── SkyAndVolumetricCloud/
    │   │       │   ├── Cpp/            # Public/ & Private/：FSkyAtmospherePass, FVolumetricCloudPass
    │   │       │   └── Shaders/        # SkyAtmosphereLUT.usf, VolumetricCloud.usf
    │   │       ├── Foliage/
    │   │       │   ├── Cpp/            # Public/ & Private/：FFoliageRenderPass (GPU-Driven + LOD/Impostor)
    │   │       │   └── Shaders/        # FoliageWind.ush, FoliageSSS.ush
    │   │       ├── SkeletalSkinning/
    │   │       │   ├── Cpp/            # Public/ & Private/：FComputeSkinningPass
    │   │       │   └── Shaders/        # ComputeSkinning.usf
    │   │       └── PostProcess/
    │   │           ├── Cpp/            # Public/ & Private/：FTAA, FAutoExposure, FBloom, FToneMapping
    │   │           └── Shaders/        # TAA.usf, AutoExposure.usf, Bloom.usf, ToneMapping.usf
    │   └── Engine/                     # 按子功能分目录，内部统一使用 Cpp/
    │       ├── Framework/
    │       │   └── Cpp/                # Public/ & Private/：UEngine, UGameEngine, FEngineLoop, FViewport, 输入路由
    │       ├── World/
    │       │   └── Cpp/                # Public/ & Private/：UObject, UWorld, ULevel, AActor
    │       ├── Components/
    │       │   └── Cpp/                # Public/ & Private/：USceneComponent, UPrimitiveComponent, Mesh/Light/Camera/Particle/Billboard/Decal/Cloud/Foliage 组件
    │       └── Physics/
    │           └── Cpp/                # Public/ & Private/：IPhysicsScene, FNullPhysicsScene（预留 JoltPhysics 接入位）
    ├── Editor/
    │   └── UnicornEditor/              # 按编辑器功能分目录，内部区分 Cpp/ 与 Shaders/（隔离编辑器 Shader，不污染 Runtime）
    │       ├── Framework/
    │       │   └── Cpp/                # Public/ & Private/：UEditorEngine, ImGui Docking 主框架, 菜单与快捷键
    │       ├── Viewport/
    │       │   ├── Cpp/                # Public/ & Private/：SViewportPanel, 自由相机, ImGuizmo, GPU Picking
    │       │   └── Shaders/            # EditorGrid.usf, SelectionOutline.usf, ObjectPicking.usf
    │       ├── RenderGraphEditor/
    │       │   └── Cpp/                # Public/ & Private/：SRenderGraphEditor (固定全阶段拓扑画布, 右键替换阶段实现, 空实现置灰直通, Ctrl+Hover 卡片, Pin 探针)
    │       ├── Panels/
    │       │   └── Cpp/                # Public/ & Private/：SOutlinerPanel, SDetailsPanel, SContentBrowserPanel, SProfilerPanel
    │       └── PIE/
    │           └── Cpp/                # Public/ & Private/：Play-In-Editor 世界克隆、运行态隔离与回滚
    └── Programs/                       # 极薄启动壳子（仅 Main.cpp 等入口代码，无需进一步拆分）
        ├── UnicornGame/                # Game Mode 可执行入口（WITH_EDITOR=0）
        └── UnicornEditorApp/           # Editor Mode 可执行入口（WITH_EDITOR=1）
```

> **目录隔离规范（`RenderCore`、`AssetCore`、`Renderer`、`Engine` 与 `UnicornEditor` 统一遵循）**：
> 1. **纵向自包含**：上述各模块内部子功能及 `Renderer/Features/` 中每个算法实现各自独立成目录，目录内严格划分 `Cpp/` 与 `Shaders/`（按需存在，支持 `.usf` 与 `.slang` 并存），增删维护互不干扰；`Programs/` 仅为极薄入口壳子，不额外拆分。
> 2. **同目标多实现归类**：同一渲染目标的不同算法实现收拢在同一父目录下（自然对应特效图中的 Variant Switcher 变体切换，如 `Visibility/{Forward, GPUDriven}`、`DeferredLighting/{Standard, Clustered}`、`GlobalIllumination/{SSGI, DDGI}`、`Translucency/{SortedForward, WBOIT}`），各实现独立维护 `Cpp/` 与 `Shaders/`，目标内共享接口或契约置于该父目录的 `Common/`。
> 3. **禁止跨特效私有依赖**：不同特效或不同实现的 `Shaders/` 严禁互相直接 `#include` 私有文件；跨模块底层定义上提至 `RenderCore/Common/Shaders/`，跨特效渲染定义上提至 `Renderer/Common/Shaders/`；编辑器私有 Shader 隔离在 `Editor/UnicornEditor/*/Shaders/` 中，绝不污染 Runtime。
> 4. **自动发现与注册**：CMake 与 `IShaderCompiler` 递归扫描 `RenderCore/*/`、`AssetCore/*/`、`Renderer/Features/**/`、`Engine/*/` 与 `Editor/UnicornEditor/*/`，统一挂载 C++ 源码目标与 Shader 虚拟路径（任意子目录存在 `Shaders/` 即自动挂载与监听热重载）。

---

## 3. 三线程渲染架构（Game / Render / RHI Thread）

引擎采用与 UE 高度一致的 **Game Thread（GT）— Render Thread（RT）— RHI Thread（RHIT）三线程流水线**，并辅以 `FTaskGraph` Worker 线程池处理可并行的 CPU 密集任务。

### 3.1 线程职责边界与数据所有权

| 线程 | 名称 | 核心职责 | 独占数据（禁止跨线程直接读写） |
| :--- | :--- | :--- | :--- |
| **Game Thread** | `GameThread` | 窗口事件与输入采样、`UWorld`/`AActor`/`UActorComponent` Tick、物理/动画逻辑更新、组件变换脏标记收集、编辑器 UI 状态逻辑、发起场景更新命令 | `UWorld`、`AActor`、`UActorComponent`、资产逻辑状态 |
| **Render Thread** | `RenderThread` | 消费 GT 命令更新 `FScene` 镜像（Proxy）；编译 `FRDGBuilder`（裁剪/别名/依赖）；在 Forward 模式下执行 CPU 剔除与 `FMeshDrawCommand` 收集；在 GPU-Driven 模式下管理 `FGPUScene` 增量上传；录制后端无关的 `FRHICommandList` | `FScene`、`FPrimitiveSceneProxy`、`FLightSceneProxy`、`FViewState`、RDG Graph 实例 |
| **RHI Thread** | `RHIThread` | 消费 `FRHICommandList`；通过 `FVulkanDynamicRHI` 翻译并录制 `VkCommandBuffer`；更新 Bindless Descriptor Set；管理 PSO Cache 与 Automatic Barriers；执行 `vkQueueSubmit` 与 `vkQueuePresentKHR` | `VkCommandBuffer`、`VkDescriptorSet`、Vulkan PSO Cache、`VkQueue`、Swapchain |
| **Worker 池** | `FTaskGraph` | 并行任务：骨骼动画姿势评估、粒子 CPU 模拟、并行 `FMeshDrawCommand` 生成、异步模型导入与贴图解码、Shader 并行编译 | 无固定场景状态，通过 Task 依赖图同步 |

### 3.2 帧流水线交叠并行时序

通过 `MaxFramesInFlight = 2`（双帧在途，可选 3 帧）与帧尾栅栏控制背压，实现 GT 处理 `Frame N`、RT 构建 `Frame N-1`、RHIT 录制与 GPU 执行 `Frame N-2` 的流水线并行：

```mermaid
sequenceDiagram
    participant GT as Game Thread (Frame N)
    participant RT as Render Thread (Frame N-1)
    participant RHIT as RHI Thread (Frame N-2)
    participant GPU as GPU Queue (Vulkan)

    GT->>GT: Poll Input / Tick UWorld & Components
    Note over RT: Build RDG / Update FGPUScene / Record FRHICommandList
    Note over RHIT: Translate FRHICommandList -> VkCommandBuffer
    Note over GPU: Execute Previous Frame Work

    GT->>RT: ENQUEUE_RENDER_COMMAND (Dirty Proxies & FSceneView)
    RT->>RHIT: Submit FRHICommandList Packet
    RHIT->>GPU: vkQueueSubmit (Signal TimelineSemaphore)
    RHIT->>GPU: vkQueuePresentKHR

    GT->>RT: FFrameEndSync::Sync() (Limit GT lead <= 1 frame)
    RHIT->>GPU: Wait TimelineSemaphore (Frame N-2 - MaxFramesInFlight)
    RHIT->>RHIT: Flush FDeferredDeletionQueue (Safe Destroy)
```

### 3.3 线程通信、同步与安全内存管理

1. **GT -> RT 通信（`ENQUEUE_RENDER_COMMAND`）**
   - 沿用 UE 风格的 Lambda 命令投递宏，底层写入无锁多生产者单消费者（MPSC）环形缓冲区 `FRenderCommandPipe`（使用块分配器，避免每条命令触发堆 `new/delete`）。
   - 场景对象与渲染镜像严格隔离：GT 绝不直接修改 `FPrimitiveSceneProxy`，必须通过投递命令在 RT 上异步执行更新：
     ```cpp
     ENQUEUE_RENDER_COMMAND(UpdatePrimitiveTransform)(
         [Proxy, NewLocalToWorld](FRHICommandListImmediate& RHICmdList)
         {
             Proxy->SetTransform_RenderThread(NewLocalToWorld);
         });
     ```
2. **RT -> RHIT 通信（`FRHICommandList` Packet）**
   - RT 录制抽象的后端无关指令（`FRHICommandDrawIndexed`、`FRHICommandDispatch`、`FRHICommandTransition` 等）到线形内存分配器（Linear Page Allocator）中。
   - Pass 结束或到达分块阈值时，直接移交指令链指针给 RHIT 消费，零数据拷贝；支持关闭 `bEnableRHIThread`（退化为双线程或单线程调试模式，方便定位 Vulkan 验证层报错）。
3. **帧同步与背压机制**
   - `FRenderCommandFence`：在关卡切换、销毁资产或编辑器截图等需要强同步的时刻阻塞等待 RT/RHIT 执行到特定命令点。
   - `FFrameEndSync`：每帧结尾通过 `TimelineSemaphore` 与 Atomic 帧计数器限制 GT 最多领先 RT **1 帧**，RHIT 与 GPU 最多在途 **`MaxFramesInFlight = 2` 帧**，防止命令队列无限堆积导致延迟暴涨和显存飙升。
4. **GPU 资源延迟销毁（`FDeferredDeletionQueue`）**
   - 任何 `VkBuffer`、`VkImage`、`VkImageView`、`VkPipeline` 在销毁时不立即调用 `vkDestroy*`，而是附带当前提交的 `TimelineValue` 压入延迟销毁队列。
   - 每帧 RHIT 查询 `vkGetSemaphoreCounterValue`，仅当 GPU 已确认执行完毕对应帧号后才真正释放 Vulkan 句柄与 VMA 分配。
5. **每帧动态数据分配（Per-Frame Ring Buffer）**
   - Uniform/Constant 数据（如 `FViewUniformBuffer`、临时骨骼矩阵、ImGui 顶点）从按 `FrameIndex % MaxFramesInFlight` 切分的 Host-Visible Mapped Ring Buffer 线性申请，无需逐帧锁定或拷贝。

---

## 4. Vulkan RHI 与 Bindless 底层抽象

### 4.1 `FDynamicRHI` 与 `FVulkanDynamicRHI`

RHI 层定义一套干净的面向对象与命令式接口（对齐 UE `RHI` 模块），使 `Renderer` 层完全不直接 `#include <vulkan/vulkan.h>`：

- **核心接口**：`FDynamicRHI`（创建资源、查询设备能力、管理 Swapchain）、`FRHICommandList`（命令录制）、`FRHICommandListImmediate`（RT 侧提交与即时操作）。
- **核心资源抽象**：
  - `FRHIBuffer`（支持 Vertex / Index / Uniform / Storage / Indirect / AccelerationStructure / BDA 地址查询）
  - `FRHITexture`（2D / 3D / Cube / TextureArray，封装 Format、Usage、Mip/Layer、Layout 跟踪状态）
  - `FRHISampler`（缓存池去重复用）
  - `FRHIGraphicsPipelineState` / `FRHIComputePipelineState` / `FRHIRayTracingPipelineState`
  - `FRHIAccelerationStructure`（BLAS / TLAS，供 DDGI 与未来扩展使用）
  - `FRHIGPUFence` / `FRHITimestampQueryPool`

### 4.2 Vulkan 1.3+ 特性基线与扩展分层

| 层级 | Vulkan 特性 / 扩展 | 用途与收益 | 缺失时降级策略 |
| :--- | :--- | :--- | :--- |
| **必需基线** | Vulkan 1.3 Dynamic Rendering | 彻底消除传统 `VkRenderPass` / `VkFramebuffer` 组合爆炸 | 不支持则启动报错 |
| **必需基线** | Synchronization2 (`vkCmdPipelineBarrier2`) | 更清晰精准的阶段/访问掩码，配合 RDG 自动 Barrier 生成 | 不支持则启动报错 |
| **必需基线** | Timeline Semaphores | 统一驱动 CPU-GPU 进度追踪、异步队列同步与延迟销毁 | 不支持则启动报错 |
| **必需基线** | Descriptor Indexing (Bindless) | 全局单一常驻 Descriptor Set（`Textures[]`、`Samplers[]`、`Buffers[]`），支持 `UPDATE_AFTER_BIND` 与 `PARTIALLY_BOUND` | 不支持则启动报错 |
| **必需基线** | Buffer Device Address (`BDA`) | GPU-Driven 与光追 Shader 直接通过 64 位地址访问缓冲区 | 不支持则启动报错 |
| **可选加速** | `VK_EXT_mesh_shader` | GPU-Driven 模式下直接执行 Task + Mesh Shader 光栅化 Meshlet | 自动回退至 Compute Culling + `vkCmdDrawIndexedIndirectCount` |
| **可选加速** | `VK_KHR_acceleration_structure` + `VK_KHR_ray_query` | DDGI 硬件内联光线追踪，支持动态骨骼/实例化 TLAS | **自动降级为低频 Probe Cubemap / Sky fallback**（详见第 7 章） |
| **调试增强** | `VK_EXT_debug_utils` + Validation Layers | 为每个 Vulkan 对象/Pass 打上语义标签（RenderDoc/Nsight 可读） | Release 默认关闭 |

### 4.3 Bindless 资源绑定架构

摒弃每 DrawCall 切换多组 DescriptorSet 的旧模式，采用现代 **全局 Bindless Descriptor Heap + Push Constants** 策略：

- `Set 0`（全局常驻，引擎启动创建）：
  - `Binding 0`: `Texture2D/3D/Cube BindlessTextures[]`（如容量 16,384，涵盖所有 SRV）
  - `Binding 1`: `SamplerState BindlessSamplers[]`（如容量 64，常用采样器预设）
  - `Binding 2`: `RWTexture2D/3D BindlessUAVs[]`（用于 Compute 读写）
  - `Binding 3`: `ByteAddressBuffer BindlessBuffers[]`（可选补充，大结构直接走 BDA）
- `Push Constants`（≤ 128 字节）：仅传递 `FrameUBAddress`、`PassConstantsAddress`、资源 Bindless Index 或 Instance 起始偏移。
- **收益**：极大减少 Descriptor 分配与绑定开销，使 GPU-Driven 能够单次 Indirect Draw 绘制整个场景上千种材质。

### 4.4 显存管理架构（基于 VMA）

`FVulkanMemoryManager` 将显存划分为 4 类池：

1. **Persistent Pool**：静态网格 VB/IB、纹理、Global `FGPUScene` SSBO、DDGI Probe Atlas 等常驻资源。
2. **Transient Aliasing Pool**：专供 `FRDGBuilder` 使用，通过 VMA Virtual Allocation / `vkBindImageMemory` 将生命周期不重叠的临时 RenderTarget（如中间 HDR Buffer、临时降噪 RT、Shadow Scratch）**物理显存别名复用**，显著降低峰值 VRAM。
3. **Upload Staging Ring**：Host-Visible 连续环形缓冲区，配合独立 **Transfer Queue**（若硬件支持）实现资产纹理/几何异步 DMA 上传与 Ownership Transfer。
4. **Readback Pool**：GPU -> CPU 回读（如 GPU Picking、性能查询、特效图调试导出）。

### 4.5 Shader 编译与反射系统（HLSL + Slang 双兼容）

采用 **方案 A（HLSL 主力 + Slang 双兼容）**：引擎内置核心渲染管线主力采用 **HLSL（`.usf`/`.ush`）** 保持与 UE5 生态及参考实现高度一致；同时在 `RenderCore` 层抽象 **`IShaderCompiler`**，将 **Slang（`.slang`）** 作为一等扩展支持，二者最终统一输出 **SPIR-V** 字节码，对 `VulkanRHI`、`FRDGBuilder` 及特效图完全透明：

- **双编译后端自动路由**：
  - `.usf` / `.hlsl` → **`FDxcShaderCompiler`**（调用 `DXC` 编译为 SPIR-V）
  - `.slang` → **`FSlangShaderCompiler`**（调用 `libslang` 编译为 SPIR-V）
  - 两者统一返回 `FShaderCompileOutput`（SPIR-V 字节码、统一反射数据与头文件/模块依赖列表），支持在同一个 RenderGraph 中无缝混用两种语言编写的 Pass。
- **跨语言 3 条统一契约（防止双后端分歧）**：
  1. **统一 Bindless ABI**：HLSL 与 Slang 严格遵循同一套 `Set 0` 全局 Bindless 布局（Textures / Samplers / UAVs / Buffers 的 binding 号）与 Push Constants 约定（如 BDA 指针），共享同一个 `VkPipelineLayout`。
  2. **统一反射口径**：两路产出的 SPIR-V **统一经过同一套 `SPIRV-Reflect`** 生成 `FShaderReflectionData`（Slang 额外类型信息仅作可选增强），确保 RDG 资源绑定与特效图校验只有单一事实来源。
  3. **共享公共数据结构**：跨 Pass 共享的 GPU 结构体（如 `FViewUniformData`、`FGPUSceneInstance`、`FClusterLight`）使用 **HLSL 与 Slang 语法兼容子集** 编写，统一启用 Vulkan **`scalar` block layout**（DXC `-fvk-use-scalar-layout` / Slang scalar layout）与显式对齐，避免双份维护。
- **虚拟路径、缓存与热重载**：
  - 支持与目录结构对齐的 Shader 虚拟路径挂载与 Slang 模块搜索路径（统一规则：任意模块子目录存在 `Shaders/` 即自动递归挂载）：
    - `/RenderCore/<SubModule>/` → `Source/Runtime/RenderCore/<SubModule>/Shaders/`（底层通用与 RDG 可视化 Shader，如 `FullscreenTriangle.usf`、`PinDebugVisualize.usf`）
    - `/AssetCore/<SubModule>/` → `Source/Runtime/AssetCore/<SubModule>/Shaders/`（资产预处理/烘焙 Shader，如 `EquirectToCube.usf`、`MipGen.usf`）
    - `/Engine/Common/` → `Source/Runtime/Renderer/Common/Shaders/`（全局共享 `.ush` 头文件与跨语言契约）
    - `/Features/<RelativePath>/` → `Source/Runtime/Renderer/Features/<RelativePath>/Shaders/`（递归映射各特效及同目标下的不同实现，支持 `.usf` 与 `.slang`）
    - `/Editor/<SubModule>/` → `Source/Editor/UnicornEditor/<SubModule>/Shaders/`（仅 `WITH_EDITOR=1` 启用，隔离编辑器辅助 Shader 如网格/描边/Picking，不污染 Runtime）
  - 示例：`#include "/RenderCore/Common/Platform.ush"`、`#include "/Engine/Common/BRDF.ush"`；引用自身入口时使用 `"/Features/Visibility/GPUDriven/VisibilityResolve.usf"`、`"/Features/GlobalIllumination/SSGI/SSGIRayMarch.usf"`、`"/AssetCore/TextureProcessing/EquirectToCube.usf"` 或 `"/Editor/Viewport/SelectionOutline.usf"`。
  - 支持基于 `FShaderPermutation` 的变体哈希缓存（`cache/Shaders/`）；在调试/编辑器模式下，文件监听器自动递归扫描 `RenderCore/*/Shaders/`、`AssetCore/*/Shaders/`、`Renderer/Common/Shaders/`、`Renderer/Features/**/Shaders/` 与 `Editor/UnicornEditor/*/Shaders/` 实现 **热重载（Hot Reload）**（编译失败保留旧 PSO 不崩溃）。

---

## 5. 资产管线与模型导入系统（OBJ / FBX / glTF）

### 5.1 源资产与运行时资产分离

为避免每次启动重新解析庞大的 FBX/OBJ 文本或二进制文件，管线严格区分：

- **Source Assets**（`Content/Source/` 或外部导入）：`.obj`/`.mtl`、`.fbx`、`.gltf`/`.glb`、`.png`/`.tga`/`.hdr`/`.exr`。
- **Cooked Runtime Assets**（`cache/Assets/`）：`.uasset` 自定义二进制格式，包含头部魔数、版本号、依赖资产列表、压缩后的顶点/索引/Meshlet/LOD/骨骼动画数据和 Mip 链纹理，支持零解析直接映射加载。

### 5.2 统一导入抽象与处理流水线

核心接口 `IAssetImporter` 由 **`FAssimpImporter`** 作为统一主实现继承：
- **`FAssimpImporter`**：基于 `Assimp`，统一处理 `.obj` / `.fbx` / `.gltf` / `.glb` / `.dae` 等常见格式，完整解析 StaticMesh、SkeletalMesh、Skeleton 层级、蒙皮权重、AnimSequence 关键帧曲线、PBR/Phong 材质与贴图路径、嵌入纹理及场景层级。
- 保留 `IAssetImporter` 纯虚接口抽象，未来如有极端性能或特殊格式需求，可无缝扩展或替换专用导入器。

预处理阶段严格执行 **坐标系与单位归一化**：统一转换为 **UE 左手坐标系、Z-Up、1 单位 = 1 cm**（自动处理源资产的 Y-Up → Z-Up 轴交换、Meter → cm 单位缩放及三角形绕序修正）。

```mermaid
flowchart TD
    Src["Source File (.obj / .fbx / .gltf / .dae)"] --> Importer["FAssimpImporter (Assimp: Geometry / Skeleton / Material)"]
    Importer --> Norm["Coord & Unit Normalize (UE Left-Handed Z-Up, 1 Unit = 1 cm)"]
    Norm --> Tangent["Tangent Generation (MikkTSpace)"]
    Tangent --> Opt["Mesh Optimize (Vertex Cache / Overdraw via meshoptimizer)"]
    Opt --> LOD["Auto LOD Chain Generation (LOD0 .. LOD3)"]
    LOD --> Meshlet["Meshlet Builder (<=64 verts, <=124 tris, BoundingSphere, Cone)"]
    Meshlet --> Tex["Texture Import & Compress (BC5 / BC6H / BC7 KTX2)"]
    Tex --> Cook["Serialize to Binary .uasset Cache"]
```

### 5.3 核心资产类设计

| 资产类 | 运行时渲染数据 | 关键内容说明 |
| :--- | :--- | :--- |
| `UStaticMesh` | `FStaticMeshRenderData` | 多 LOD 几何、Material Slots、`FMeshlet` 数组（Bounding Sphere + Normal Cone 用于 GPU 剔除）、AABB 局部包围盒、可选 BLAS 几何描述 |
| `USkeletalMesh` | `FSkeletalMeshRenderData` | 绑定 `USkeleton`、每顶点 4 骨骼权重与索引、Bind Pose Inverse 矩阵、MorphTarget（预留） |
| `USkeleton` | `FReferenceSkeleton` | 骨骼父子层级索引与局部参考姿势 |
| `UAnimSequence` | `FAnimDataTrack[]` | 每骨骼平移/旋转/缩放关键帧采样轨道（支持压缩与插值） |
| `UMaterial` / `UMaterialInstance` | `FMaterialRenderProxy` | 着色模型（`DefaultLit`/`FoliageSSS`/`ClearCoat`/`Unlit`/`Decal`/`Translucent`）、Scalar/Vector/Texture Bindless 参数块 |
| `UTexture2D` / `UTextureCube` | `FTextureResource` | 完整 Mip 链、色彩空间（sRGB/Linear）、BC 压缩格式、Bindless 索引句柄 |

### 5.4 异步流式加载

- 资产请求由 `FAssetStreamManager` 在后台 `FTaskGraph` 线程读取 `.uasset` 二进制文件并解码。
- 顶点/纹理数据写入 Upload Staging Ring，由独立 Vulkan Transfer Queue 执行异步拷贝完成后，通过 Timeline Semaphore 通知 RT 将资源注册进 Bindless Heap 并置为可用状态，彻底杜绝主线程加载卡顿。

---

## 6. 核心渲染管线（可见性阶段 + 延迟着色阶段）

渲染管线按照 **两阶段正交解耦** 设计：可见性阶段（2 种模式）统一输出标准 **G-Buffer 契约**，延迟着色阶段（2 种模式）统一消费该 G-Buffer 契约。因此任意组合（2 × 2 = 4 种组合）均可在特效图中无缝切换。

### 6.1 标准化 G-Buffer 布局契约

为保证 Forward Visibility 与 GPU-Driven Visibility 产物完全一致，全管线统一遵循以下 Reversed-Z G-Buffer 格式（以 1920×1080 分辨率为基准估算）：

| 缓冲区 | Vulkan 格式 | 通道定义 | 1080p 显存 |
| :--- | :--- | :--- | :--- |
| `GBufferA` | `R8G8B8A8_UNORM`（sRGB 采样或在 Resolve 解码） | `RGB`: BaseColor, `A`: Metallic | ~7.91 MB |
| `GBufferB` | `R16G16B16A16_UNORM`（或 `R10G10B10A2` 紧凑模式） | `RG`: 八面体编码 World Normal, `B`: Roughness, `A`: Specular | ~15.82 MB |
| `GBufferC` | `R8G8B8A8_UNORM` | `R`: Material AO, `G`: ShadingModelID（DefaultLit / FoliageSSS / ClearCoat / Unlit）, `BA`: CustomData（如透光强度/清漆度） | ~7.91 MB |
| `SceneDepth` | `D32_SFLOAT` | Reversed-Z 硬件深度缓冲（`Near=1.0, Far=0.0`，显著提升远距离深度精度） | ~7.91 MB |
| `MotionVector` | `R16G16_SFLOAT` | 屏幕空间像素速度（供 TAA、SSGI、体积云时域重投影） | ~7.91 MB |
| **G-Buffer 小计** | — | — | **~47.46 MB** |

*(注：若在 GPU-Driven 模式下，`VisibilityBuffer` 仅作为 Visibility 阶段内部产物存在，经 `VisibilityResolvePass` 解包后写入上述标准 G-Buffer；所有下游 Decal / Deferred / SSGI / PostProcess 无需感知上游可见性算法差异。)*

---

### 6.2 可见性阶段（Visibility Stage）双模式

#### 模式 A：Normal Forward Visibility（传统 CPU 驱动）

- **执行流程**：
  1. RT 遍历 `FScene` 中的 `FPrimitiveSceneProxy`，使用 `FTaskGraph` 并行执行视锥体剔除（Frustum Culling）与距离 LOD 选择。
  2. 为可见 Mesh 生成 `FMeshDrawCommand`，按 **PSO -> 材质 -> 深度（Front-to-Back）** 排序以最小化状态切换与 Overdraw。
  3. **`DepthPrePass`**：仅光栅化位置写 `SceneDepth`（Alpha-Masked 物体带 `discard`），激活 Reversed-Z Early-Z。
  4. **`GBufferBasePass`**：`DepthTest = Equal` 且 `DepthWrite = Off`，直接输出 `GBufferA/B/C` 与 `MotionVector`。
- **优势**：调试直观、兼容性极佳、适合低开销场景或快速验证材质/着色器。
- **局限**：DrawCall 数量随场景物体数线性增长，CPU 提交开销高。

#### 模式 B：GPU-Driven Visibility（全 GPU 剔除 + Visibility Buffer）

- **核心数据结构 `FGPUScene`**：
  - `InstanceBuffer`（SSBO）：每个场景实例的 Transform、PrevTransform、Bounds、MeshIndex、MaterialOffset、LODFlags。
  - `MeshDescriptorBuffer` / `MeshletBuffer`（SSBO）：Meshlet 顶点/三角形索引偏移、Bounding Sphere、Normal Cone 朝向锥体。
  - `MaterialTableBuffer`（SSBO）：所有材质的 Bindless 贴图索引与 Scalar/Vector 参数（支持全场景合并提交）。
- **Two-Pass Hi-Z Occlusion Culling 流程**：
  1. **Phase 1 Instance & Meshlet Culling CS**：
     - 对所有实例执行视锥剔除 + 法线锥背面剔除（Backface Cone Culling）+ 基于 **上一帧 Hi-Z Depth Pyramid** 的遮挡剔除。
     - 通过原子计数生成可见列表与 `DrawIndirectCommand` 参数；未通过 Phase 1 的实例写入 `OccludedList` 供 Phase 2 复检。
  2. **Phase 1 Rasterization**：
     - 支持 `VK_EXT_mesh_shader` 时走 Task+Mesh Shader 路径；否则走 `vkCmdDrawIndexedIndirectCount`。
     - 仅输出紧凑 **`VisibilityBuffer`（`R32_UINT` 或 `R64_UINT`，打包 `InstanceID` + `MeshletID/PrimitiveID`）** 与 `SceneDepth`（~7.91 MB / ~15.82 MB @ 1080p），**像素阶段零材质求值与零 Overdraw 着色浪费**。
  3. **Build Hi-Z Pyramid CS**：使用 SPD（Single Pass Downsampler）思想从 Phase 1 深度一次性生成本帧完整 Hi-Z Mip 链（取 Min Depth，适配 Reversed-Z）。
  4. **Phase 2 Disocclusion Culling & Rasterization**：用本帧最新 Hi-Z 重新检测 `OccludedList`，仅补画上一帧被遮挡但本帧新露出的物体（解决一帧滞后造成的“物体闪烁/消失”问题）。
  5. **`VisibilityResolvePass`（Compute / Fullscreen）**：
     - 读取 `VisibilityBuffer` 的 `InstanceID` + `PrimitiveID`，反查 `FGPUScene` 与几何缓冲。
     - 利用屏幕像素三个顶点投影坐标**解析计算重心坐标（Barycentric Coordinates）及其屏幕偏导数（`ddx`/`ddy`）**，确保纹理 Mipmap 采样完全正确。
     - 按 `ShadingModel`/材质进行可选的 Tile 分类执行或统一 Resolve，写入标准化 `GBufferA/B/C` 与 `MotionVector`。
- **优势**：CPU 近乎 O(1) DrawCall，百万级三角形、海量植被与复杂城市遮挡场景下性能大幅跃升。

---

### 6.3 延迟着色阶段（Deferred Shading Stage）双模式

#### 模式 A：Standard Deferred Shading（标准延迟着色）

- **执行流程**：
  1. **`DirectionalLightPass`**：全屏着色，结合 CSM（Cascaded Shadow Maps，4 级级联 + PCF/PCSS 软阴影）计算主方向光直接 PBR BRDF。
  2. **`LocalLightVolumePass`**：为每个点光源绘制球体代理网格、聚光灯绘制锥体代理网格，利用 Stencil Two-Sided 判定光体积覆盖像素，以 Additive Blend 累加至 `SceneColorHDR`。动态局部光源阴影采用统一 `ShadowAtlas`（如 4096×4096）。
- **特点**：光源数量少（< 32 盏）时实现简单、带宽极低；大量局部光源重叠时代理网格 Overdraw 急剧上升。

#### 模式 B：Cluster-Based Deferred Lighting（簇延迟光照）

- **3D 视空间 Cluster 划分**：默认将视锥体划分为 **`16 × 9 × 24 = 3,456` 个 Cluster**，Z 轴采用对数切分（Doom 2016 方案）保证近景高精度与远景大范围覆盖。
- **执行流程**：
  1. **`ClusterAABBBuildCS`**：相机 FOV/近远平面变化时重建每个 Cluster 的视空间 AABB（缓存复用）。
  2. **`ActiveClusterMarkCS`（可选优化）**：根据 `SceneDepth` 标记画面中实际有几何覆盖的 Cluster，跳过空 Cluster 剔除。
  3. **`ClusterLightCullingCS`**：将所有可见点光源/聚光灯/区域光（以及可选的 Clustered Decals）的包围球/锥与 Cluster AABB 求交，并行写入 `LightGridBuffer`（`offset, count`）与 `LightIndexListBuffer`（支持 **256 ~ 1024+ 盏动态光源**）。
  4. **`ClusteredDeferredLightingCS`**：按屏幕像素反查所属 Cluster，单 Pass 遍历对应光源列表，完成主方向光（CSM）+ 全部局部光（Shadow Atlas）的 PBR Cook-Torrance BRDF（及 `FoliageSSS`/`ClearCoat` 分支），一次性写入 `SceneColorHDR`。
- **额外复用价值**：生成的 `LightGrid` 与 `LightIndexList` 直接供 **半透明（Clustered Forward Translucency）** 与 **粒子受光** 共享，零重复剔除开销。

### 6.4 2 × 2 管线组合对比矩阵

| 组合 | 可见性阶段 | 延迟着色阶段 | 适用场景 |
| :--- | :--- | :--- | :--- |
| 组合 1 | Normal Forward | Standard Deferred | 极简调试基线、旧硬件验证、材质研发对照 |
| 组合 2 | Normal Forward | Cluster-Based | 中等面数但高光源密度的室内场景 |
| 组合 3 | GPU-Driven | Standard Deferred | 海量几何/植被的室外大场景（主方向光为主） |
| **组合 4（默认）** | **GPU-Driven** | **Cluster-Based** | **现代 AAA 默认管线：海量几何 + 大量动态光源** |

---

## 7. 全局光照算法（SSGI & DDGI）

引擎提供 **SSGI（屏幕空间全局光照）** 与 **DDGI（动态漫反射全局光照）** 两种互补算法，在特效图中支持 **4 种工作模式**：`Off` / `SSGI-Only` / `DDGI-Only` / `Hybrid`（推荐：近景高频遮蔽与接触反弹由 SSGI 提供，屏幕外/背面/远景由 DDGI 无缝补齐）。

### 7.1 SSGI（Screen-Space Global Illumination）

- **算法流程**：
  1. **`SSGIRayMarchCS`**（默认半分辨率 960×540，可配置 Full/Half）：
     - 基于 `GBufferB` 法线进行余弦权重半球采样（搭配 Blue Noise 时空抖动纹理）。
     - 在上一帧 **`SceneColorHDR`（含直接光与多弹射反馈）+ 本帧 Hi-Z Depth Pyramid** 上执行分层光线步进（Hierarchical Ray Marching），命中后评估 Radiance 与可选屏幕空间反射/AO。
  2. **`SSGITemporalFilterCS`**：利用 `MotionVector` 执行时域重投影，结合深度/法线拒绝阈值（Disocclusion Reject）与方差裁剪（Variance Clamp）防止拖影。
  3. **`SSGISpatialDenoiseCS`**：执行 3 迭代 **SVGF À-Trous Edge-Avoiding Wavelet Filter**（以 Depth、Normal、Luminance 为边缘保持权重），平滑噪声并保持几何锐度。
- **输入**：`SceneDepth`、`HiZPyramid`、`GBufferB`（Normal/Roughness）、`MotionVector`、`PrevSceneColorHDR`（上帧光照颜色）。
- **输出**：`SSGIIrradiance`（半/全分辨率 `R16G16B16A16_SFLOAT`）、`SSGIAO`（可选）。
- **私有持久化资源（1080p，半分辨率 960×540 估算）**：
  - `HistoryRadiance[2]`（乒乓双缓冲，`R16G16B16A16_SFLOAT`）：`2 × 4.0 MB = ~8.0 MB`
  - `HistoryMomentsLength[2]`（`R16G16B16A16_SFLOAT` 存一二阶矩 + 历史帧长度）：`2 × 4.0 MB = ~8.0 MB`
  - `PrevDepthNormal`（半分辨率上帧深度与法线，用于精确 Disocclusion）：`~4.0 MB`
  - `BlueNoiseLUT`（`128×128×64` 时空蓝噪声纹理）：`~0.5 MB`
  - **私有持久化显存小计**：`~20.5 MB`（若开全分辨率则约 `~80 MB`）
- **局限与回退**：无法捕获屏幕外及被遮挡背面的光源贡献，与 DDGI 结合（按 Hit Miss 权重混合）可彻底解决屏幕边缘黑边问题。

### 7.2 DDGI（Dynamic Diffuse Global Illumination）

- **核心原理**：在场景中布置 **3D 均匀 Probe Volume**（支持随相机滚动的 **Toroidal / Cascaded Grid**），默认示例规格为 `16 × 8 × 16 = 2,048 Probes`（支持编辑器按场景调节间距与数量）。
- **算法流程**：
  1. **`DDGIRayTracePass`**：
     - 每个 Probe 每帧发射 `N` 条（默认 128 或 256）经随机旋转矩阵扰动的 **球面斐波那契均匀射线（Spherical Fibonacci Rays）**。
     - **硬件加速路径**：优先使用 `VK_KHR_ray_query`（Inline Ray Tracing）求交场景 TLAS（包含静态网格及更新后的动态骨骼网格 BLAS），命中点计算直接光 + **采样上一帧 DDGI Irradiance Atlas 实现无限多弹射（Multi-bounce）**。
     - **无硬件光追降级路径**：当设备不支持 `VK_KHR_ray_query` 时，自动切换至 **低频 Probe Cubemap / Sky fallback**（按分帧低频渲染 Probe 环境贴图或采样天空盒，保持画面稳定可用不黑屏）。
  2. **`DDGIProbeUpdateIrradianceCS`**：将射线 Radiance 投影累加到 **八面体编码（Octahedral）Irradiance Atlas**（每 Probe `8×8` 带 1px border），进行指数移动平均（Hysteresis，如 `α = 0.97`）时域平滑。
  3. **`DDGIProbeUpdateVisibilityCS`**：记录射线击中距离与距离平方到 **Chebyshev Visibility Atlas**（每 Probe `16×16` 带 1px border），采样时执行方差阴影测试彻底杜绝墙体漏光（Light Leaking）。
  4. **`DDGIProbeRelocationCS`（可选）**：检测陷入几何体内部的无效 Probe，自动沿法线微调偏移或标记休眠以节省射线预算。
  5. **`DDGIEvaluatePass`**：在延迟着色/合成阶段，根据像素世界位置与法线三线性采样周围 8 个 Probe（结合法线偏置 + Chebyshev 权重）计算漫反射间接光。
- **输入**：`SceneDepth`、`GBufferA/B`、`TLAS`（硬件路径）、`LightBuffer`、`SkyAtmosphere`。
- **输出**：`DDGIIrradiance`（`R16G16B16A16_SFLOAT`）及供半透明/粒子直接采样的全局 Atlas SRV。
- **私有持久化资源（以 `16×8×16 = 2,048` Probes，256 rays/probe 估算）**：
  - `IrradianceAtlas[2]`（`8×8` + border 1px = `10×10`/Probe，约 `512×400` `R16G16B16A16_SFLOAT`）：`2 × 1.6 MB = ~3.2 MB`
  - `VisibilityAtlas[2]`（`16×16` + border 1px = `18×18`/Probe，约 `921×720` `R16G16_SFLOAT`）：`2 × 2.6 MB = ~5.2 MB`
  - `ProbeDataBuffer`（偏移位置 + 分类状态标志）：`~0.1 MB`
  - `RayRadianceBuffer`（本帧临时射线结果 `2048 × 256 × 16B`）：`~8.0 MB`（可归入 Transient 复用）
  - **私有持久化显存小计**：**`~8.5 MB`**（内存占用极低，适合作为全场景基础间接光）

### 7.3 GI 合成策略

在 `LightingCompositePass` 中按当前模式合成：
- `Off`：仅使用基础环境天光/IBL。
- `SSGI-Only`：直接光 + `SSGIIrradiance`（未命中像素回退 Sky IBL）。
- `DDGI-Only`：直接光 + `DDGIIrradiance`。
- `Hybrid`：`Indirect = lerp(DDGIIrradiance, SSGIIrradiance, SSGIHitConfidence)`，兼顾近景细节与大空间一致性。

---

## 8. 额外特效子系统设计

所有特效均封装为标准 UE 风格组件，并明确标注其在 Render Graph 中的插入节点：

| 特效 | 对应组件类 | 管线插入阶段 | 核心技术方案与资源协作 |
| :--- | :--- | :--- | :--- |
| **粒子系统** | `UParticleSystemComponent` | G-Buffer 之后、透明阶段 | 支持 CPU / **GPU Compute 粒子**：`EmitCS` -> `SimulateCS`（重力/Curl Noise/采样 `SceneDepth` + `GBufferB` 实现碰撞反弹）-> `Radix/Bitonic SortCS` -> `DrawIndirect`（Billboard / Ribbon / Mesh 粒子）；半透明粒子直接采样 `LightGrid` 与 `DDGI`。 |
| **Billboard** | `UBillboardComponent` | 不透明或透明阶段 | 支持 Spherical（全朝向）与 Cylindrical（绕 Z 轴锁定）模式；通过 GPU Instancing 批量绘制，服务粒子面片、远景树木 Impostor 以及编辑器光源/相机图标。 |
| **贴花（Decal）** | `UDecalComponent` | Visibility 之后、Deferred Lighting 之前 | **Deferred Decal（可选 Clustered Decal）**：绘制立方体代理网格或走 Cluster 列表，利用 `SceneDepth` 重建像素世界坐标并反投至 Decal 局部空间，按材质 Mask 选择性混合修改 `GBufferA`（Albedo）、`GBufferB`（Normal/Roughness）与 `GBufferC`（AO），无需重复渲染底层几何。 |
| **半透明** | `UMaterial`（Translucent） | Lighting Composite 与云之后 | **Clustered Forward Translucency**：复用延迟阶段生成的 `LightGrid`、`LightIndexList`、CSM 与 `DDGI`；默认从后往前排序 Alpha Blend，可选切换 **WBOIT（Weighted Blended OIT）** 解决复杂交叉透明排序瑕疵；支持基于 `SceneColorCopy` 的屏幕空间折射与色散。 |
| **体积云 & 大气** | `USkyAtmosphereComponent` / `UVolumetricCloudComponent` | 不透明合成后、半透明之前 | 基于 Bruneton 预计算大气散射 LUT（Transmittance / MultiScattering / SkyView）；云层采用 **3D Perlin-Worley Shape + Detail Noise** 执行 Ray Marching，使用 **Beer-Powder 衰减 + 双瓣 Henyey-Greenstein 相位函数**；引入 **4×4 时域棋盘重投影**（每帧仅更新 1/16 像素，复用 `MotionVector` 与 `SceneDepth` 实现与远山地形的正确遮挡融合）。 |
| **植被** | `UFoliageInstancedStaticMeshComponent` | Visibility 阶段（接入 GPU-Driven） | 海量草/树实例直接注入 `FGPUScene`，享受两遍 Hi-Z GPU 剔除；Vertex Shader 驱动层次风场摇曳（Wind Bend + Flutter）；在 `GBufferC` 标记 `ShadingModelID = FoliageSSS`，延迟着色时计算 **双面法线与背光次表面透光（Subsurface Scattering）**；支持 Dithered LOD Transition 与远景 Billboard Impostor 平滑过渡。 |
| **骨骼动画** | `USkeletalMeshComponent` | 每帧 GT/TaskGraph + RT 早期 Compute Pass | GT 派发 `FTaskGraph` 并行评估 `UAnimSequence` 骨骼姿势与 Blend 混合 -> 上传骨骼调色板矩阵至 Per-Frame Ring Buffer -> **`ComputeSkinningPass`** 实时计算变形后的顶点位置/法线/切线及 `PrevPosition`（输出精确 `MotionVector`），写入动态 VB；支持同步喂给 Forward/GPU-Driven 绘制、Shadow Pass 以及 **BLAS 动态 Refit 更新**（使动态角色参与 DDGI 光追遮挡）。 |

---

## 9. 双运行模式（Editor Mode & Game Mode）

### 9.1 `UEngine` 分层与构建隔离

通过统一的 `UEngine` 基类派生两种运行模式，编译期使用 `WITH_EDITOR` 宏彻底隔离：

- **`UGameEngine`**（`WITH_EDITOR = 0`）：面向最终发布的纯运行态程序（`UnicornGame`）。
  - 直接将后处理输出写入 Swapchain Backbuffer。
  - 加载预设 `.ugraph` 特效图（如 `Default.ugraph`），支持运行时控制台/CVar 切换参数，不含 ImGui 与编辑工具开销。
- **`UEditorEngine`**（`WITH_EDITOR = 1`）：面向研发与内容创作的编辑器程序（`UnicornEditor`）。
  - 渲染场景至离屏 **`ViewportRT`**，随后通过 ImGui Image 显示在可停靠视口面板中。
  - 托管资产导入器、Shader 热重载监听、Render Graph 可视化编辑器与性能剖析器。

### 9.2 模式核心特性对比

| 特性维度 | Editor Mode (`UEditorEngine`) | Game Mode (`UGameEngine`) |
| :--- | :--- | :--- |
| 可执行入口 | `UnicornEditorApp` | `UnicornGame` |
| 主场景渲染目标 | 离屏 `ViewportRT`（嵌入 ImGui Docking 面板） | 直连 Swapchain Backbuffer（零多余拷贝） |
| 资产加载 | 支持导入源资产（OBJ/FBX/glTF）、自动 Cook、Shader/图热重载 | 仅加载已 Cook 的 `.uasset` 与 `.ugraph` |
| 交互与调试 | 自由漫游相机、3D Gizmo（移动/旋转/缩放）、Picking | 游戏逻辑相机与玩家输入 |
| 特效图 UI | 完整可视化节点编辑、`Ctrl+Hover`、Pin 预览 | 关闭（按需支持只读性能 HUD） |
| 额外内存/CPU 开销 | ImGui + 编辑器状态 + 调试缓冲 | 零编辑器开销 |

### 9.3 编辑器核心面板布局（Dear ImGui Docking）

![UnicornEngine 编辑器主界面示意图](images/EditorMainUI_Mockup.png)

> *图：UnicornEngine 编辑器主界面布局示意图（UE5 + Dear ImGui Docking + Falcor 暗色风格）。除窗口品牌标题保留 **`UnicornEngine Editor`** 外全部中文化，集成顶部模式快捷切换、主视口、底部固定全阶段特效图（含半透明虚线置灰的空实现节点）以及内存与 GPU 剖析器。*

- **主视口 (`SViewportPanel`)**：主场景实时画面、FPS/分辨率浮层、渲染模式与引脚预览（Pin Inspection）下拉菜单、`ImGuizmo` 变换手柄、点击对象拾取（GPU ID Picking）。
- **场景大纲 (`SOutlinerPanel`)**：场景 Actor 树形层级、搜索过滤、显隐切换、创建基础光源/几何/云/体积。
- **属性检视器 (`SDetailsPanel`)**：选中 Actor/Component 的属性编辑（变换、网格、材质参数、光源、DDGI/SSGI 参数、粒子参数）。
- **内容浏览器 (`SContentBrowserPanel`)**：浏览 `Content/` 资产、拖拽模型到视口实例化、触发 OBJ/FBX/glTF 导入对话框。
- **特效图编辑器 (`SRenderGraphEditor`)**：Falcor 风格可视化特效图界面（详见第 10 章）。
- **内存与 GPU 剖析器 (`SProfilerPanel`)**：按 Pass 实时展示 GPU 耗时（ms）、私有持久化显存（Persistent VRAM）、Transient 别名显存与 VMA 分配水位。

### 9.4 PIE（Play-In-Editor）流程

1. 点击 **Play**：序列化/深拷贝当前编辑态 `UWorld` 到临时运行态 `PIEWorld`，切换输入路由与相机至玩家控制逻辑。
2. 运行中：完全复用与 Game Mode 一致的 Tick 与脚本行为，RT 仅需将渲染源 `FScene` 切换到 `PIEWorld` 对应镜像。
3. 点击 **Stop**：销毁 `PIEWorld`（通过 `FRenderCommandFence` 等待安全释放），无缝恢复原编辑态 `UWorld`，编辑数据零污染。

### 9.5 物理系统接口预留（`IPhysicsScene`）

在 `Engine` 模块的 `Physics/` 目录下预留后端无关的物理抽象，由 `UWorld` 持有。当前阶段默认绑定 `FNullPhysicsScene` 空实现，未来接入 `JoltPhysics` 等物理引擎时可做到对渲染层零侵入：

```cpp
// Source/Runtime/Engine/Physics/Cpp/Public/PhysicsScene.h 示意

using FPhysicsBodyHandle = uint64_t;

struct FPhysicsBodyDesc
{
    FTransform InitialTransform;
    FVector BoxHalfExtents;        // 示例：后续可扩展 Sphere / Capsule / Convex / TriangleMesh
    float Mass = 1.0f;
    bool bIsStatic = false;
    bool bSimulatePhysics = true;
};

class IPhysicsScene
{
public:
    virtual ~IPhysicsScene() = default;
    virtual void StepSimulation(float DeltaTime) = 0;
    virtual FPhysicsBodyHandle CreateBody(const FPhysicsBodyDesc& Desc) = 0;
    virtual void DestroyBody(FPhysicsBodyHandle Handle) = 0;
    virtual FTransform GetBodyTransform(FPhysicsBodyHandle Handle) const = 0;
    virtual void SetBodyTransform(FPhysicsBodyHandle Handle, const FTransform& NewTransform) = 0;
};

class FNullPhysicsScene final : public IPhysicsScene
{
    // 空实现：保持默认渲染引擎轻量无重型物理依赖
};
```

- **线程与数据流**：`UWorld::Tick` 在 **Game Thread** 调用 `PhysicsScene->StepSimulation(DeltaTime)`，并将更新后的刚体 `Transform` 回写至对应 `UPrimitiveComponent`；组件标脏后通过既有 `ENQUEUE_RENDER_COMMAND` 链路同步到 Render Thread 的 `FPrimitiveSceneProxy` / `FGPUScene`。

### 9.6 UI 本地化与中文化架构（Localization）

- **全面中文化约定**：
  - 除应用窗口 / 品牌标题保留 **`UnicornEngine Editor`** 外，编辑器 UI 的其余所有用户可见文案均**默认以简体中文呈现**：包括顶部菜单栏、工具栏、停靠面板标题、属性字段与枚举下拉项、特效图节点显示名与类别、端口说明、私有资源说明、`Ctrl + 鼠标悬停` 详情浮窗、状态栏与错误提示。
  - 对于业界公认的图形学缩写或计量单位（如 `SSGI`、`DDGI`、`VRAM`、`GPU`、`FPS`、`ms`、`ACES`、`Hi-Z`、`HDR`），采用 **“中文名称 (缩写)”** 或通用缩写形式（如 `屏幕空间全局光照 (SSGI)`、`私有显存 (VRAM)`），兼顾可读性与专业准确性。
  - 内部逻辑标识（如 Pass 的 `TypeName`、端口序列化 `Name`、`.ugraph` 连线键）始终保持英文不变，确保语言切换绝不破坏资产与特效图引用。
- **UE 对齐本地化机制（`FLocalizationManager` + `FText`）**：
  - 在 `Core` 模块实现轻量级 `FLocalizationManager`、`FText` 与 `LOCTEXT("Key", "默认中文")` 宏（对标 UE `NSLOCTEXT`）。
  - 语言包采用 UTF-8 JSON 存储：`Content/Engine/Localization/zh-CN.json`（默认）与 `en-US.json`。
  - 支持在菜单栏 **`视图 → 语言`** 中一键在简体中文与英文间 **热切换**，无需重启编辑器。
- **ImGui 中文与高 DPI 字体管线**：
  - 工程源码与编译器统一强制 UTF-8（MSVC `/utf-8`）。
  - 内置开源中文字体思源黑体（`Content/Engine/Fonts/NotoSansSC-Regular.ttf`；若缺失则自动回退系统微软雅黑），合并矢量图标字体（Lucide / FontAwesome），并通过 **`ImGuiFreeType`** 渲染确保高 DPI 屏幕下中文字形锐利清晰。
  - 采用按需字形烘焙（或 ImGui 动态字体图集），避免一次性全量加载生僻 CJK 字形造成显存浪费。

| 界面区域 | 保留英文 / 内部标识 | 默认中文 UI 显示 |
| :--- | :--- | :--- |
| 窗口标题 | `UnicornEngine Editor` | **`UnicornEngine Editor`**（唯一保留英文的品牌标题） |
| 顶部菜单 | `File / Edit / View / RenderGraph / Build / Help` | `文件 / 编辑 / 视图 / 特效图 / 构建 / 帮助` |
| 工具栏操作 | `Play (PIE)` / `Translate` / `Rotate` / `Scale` | `运行 (PIE)` / `移动` / `旋转` / `缩放` |
| 管线模式下拉 | `Visibility` / `Lighting` / `GI` | `可见性: GPU 驱动` / `光照: 簇延迟` / `全局光照: 混合` |
| 停靠面板标题 | `Outliner` / `Details` / `Content` / `RenderGraph` / `Profiler` | `场景大纲` / `属性检视器` / `内容浏览器` / `特效图编辑器` / `内存与 GPU 剖析器` |
| 特效图工具栏 | `Save` / `Reset Default` / `Pin Preview` | `保存` / `恢复默认管线` / `引脚预览` |

---

## 10. Falcor 风格可视化特效图与默认渲染管线

本章核心满足定制化需求 R7：**像 NVIDIA Falcor 一样，让使用者通过可视化节点图自由选择与编排整个渲染管线**，并强制每个算法模块声明清楚 **输入、输出、私有持久化资源及内存/显存占用、功能描述（支持 `Ctrl + 鼠标悬停` 浮窗）**。

### 10.1 双层图架构设计

1. **静态配置层：`FRenderGraphAsset`（`.ugraph` JSON）**
   - 存放于 `Content/Engine/RenderGraphs/`，**默认采用固定的完整全阶段槽位拓扑**（预先包含引擎所有渲染阶段槽位 `FRenderStageSlot` 与稳定的上下游数据流连线骨架）。
   - 不采用“从节点库拖入卡片 + 手动连线”的易错自由编辑模式，`.ugraph` 仅需记录：**每个阶段槽位当前选中的实现 `TypeName`（含空实现 `NullPass`）、该实现的可调参数配置，以及节点的画布排布坐标**。天然杜绝断线、端口类型错配或成环导致的黑屏与编译失败。
   - 由 `SRenderGraphEditor` 编辑器进行右键切换实现、参数调节与预设保存，支持撤销/重做与热切换（切换后下一帧在 RT 重建编译计划，无须重启引擎）。
2. **动态运行层：`FRDGBuilder`（每帧执行）**
   - 读取当前 `FRenderGraphAsset` 中各阶段槽位选中的具体实现，按固定拓扑顺序执行：
     - **空实现零开销直通（`FNullRenderPass` / Pass-Through）**：若某阶段选中了空实现，则不分配任何显存、不提交 GPU 指令，直接将输入资源透传给下游或绑定 1×1 默认回退纹理。
     - **死 Pass 裁剪（Dead-Pass Culling）**：未被最终输出（Swapchain / `ViewportRT`）或引脚预览引用的阶段自动跳过执行。
     - **资源生命周期分析与 Transient VRAM Aliasing**：计算每张临时纹理的 `[FirstPass, LastPass]` 区间，通过 VMA 别名池复用显存。
     - **自动 Barrier / Layout 插入**：基于 RDG 声明的 Read/Write 状态自动生成 Vulkan `vkCmdPipelineBarrier2`。
     - **Pass 耗时采集**：自动在每个激活 Pass 首尾插入 Vulkan Timestamp Query。

### 10.2 算法模块自省与元数据契约（C++ 核心定义）

每个算法 Pass 继承自 `FRenderPass`，**强制实现元数据描述接口**，使 UI 无需硬编码即可自动渲染端口、统计显存并生成 `Ctrl+Hover` 提示卡片：

```cpp
// Source/Runtime/RenderCore/RenderGraph/Cpp/Public/RenderPass.h 示意

enum class EPassPinDirection : uint8_t { Input, Output };
enum class EPassResourceKind : uint8_t { Texture2D, Texture3D, TextureCube, Buffer, AccelerationStructure };

struct FPassPinDesc
{
    FString Name;                   // 内部稳定英文标识，用于图连线与序列化（如 "GBufferA", "SceneDepth"）
    FText DisplayName;              // UI 显示名（默认中文，如 LOCTEXT("Pin_SceneDepth", "场景深度")）
    FText Description;              // 端口用途说明（支持本地化）
    EPassPinDirection Direction;
    EPassResourceKind Kind;
    EPixelFormat Format;            // 或 Unknown（继承上游）
    float ResolutionScale = 1.0f;   // 如 0.5f 表示半分辨率
    bool bOptional = false;         // 是否允许不连线
};

struct FPassPrivateResourceDesc
{
    FString Name;                   // 内部资源名，如 "HistoryRadiance"
    FText DisplayName;              // UI 显示名（如 LOCTEXT("Res_HistoryRadiance", "历史辐照度缓冲")）
    EPassResourceKind Kind;
    FString SpecSummary;            // 可读规格，如 "960x540 R16G16B16A16_SFLOAT x2"
    uint64_t CpuMemoryBytes = 0;    // 常驻 CPU 内存占用（RAM）
    uint64_t GpuMemoryBytes = 0;    // 常驻 GPU 显存占用（Persistent VRAM）
    bool bPersistentAcrossFrames = true;
};

struct FPassMemoryFootprint
{
    uint64_t CpuPersistentBytes = 0;     // 模块自身私有 RAM（缓存/历史状态/表格）
    uint64_t GpuPersistentBytes = 0;     // 模块自身私有持久化 VRAM（不参与 RDG 别名）
    uint64_t GpuTransientEstBytes = 0;   // 模块本帧输出的临时 VRAM 估算（参与 RDG 别名）
};

struct FRenderPassDesc
{
    FString TypeName;               // 内部唯一英文标识，如 "GPUDrivenVisibilityPass"
    FString StageId;                // 归属阶段槽位，如 "Visibility" / "DeferredLighting" / "GlobalIllumination"
    FText DisplayName;              // UI 显示名（默认中文，如 "GPU 驱动可见性"）
    FText Category;                 // 本地化分类："可见性" / "延迟着色" / "全局光照" / "特效" / "后处理"
    FText BriefDescription;         // 大致功能简介（Ctrl+Hover 顶部显示，默认中文）
    FText DetailedTooltip;          // 核心算法原理、关键参数与注意事项（默认中文）
    bool bIsNullImplementation = false; // true 表示空实现（直通/关闭该特效，零 GPU 开销）
    TArray<FPassPinDesc> Inputs;
    TArray<FPassPinDesc> Outputs;
    TArray<FPassPrivateResourceDesc> PrivateResources;
};

struct FRenderStageSlot
{
    FString StageId;                // 槽位唯一标识（如 "GlobalIllumination"）
    FText DisplayName;              // 槽位中文显示名（如 "全局光照阶段"）
    bool bAllowNullImplementation;  // 是否允许切换为空实现（如贴花/云/粒子/GI 允许，Visibility 默认不允许）
    FString DefaultPassTypeName;    // 默认选中的实现 TypeName
    TArray<FString> AvailablePassTypeNames; // 注册到该槽位的所有实现（自动填充右键切换菜单）
};

class FRenderPass
{
public:
    virtual ~FRenderPass() = default;
    virtual const FRenderPassDesc& GetDesc() const = 0;
    virtual FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const = 0;
    virtual void BuildRDG(FRDGBuilder& GraphBuilder, const FRenderPassContext& Context) = 0;
    virtual void OnDrawInspectorUI() {} // 在 Details 面板中暴露该算法专属可调参数
};
```

> **设计收益**：任何新增算法只要实现 `FRenderPass`、声明所属 `StageId` 并注册到 `FRenderStageRegistry`，就会**自动出现在对应阶段节点的右键替换菜单中、自动纳入 RAM/VRAM 内存账本、自动支持 `Ctrl+Hover` 详情提示与 GPU 耗时显示**（无需手动拖入卡片或重新连线）。

### 10.3 可视化特效图 UI 交互设计

- **基于 `imgui-node-editor` 实现**，节点标题栏按阶段配色（可见性=蓝、延迟光照=橙、全局光照=绿、特效=紫、后处理=灰），右侧显示实时 GPU 耗时（如 `0.82 ms`）。
- **核心交互特性**：
  1. **默认全阶段完整布局（零断线风险）**：画布默认展示引擎全部渲染阶段槽位（`FRenderStageSlot`）与稳定的上下游连线骨架，**无需且不支持从外部拖入卡片或手动重新连线**；用户仍可自由缩放/平移画布与拖动整理节点位置。
  2. **右键阶段替换实现（核心交互）**：在任意阶段节点上**右键单击**，弹出中文上下文菜单（`切换阶段实现 ►`），直接选择该阶段注册的任意具体算法实现，或切换为 **`空实现（关闭 / 直通）`**；切换后自动保留全部上下游连接契约并在下一帧无缝热生效。
  3. **空实现（`FNullRenderPass`）视觉与零开销表现**：切换为空实现的阶段节点保留在画布原位（便于一眼纵览全管线并随时右键重新启用），外观采用 **半透明虚线边框 + 置灰标题**（标注 `[空实现 / 已关闭]`、`0.00 ms`、`VRAM: 0 MB`）；`Ctrl + 鼠标悬停` 时明确说明当前处于关闭/直通状态、不占用显存与 GPU 时间，右键可随时切换回具体实现。
  4. **中间产物引脚探针（Pin Inspection，仿 Falcor）**：点击任意激活节点的输出引脚（如 `VisibilityBuffer`、`GBufferB`、`HiZPyramid`、`LightGrid` 热度图、`SSGIIrradiance`、`DDGIIrradiance`），即可将主视口切换为该纹理的可视化预览（支持自动 ToneMap / 法线解码 / 伪彩 / 深度线性化）。
  5. **预设管理**：顶部工具栏支持一键保存/加载 `.ugraph` 预设方案与“恢复默认管线”。

![特效图固定全阶段拓扑与右键替换阶段实现示意图](images/RenderGraph_RightClick_Mockup.png)

> *图：特效图固定全阶段拓扑与右键替换阶段实现示意图，展示默认全部阶段槽位、虚线置灰的 `延迟贴花 [空实现 / 已关闭]` 节点，以及右键 `全局光照` 节点弹出的中文切换菜单（支持热切换为混合、仅 SSGI、仅 DDGI 或零开销空实现）。*

#### 各阶段槽位与可右键切换实现清单

| 阶段槽位 (`StageId`) | 默认实现 | 可右键切换的备选实现 | 允许空实现（关闭） |
| :--- | :--- | :--- | :--- |
| `SkeletalSkinning`（骨骼蒙皮） | `ComputeSkinningPass` | — | ✅（无骨骼动画时关闭） |
| `Visibility`（可见性阶段） | `GPUDrivenVisibilityPass` | `ForwardVisibilityPass` | ❌（基础必选） |
| `DeferredDecal`（延迟贴花） | `DeferredDecalPass` | — | ✅（直通跳过） |
| `Shadow`（阴影阶段） | `ShadowPass`（CSM + Atlas） | — | ✅（无阴影模式） |
| `DeferredLighting`（延迟光照） | `ClusteredDeferredLightingPass` | `StandardDeferredLightingPass` | ❌（基础必选） |
| `GlobalIllumination`（全局光照） | `HybridGIPass`（SSGI + DDGI） | `SSGIPass` / `DDGIPass` | ✅（仅保留直接光 + 基础 IBL） |
| `LightingComposite`（光照合成） | `LightingCompositePass` | — | ❌（基础必选） |
| `SkyAndCloud`（大气与体积云） | `SkyAtmosphereAndCloudPass` | `SkyOnlyPass` | ✅（仅纯色/天空盒背景） |
| `Translucency`（半透明阶段） | `SortedForwardTranslucencyPass` | `WBOITTranslucencyPass` | ✅（跳过透明物体） |
| `ParticleAndBillboard`（粒子与公告牌） | `GPUParticleAndBillboardPass` | — | ✅（直通跳过） |
| `PostProcess`（后处理链） | `DefaultPostProcessChain`（TAA/AE/Bloom/ACES） | `MinimalToneMapPass` | ✅（直出原始 HDR/调试） |

> *说明：植被（`Foliage`）作为实例几何直接注入可见性阶段，同样可在其阶段槽位或场景组件中按需开关（`FFoliageRenderPass` ↔ 空实现）。*

### 10.4 `Ctrl + 鼠标悬停` 模块详情浮窗规范

![特效图 Ctrl+鼠标悬停详情浮窗与引脚预览示意图](images/RenderGraph_CtrlHover_Mockup.png)

> *图：全中文特效图 `Ctrl + 鼠标悬停` 模块详情浮窗与引脚预览探针示意图，展示按住 `Ctrl` 悬停 `全局光照: SSGI` 节点时弹出的输入/输出/私有持久化资源/RAM&VRAM 汇总卡片、亮青色激活眼睛图标及右下角中间产物预览窗。*

当用户在特效图编辑器中按住 **`Ctrl` 并将鼠标悬停在任意模块节点上** 时，弹出结构化只读详情浮窗（实时刷新内存与耗时数据，默认中文呈现）：

```text
+-----------------------------------------------------------------------+
|  屏幕空间全局光照 (SSGI)  [全局光照]               GPU 耗时: 1.42 ms  |
+-----------------------------------------------------------------------+
|  功能简介:                                                            |
|  基于 Hi-Z 的屏幕空间全局光照（半分辨率光线步进 + 时域重投影 + SVGF   |
|  À-Trous 空间降噪），提供近景高频间接漫反射反弹与接触遮蔽。           |
+-----------------------------------------------------------------------+
|  输入端口:                                                            |
|   • 场景深度 (SceneDepth)    [Texture2D | D32_SFLOAT         | 1.0x]  |
|   • 层次深度金字塔 (HiZ)     [Texture2D | R32_SFLOAT (Mips)  | 1.0x]  |
|   • 法线/粗糙度 (GBufferB)   [Texture2D | R16G16B16A16_UNORM | 1.0x]  |
|   • 运动矢量 (MotionVector)  [Texture2D | R16G16_SFLOAT      | 1.0x]  |
|   • 上帧光照颜色             [Texture2D | R16G16B16A16_SFLOAT| 1.0x]  |
+-----------------------------------------------------------------------+
|  输出端口:                                                            |
|   • 间接辐照度 (SSGI)        [Texture2D | R16G16B16A16_SFLOAT| 0.5x]  |
|   • 环境遮蔽 (SSGIAO, 可选)  [Texture2D | R8_UNORM           | 0.5x]  |
+-----------------------------------------------------------------------+
|  私有持久化资源:                                                      |
|   • 历史辐照度缓冲 x2        960x540 RGBA16F x2   内存: 0 KB | 显存: 8.0MB
|   • 历史矩/帧长缓冲 x2       960x540 RGBA16F x2   内存: 0 KB | 显存: 8.0MB
|   • 上帧深度法线缓冲         960x540 RGBA16F      内存: 0 KB | 显存: 4.0MB
|   • 蓝噪声查找表 (LUT)       128x128x64 R8        内存: 0 KB | 显存: 0.5MB
+-----------------------------------------------------------------------+
|  资源占用汇总 (1920x1080):                                            |
|   CPU 私有内存: 0.08 MB        |   GPU 私有持久化显存: 20.50 MB       |
|   GPU 临时显存估算: 10.20 MB (参与 RDG 显存别名复用)                  |
+-----------------------------------------------------------------------+
```

### 10.5 默认渲染管线（`Default.ugraph`）

引擎开箱即用提供 **`Default.ugraph`**。与第 10.1 / 10.3 节模型完全一致，图中**每个渲染阶段严格对应一个固定槽位节点**（不再并排画多个分叉的替代节点）；右键点击任一槽位即可在默认实现、备选实现与空实现（`FNullRenderPass`）之间热切换：

```mermaid
flowchart TD
    SkeletalSkinning["骨骼蒙皮阶段 — 默认: GPU 蒙皮 (可切: 空实现)"]
    Visibility["可见性阶段 — 默认: GPU 驱动 (可切: 传统前向)"]
    DeferredDecal["延迟贴花阶段 — 默认: 延迟贴花 (可切: 空实现)"]
    Shadow["阴影阶段 — 默认: CSM + 局部光图集 (可切: 空实现)"]
    DeferredLighting["延迟光照阶段 — 默认: 簇延迟 (可切: 标准延迟)"]
    GlobalIllumination["全局光照阶段 — 默认: 混合 SSGI+DDGI (可切: SSGI / DDGI / 空实现)"]
    LightingComposite["光照合成阶段 — 默认: 光照合成"]
    SkyAndCloud["大气与体积云阶段 — 默认: 大气 + 体积云 (可切: 仅天空 / 空实现)"]
    Translucency["半透明阶段 — 默认: 排序簇前向 (可切: WBOIT / 空实现)"]
    ParticleAndBillboard["粒子与公告牌阶段 — 默认: GPU 粒子 + 公告牌 (可切: 空实现)"]
    PostProcess["后处理链阶段 — 默认: TAA+曝光+Bloom+ACES (可切: 极简色调映射 / 空实现)"]
    Output["最终输出 (Swapchain / 编辑器主视口)"]

    SkeletalSkinning --> Visibility
    SkeletalSkinning --> Shadow
    Visibility --> DeferredDecal
    DeferredDecal --> DeferredLighting
    Shadow --> DeferredLighting
    DeferredDecal --> GlobalIllumination
    Shadow --> GlobalIllumination
    DeferredLighting --> LightingComposite
    GlobalIllumination --> LightingComposite
    LightingComposite --> SkyAndCloud
    SkyAndCloud --> Translucency
    Translucency --> ParticleAndBillboard
    ParticleAndBillboard --> PostProcess
    PostProcess --> Output

    DeferredLighting -.->|"光源网格索引"| Translucency
    GlobalIllumination -.->|"DDGI 探针图集"| Translucency
    DeferredLighting -.->|"光源网格索引"| ParticleAndBillboard
```

#### `Default.ugraph` 配置结构示意

由于拓扑连线骨架固定，`.ugraph` 文件仅需保存各阶段槽位选中的实现、参数覆盖与画布坐标，无需序列化手动连线表：

```json
{
  "GraphVersion": 1,
  "Name": "Default",
  "Stages": {
    "SkeletalSkinning":     { "Impl": "ComputeSkinningPass",            "Pos": [40, 280] },
    "Visibility":           { "Impl": "GPUDrivenVisibilityPass",        "Pos": [286, 245] },
    "DeferredDecal":        { "Impl": "DeferredDecalPass",              "Pos": [580, 252] },
    "Shadow":               { "Impl": "ShadowPass",                     "Pos": [580, 96] },
    "DeferredLighting":     { "Impl": "ClusteredDeferredLightingPass",  "Pos": [860, 168] },
    "GlobalIllumination":   { "Impl": "HybridGIPass",                   "Pos": [860, 390] },
    "LightingComposite":    { "Impl": "LightingCompositePass",          "Pos": [1170, 210] },
    "SkyAndCloud":          { "Impl": "SkyAtmosphereAndCloudPass",      "Pos": [1416, 210] },
    "Translucency":         { "Impl": "SortedForwardTranslucencyPass",  "Pos": [1416, 380] },
    "ParticleAndBillboard": { "Impl": "GPUParticleAndBillboardPass",    "Pos": [1416, 520] },
    "PostProcess":          { "Impl": "DefaultPostProcessChain",        "Pos": [1672, 275] }
  }
}
```

> *提示：若将某可关闭阶段的 `"Impl"` 改为 `"NullRenderPass"`，即对应 UI 中右键切换为空实现（半透明虚线置灰占位、零显存/零 GPU 开销直通）。*

### 10.6 默认管线核心 Pass 规格与资源估算总表（1920×1080 基准）

| Pass 名称 | 大致功能 | 主要输入 | 主要输出 | 私有持久化资源 | 私有 CPU RAM | 私有 GPU VRAM |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `ComputeSkinningPass` | 并行计算骨骼蒙皮与上帧速度场 | `BindPoseVB`, `BonePalette` | `SkinnedVB`, `PrevSkinnedVB` | 动态蒙皮顶点缓冲（随角色数缩放，按 10 个 3 万面角色估） | ~0.2 MB | ~16.0 MB |
| `ForwardVisibilityPass` *(可选)* | CPU 剔除 + DepthPrePass + BasePass | `FScene`, `ViewUB` | `GBufferA/B/C`, `SceneDepth`, `MotionVector` | `FMeshDrawCommand` 排序缓冲 | ~2.0 MB | ~0.5 MB |
| `GPUDrivenVisibilityPass` *(默认)* | Two-Pass Hi-Z 剔除 + VisBuffer + Resolve | `FGPUScene`, `PrevHiZ` | `GBufferA/B/C`, `SceneDepth`, `MotionVector`, `HiZPyramid` | `PrevHiZ`, `Instance/Meshlet/Material` SSBO（按 5 万实例估）, Indirect Args | ~1.5 MB | ~48.0 MB |
| `DeferredDecalPass` | 投影修改局部像素 G-Buffer 属性 | `SceneDepth`, `DecalBuffer` | 更新后的 `GBufferA/B/C` | `DecalDataBuffer` | ~0.1 MB | ~1.0 MB |
| `ShadowPass` | 绘制 4 级 CSM 与局部光 Shadow Atlas | `LightBuffer`, `FScene/FGPUScene` | `CSMShadowMap`, `LocalShadowAtlas` | `CSM (4×2048² D32)` + `Atlas (4096² D16)` | ~0.2 MB | ~96.0 MB |
| `StandardDeferredLightingPass` *(可选)* | 方向光全屏 + 局部光代理体积 | `GBufferA/B/C`, `SceneDepth`, Shadows | `DirectHDR` | 球/锥体代理网格 VB/IB | ~0.05 MB | ~0.1 MB |
| `ClusteredDeferredLightingPass` *(默认)* | 3D Cluster 切分、光剔除与单 Pass 着色 | `GBufferA/B/C`, `SceneDepth`, `LightBuffer`, Shadows | `DirectHDR`, `LightGrid`, `LightIndexList` | `ClusterAABBBuffer`（3,456 簇）, `LightGrid`, `LightIndexList` | ~0.1 MB | ~4.5 MB |
| `SSGIPass` *(默认)* | 半分辨率 Hi-Z 追踪 + 时域/SVGF 降噪 | `SceneDepth`, `HiZ`, `GBufferB`, `MotionVector`, `PrevColorHDR` | `SSGIIrradiance`, `SSGIAO` | `HistoryRadiance[2]`, `HistoryMoments[2]`, `PrevDepthNormal`, `BlueNoiseLUT` | ~0.1 MB | ~20.5 MB |
| `DDGIPass` *(默认)* | 16×8×16 Probe 光追更新与防漏光 Atlas | `TLAS`, `LightBuffer`, `GBufferA/B`, `SceneDepth` | `DDGIIrradiance`, Probe Atlas | `IrradianceAtlas[2]`, `VisibilityAtlas[2]`, `ProbeDataBuffer` | ~0.1 MB | ~8.5 MB |
| `LightingCompositePass` | 合并直接光、Hybrid GI 与基础 IBL | `DirectHDR`, `SSGI`, `DDGI`, `GBufferA/C` | `SceneColorHDR` | 预计算 `BRDF LUT` + 默认 `SkyIBL` | ~0.1 MB | ~16.5 MB |
| `SkyAtmosphere & VolumetricCloudPass` | 物理大气 LUT + 3D 噪声体积云光步进 | `SceneDepth`, `SceneColorHDR`, `MotionVector` | 合成云层后的 `SceneColorHDR` | 大气 LUTs, `Perlin-Worley 3D Noise`, `CloudHistory[2]` | ~0.5 MB | ~28.0 MB |
| `ForwardTranslucency & ParticlePass` | GPU 粒子模拟碰撞 + 簇前向半透明 | `SceneDepth`, `SceneColorHDR`, `LightGrid`, `DDGI` | `SceneColorHDR` | GPU 粒子 Pool（如 10 万粒子）, Dead/Alive 队列 | ~0.5 MB | ~24.0 MB |
| `PostProcessChain` | TAA、自动曝光、Bloom、ACES 色调映射 | `SceneColorHDR`, `MotionVector`, `SceneDepth` | `FinalLDR` | `TAAHistory[2]` (~15.8 MB), `LuminanceHist`, Bloom Mips | ~0.1 MB | ~22.0 MB |

> **说明**：上表为 **私有持久化资源** 估算（不含 RDG 动态可复用的 Transient 中间 RT，后者在 1080p 下通过 VMA Aliasing 池通常可控制在 **~90–130 MB** 范围内）。在引擎运行时，数字由每个 `FRenderPass::GetMemoryFootprint()` 按当前分辨率与配置动态实时统计。

---

## 11. 分阶段实施路线图与审阅确认清单

### 11.1 分阶段里程碑（Milestones）

| 阶段 | 核心目标 | 可运行交付物 |
| :--- | :--- | :--- |
| **M1: 地基与三线程 RHI** | `Core`（数学/容器/日志/TaskGraph）+ `VulkanRHI`（Vulkan 1.3 Dynamic Rendering/Sync2/Bindless/VMA）+ `IShaderCompiler`（DXC 主力 + Slang 双后端）+ GT/RT/RHIT 三线程骨架 | 渲染带 PBR 贴图旋转立方体，Tracy 显示清晰三线程并行火焰图，Validation Layer 零报错 |
| **M2: RDG 与资产导入** | `FRDGBuilder`（自动 Barrier/裁剪/Transient Aliasing）+ `Assimp` + `meshoptimizer`（LOD/Meshlet）+ `.uasset` 缓存 | 导入 Sponza 等 OBJ/FBX 经典场景，运行 Forward Visibility + Standard Deferred |
| **M3: 核心 2×2 渲染管线** | `FGPUScene` + Two-Pass Hi-Z GPU-Driven Visibility & Resolve + `ClusteredDeferredLighting` + CSM/Shadow Atlas | 完整 2×2 管线模式切换，百盏动态光源 + 海量实例流畅运行 |
| **M4: 双模式、中文化与可视化特效图** | `UGameEngine` / `UEditorEngine` + `FLocalizationManager`（默认中文 UI + `Noto Sans SC` / `ImGuiFreeType`）+ ImGui Docking + `SRenderGraphEditor`（固定全阶段拓扑、右键替换阶段实现/空实现置灰直通、`Ctrl+Hover` 中文详情浮窗、RAM/VRAM 统计、引脚预览） | 除标题 `UnicornEngine Editor` 外全中文界面运行，默认展示全部阶段，右键热切换实现或关闭为零开销空实现，`Ctrl+Hover` 查看资源、点击引脚预览 G-Buffer/Hi-Z/Cluster，支持 PIE |
| **M5: 全局光照（SSGI & DDGI）** | 实现半分辨率 SSGI + SVGF 降噪，以及 DDGI Probe Volume（`VK_KHR_ray_query` + 无硬光追降级）+ Hybrid 混合 | 室内外动态光源移动实时呈现多弹射 GI，特效图自由切换 GI 模式 |
| **M6: 完整特效与打磨** | 骨骼动画 Compute Skinning、GPU 粒子、Billboard、Deferred Decal、Clustered Translucency、体积云 & 大气、植被风场/SSS、TAA/Bloom/ACES、性能压测 | 完整演示场景（室外地形植被+体积云+动态骨骼角色+贴花+粒子+多光源+GI）稳定运行，Game Mode 独立打包 |

### 11.2 架构决策确认清单

#### 已确认决策（全部 8 项 ✅）

1. **坐标系约定**：采用 UE 标准 **左手坐标系、Z-Up（1 单位 = 1 cm）**。
2. **模型导入库**：直接使用 **`Assimp`**（统一实现 `FAssimpImporter`，保留 `IAssetImporter` 抽象）。
3. **DDGI 无硬光追降级**：无 `VK_KHR_ray_query` 设备下自动降级为 **低频 Probe Cubemap / Sky fallback**。
4. **物理引擎预留位**：在 `Engine` 层预留 **`IPhysicsScene`** 抽象接口（默认 `FNullPhysicsScene`，预留 `JoltPhysics` 接入位）。
5. **Shader 语言（方案 A，GLSL 已排除）**：采用 **HLSL（`.usf`/`.ush` + DXC）作为核心内置管线主力 + Slang（`.slang` + `libslang`）一等双兼容扩展**，通过 `IShaderCompiler` 按后缀路由，统一产出 SPIR-V 并遵循统一的 Bindless ABI、反射口径与 `scalar` block layout。
6. **工程目录隔离原则**：`RenderCore/`、`AssetCore/`、`Renderer/`、`Engine/` 与 `UnicornEditor/` 统一遵循 **先按子功能/目标分组（同目标多实现置于同一父目录下，如 `Visibility/{Forward, GPUDriven}`、`DeferredLighting/{Standard, Clustered}`、`GlobalIllumination/{SSGI, DDGI}`、`Translucency/{SortedForward, WBOIT}`），每个子目录内再划分 `Cpp/` 与 `Shaders/`** 的组织方式；`Programs/` 保持 `UnicornGame/`、`UnicornEditorApp/` 极薄入口不拆分；配套 `/RenderCore/<SubModule>/`、`/AssetCore/<SubModule>/`、`/Engine/Common/`、`/Features/<RelativePath>/` 与 `/Editor/<SubModule>/`（仅 `WITH_EDITOR=1`）递归虚拟路径挂载（存在 `Shaders/` 即自动注册与监听热重载）。
7. **UI 本地化与全面中文化**：除应用窗口品牌标题保留 **`UnicornEngine Editor`** 外，UI 尽可能全面采用简体中文（公认图形学缩写如 `SSGI`/`DDGI`/`VRAM`/`ACES` 辅以中文全称），内部标识保持英文保证资产与特效图引用稳定；基于 `Core` 层 `FLocalizationManager` + `FText` / `LOCTEXT` + UTF-8 JSON 语言包（`zh-CN.json` 默认 / `en-US.json`）+ `Noto Sans SC` + `ImGuiFreeType` 实现，支持运行期一键热切换中英文。
8. **特效图交互模型**：默认完整展示引擎全部渲染阶段槽位（`FRenderStageSlot`）与固定连线骨架，不支持/无需用户拖入卡片或手动连线；通过**右键点击阶段节点热替换具体实现或切换为零开销空实现（`FNullRenderPass`，置灰虚线占位直通）**。
