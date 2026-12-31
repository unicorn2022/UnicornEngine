# UnicornEngine 项目协作规范

## Git 工作流要求

- **自动提交与推送**：每次代码或文档编写/修改并完成编译与验证后，必须自动执行 `git add`、`git commit` 并 `git push` 到远程对应分支（默认 `origin main`），无需再次询问确认。
- **Commit 信息规范**：遵循 `<type>(<Scope>): <简明中文说明>`（如 `feat(Import): ...`、`fix(RDG): ...`、`docs(Design): ...`、`chore(Config): ...`）。
- **验证门禁**：涉及 C++ 或 Shader 改动时，提交前需完成编译并通过相关单元测试/冒烟验证；严禁将构建产物或临时缓存（`build/`、`build-vs/`、`ThirdParty/`、`cache/`）纳入提交。

## 工程诚实度红线（强制）

- **禁止空壳冒充已落地**：任何未真正接入底层硬件 API / 第三方运行时 SDK 或未通过实机端到端验证的模块，严禁在 `README.md`、开发计划完成标记（`✅`）、CLI 参数表或编辑器菜单中宣称“已落地 / 已支持”。仅作占位、原型或无头单测用的实现必须显式标注 `[Stub / 未实现]`，或命名为 `Null*` / 预览工具。
- **跨平台与 SDK 宣传边界**：
  - Web 导出未实际调用 `em++` 编译引擎 C++ 本体产出 `.wasm + .js + .data` 之前，禁用 `WASM` 字样，仅可描述为静态网格预览页工具；
  - Android 导出未补全真实 NDK `CMakeLists.txt` 并经 `gradlew assembleDebug` 产出含 `libUnicornGame.so` 的可运行 `.apk` 之前，禁宣称可出 `.apk`；
  - `DLSS-SR / DLRR` 未真实引入并编译链接 NGX/Streamline SDK、完成 `EvaluateFeature` 实机验证之前，禁宣称已支持硬件超分/神经降噪；
  - `WebGPURHI` 未实现真实 `wgpu*` GPU 资源与 `wgpuQueueSubmit` 闭环之前，禁宣称原生 WebGPU RHI 后端。

## 反指标作弊与门禁完整性红线（强制）

- **禁止算完即扔**：严禁为了填满 UI 面板数字编写无实际物理效果的逻辑（例如 RDG 仅计算 `AliasedSavedBytes` 却不调用 `vmaCreateAliasingImage2` 复用物理显存）。
- **禁止伪造剖析数据**：严禁硬编码假微秒耗时（如 `+ 50us`），或用 CPU `NowUs()` 拼接上一帧历史耗时来伪造当前帧实时 `GPUQueue` 泳道；若设备不支持 `VK_EXT_calibrated_timestamps`，必须在 UI 上诚实标注为“上一已完成帧相对耗时分布”。
- **禁止绕过静态检查**：严禁通过封装辅助函数（如 `LoadMatrixFromBuffer` / `LoadMat4`）或裸字节偏移/步长魔数（`48u / 64u / 80u / 160u / 208u / 272u / 352u` 等）绕过 `scripts/tools/check_shader_contracts.py`；契约扫描必须覆盖全仓 `.usf / .ush / .slang`。
- **禁止靠死板 Clamp 掩盖数学缺陷**：严禁靠拍脑袋低阈值硬截断（如 `12.0 / 16.0`）或串联多层固定权重时域 EMA 来遮盖采样/辐射度学错误。

## Vulkan RHI 与三线程并发安全规范

- **禁止录制期直接 `memcpy` 在用缓冲**：帧循环内 `UpdateBuffer` 严禁在 `RHIThread` 录制期直接对 Host-Mapped 缓冲执行 CPU `std::memcpy`，必须经按 `GMaxFramesInFlight` 隔离的 **Linear Staging Ring Buffer** + `vkCmdCopyBuffer`（或 $\le 64\text{ KB}$ 且 4B 对齐的 `vkCmdUpdateBuffer`）并配套 `VK_PIPELINE_STAGE_2_TRANSFER_BIT` 屏障按 GPU 时间线生效。
- **禁止帧循环 `ImmediateSubmit` 与无锁改写全局描述符**：运行期 BLAS/TLAS 构建与动态上传须入当前帧主 `VkCommandBuffer` 由 RDG 管理 `ACCELERATION_STRUCTURE_BUILD_BIT_KHR` 屏障，严禁同步 `vkWaitForFences` 阻塞死等；`BindlessDescriptorSet` 加速结构槽位须启用 `descriptorBindingAccelerationStructureUpdateAfterBind` 并按帧轮转写入。
- **禁止跨线程裸读写管线配置**：`GameThread` 不得直接修改 `RenderThread` 正在读取的 `FRenderGraphAsset` 容器，必须通过不可变帧快照或 `ENQUEUE_RENDER_COMMAND` 串行提交变更。
- **RDG 依赖与多实例隔离**：RDG Pass 严禁以空读写依赖 `{}` 绕过拓扑排序与屏障推导；同资产多实例动态 GPU 资源（如骨骼蒙皮 `BoneBuffer` / `SkinnedVertexBuffer`）必须按实例（Per-Instance）独立隔离并注册为 `FRDGBufferHandle`。
- **真实 GPU 时间戳测量**：必须在帧首尾单独记录全局 `FrameBegin / FrameEnd` 时间戳计算 GPU 帧总跨度，不得把可重叠执行 Pass 的 `TOP_OF_PIPE ~ BOTTOM_OF_PIPE` 耗时直接相加。

## Shader、GPU-Driven 与辐射度学物理规范

- **发散控制流禁用硬件 `ddx / ddy`**：在含提前 `return` 或材质分支的 VisBuffer 全屏解析 Pass 中，严禁调用硬件 Quad 偏导 `ddx / ddy`，必须使用解析重心差分（`Bdx / Bdy`）或三角形边向量求切线基。
- **光追支持 Alpha-Masked 裁切**：硬件 `RayQuery` 禁止一刀切 `RAY_FLAG_FORCE_OPAQUE`，须对 Masked 几何体取消 `VK_GEOMETRY_OPAQUE_BIT_KHR` 并在 `Q.Proceed()` 中处理 `CANDIDATE_NON_OPAQUE_TRIANGLE`。
- **动态运动向量与光追同步**：动态物体停止运动首帧必须将 `PrevWorldMatrix` 同步归零，杜绝永久幽灵 Motion Vector；实例变换、显隐与蒙皮须同步更新 TLAS 与自发光三角形表。
- **GI 与 PBR 辐射度学无偏与守恒**：
  - ReSTIR GI Spatial Pairwise MIS 正反向有效域与可见性定义必须严格对称；
  - ReSTIR GI Temporal 复用必须在累加 `HistWeight` **之前**完成 `HistM` 前置限幅，统一 NEE/BRDF 目标密度 $\hat{p}$，并校验历史样本遮挡；
  - DDGI 八面体图集采样 UV 必须映射为 `1.0 + Oct * Interior`（而非压缩到 `[1.5, 8.5]`），更新时避免边框线程冗余卷积；
  - `LightingComposite` 漫反射间接光必须扣除镜面菲涅尔能量 `saturate(1.0 - EnvBRDFApprox(F0, Roughness, NdotV))`；
  - 当独立 `GIDenoiser` 激活时，GI 内部不得叠加二次固定权重时域 EMA。

## 硬性验证闭环门禁

- 涉及 C++ / Shader / RHI / RDG / GI 改动时，提交前必须附带可复现自动化验收证据：编译通过 + CTest 全绿 + `scripts/tools/check_shader_contracts.py`（全量 `.usf/.ush/.slang`）0 违规 + 开启 `UNICORN_SYNC_VALIDATION=1` 下 `ValidationErrors == 0` + 对应专项定量指标验证（如显存峰值实测、MV 归零、压力测试），严禁“肉眼看着差不多”即标记完成。

## 可视化测试报告规范（强制）

- **每次更新必须在本地新建 HTML 测试报告**：每次完成功能开发、渲染优化或 Bug 修复并通过验证后，必须在 `docs/测试报告/` 目录下新建独立的自包含 `.html` 报告（命名格式：`YYYY-MM-DD-<简明主题>.html`），并在 `docs/测试报告/index.html` 总索引页追加条目。**报告与截图仅本地保留，不纳入 Git 提交与远端推送**（已在 `.gitignore` 中忽略 `docs/测试报告/`）。
- **报告内容要求（尽可能直观）**：
  - 优先采用交互式前后滑动对比图、局部放大图或算法横向切换器直观展示效果；
  - 明确说明本次**做到了什么效果**、**改掉了什么 Bug（含根因）**及**定量对比指标**（如 PSNR/MAE、GPU 耗时、显存占用）；
  - 附上当次自动化验证门禁结果（Shader 契约检查、CTest、`UNICORN_SYNC_VALIDATION=1` `ValidationErrors`）。
  - 截图统一存放在 `docs/测试报告/images/YYYY-MM-DD/` 下，使用轻量 PNG/JPG，严禁塞入临时缓存或超大未压缩原图。

## 超大型场景（网盘 ZIP）管理与自动重打包规范（强制）

- **托管与忽略策略**：`Bistro`、`SanMiguel`、`ZeroDay` 三个超大型测试场景目录及其压缩包（`Content/Scenes/<SceneName>.zip`）均通过网盘分发，已在主仓与 `Content/Scenes` 子模块的 `.gitignore` 中忽略（含 `*.zip`），**严禁纳入 Git 提交**。
- **改动后必须自动重新打包**：只要对 `Content/Scenes/{Bistro,SanMiguel,ZeroDay}/` 下的任何场景文件（`.uscene`、灯光/相机/材质参数、模型或贴图资产等非 `Cache/` 内容）进行了修改，完成验证后**必须自动运行** `python Content/Scenes/tools/manage_large_scenes.py pack --scene <SceneName>`（或 `Content/Scenes/PackLargeScenes.bat`）检测改动并重新生成最新的 `Content/Scenes/<SceneName>.zip`（脚本默认自动排除 `Cache/` 与 `*.uasset` 并原子写入），并在交付说明中提醒用户将更新后的 `.zip` 同步上传至网盘。
- **自动解压恢复**：新环境拉取仓库后，将网盘下载的 `.zip` 放入 `Content/Scenes/`（或通过 `--zip-dir <dir>` 指定下载目录），运行 `Content/Scenes/UnpackLargeScenes.bat`（或 `python Content/Scenes/tools/manage_large_scenes.py unpack`）自动解压恢复。
