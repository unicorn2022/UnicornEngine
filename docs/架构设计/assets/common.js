(function () {
  const NAV_ITEMS = [
    { group: "总览与双队列渲染图", items: [
      { href: "index.html", num: "00", title: "架构总览与 16×26 双队列全景", kw: "overview rendergraph ugraph asynccompute tier" }
    ]},
    { group: "底层底座与核心运行时", items: [
      { href: "01-Core.html", num: "01", title: "Core 核心数学 · 任务图 · 剖析", kw: "core math reversed-z halton taskgraph profiler lp64" },
      { href: "02-RHI-VulkanRHI.html", num: "02", title: "RHI & Vulkan 1.3 双队列后端", kw: "vulkan 1.3 asynccompute timeline splitbarrier bindless vma blas webgpu" },
      { href: "03-RenderCore.html", num: "03", title: "RenderCore · 双队列 RDG v2 · 契约", kw: "rdg sparse barrier fork join dxc slang 94 shaders sharedgputypes" },
      { href: "04-AssetCore.html", num: "04", title: "AssetCore · .uasset v13 LZ4 流式", kw: "asset uasset v13 lz4 pread streaming gpuscene scatter emissive cdf" }
    ]},
    { group: "UE 5.9 光栅与次世代混合管线", items: [
      { href: "05-Visibility.html", num: "05", title: "Visibility · 多视图持久 Nanite", kw: "nanite mpmp persistent dag multiview visbuffer64 swraster early-hiz substrate radix" },
      { href: "06-Shadows.html", num: "06", title: "Shadows · 16K VSM 物理光栅 & CSM", kw: "vsm virtual shadow map async mark physical raster pcss contact csm" },
      { href: "07-DeferredLighting.html", num: "07", title: "DeferredLighting · MegaLights & Substrate", kw: "megalights ris substrate 3-bit clearcoat clustered pbr" },
      { href: "08-GlobalIllumination.html", num: "08", title: "GlobalIllumination · 32B ReSTIR & SH1 SHARC", kw: "restir gi 32b hot zero cold sharc sh1 wave cas vrs reactive bilateralddgi ssgi" },
      { href: "09-GIDenoiser.html", num: "09", title: "GIDenoiser · SVGF 方差闭环 & ReLAX", kw: "svgf moments variance relax bilateral dlrr coupling" },
      { href: "10-LightingComposite.html", num: "10", title: "LightingComposite · 镜面 ReSTIR 双 MV", kw: "specular restir half-vector jacobian virtual hit point dual mv sky ibl composite" },
      { href: "11-DeferredDecal.html", num: "11", title: "DeferredDecal · OBB 延迟贴花", kw: "decal obb blend wetness stain" },
      { href: "12-SkyAndCloud.html", num: "12", title: "SkyAndCloud · Hillaire 双 LUT & 体积云", kw: "hillaire sky atmosphere transmittance skyview lut volumetric cloud fog" },
      { href: "13-Translucency.html", num: "13", title: "Translucency · Beer-Lambert 半透明", kw: "translucency sorted forward ior fresnel beer lambert" },
      { href: "14-ParticleAndBillboard.html", num: "14", title: "ParticleAndBillboard · 异步粒子", kw: "particle asynccompute burst ribbon soft billboard" },
      { href: "15-SkeletalSkinning-Vegetation.html", num: "15", title: "蒙皮 · 半边 1-Ring 切线 · 物理风场", kw: "skinning morph half-edge tangent dynamicwind spring asynccompute vegetation" },
      { href: "16-PostProcess-Engine-Editor.html", num: "16", title: "AlphaGuide TSR · SPD/DoF · 编辑器", kw: "tsr alphaguide dlss autoexposure histogram spd bloom dof slang aces suzu editor" }
    ]},
    { group: "独立纯光追管线", items: [
      { href: "18-PathTracing.html", num: "18", title: "PathTracing · ReSTIR PT & ReBLUR", kw: "pathtracing restir pt gris psr reblur svgf dlrr 32b payload" }
    ]},
    { group: "硬件剖析、导出与质量门禁", items: [
      { href: "17-Export-Profiler-QA.html", num: "17", title: "双队列剖析 · 跨平台导出 · 94-Shader 门禁", kw: "profiler calibrated timestamps memory budget export ctest check_shader_contracts" }
    ]}
  ];

  const current = (location.pathname.split("/").pop() || "index.html").toLowerCase();

  function applyTheme(t) {
    document.documentElement.setAttribute("data-theme", t);
    try { localStorage.setItem("unicorn-doc-theme", t); } catch (e) {}
    const btn = document.getElementById("themeToggle");
    if (btn) btn.textContent = t === "light" ? "🌙 深色" : "☀️ 浅色";
  }

  function buildSidebar() {
    const sb = document.querySelector(".sidebar");
    if (!sb) return;
    let html = `
      <div class="brand">
        <a href="index.html">UnicornEngine 架构设计<small>UE 5.9 + Next-Gen ReSTIR GI (36 Commits)</small></a>
        <div class="brand-actions">
          <button class="theme-btn" id="themeToggle" type="button">☀️ 浅色</button>
          <button class="nav-toggle-btn" id="navMenuToggle" type="button">目录 ▾</button>
        </div>
      </div>
      <div class="sidebar-collapsible">
        <div class="nav-filter-wrap">
          <input id="navFilterInput" class="nav-filter-input" type="search" placeholder="快速检索章节 / 关键字..." />
        </div>`;
    for (const g of NAV_ITEMS) {
      html += `<div class="nav-group">${g.group}</div><ul class="nav-list">`;
      for (const it of g.items) {
        const cls = it.href.toLowerCase() === current ? ' class="active"' : "";
        const searchStr = `${it.num} ${it.title} ${it.kw}`.toLowerCase();
        html += `<li data-search="${searchStr}"><a href="${it.href}"${cls}><span class="nav-num">${it.num}</span><span>${it.title}</span></a></li>`;
      }
      html += `</ul>`;
    }
    html += `</div>`;
    sb.innerHTML = html;

    const saved = (() => { try { return localStorage.getItem("unicorn-doc-theme"); } catch (e) { return null; } })();
    applyTheme(saved === "light" ? "light" : "dark");

    document.getElementById("themeToggle").addEventListener("click", () => {
      const next = document.documentElement.getAttribute("data-theme") === "light" ? "dark" : "light";
      applyTheme(next);
    });

    const menuBtn = document.getElementById("navMenuToggle");
    if (menuBtn) {
      menuBtn.addEventListener("click", () => {
        sb.classList.toggle("open");
        menuBtn.textContent = sb.classList.contains("open") ? "收起 ▴" : "目录 ▾";
      });
    }

    const filterInput = document.getElementById("navFilterInput");
    if (filterInput) {
      filterInput.addEventListener("input", () => {
        const q = filterInput.value.trim().toLowerCase();
        sb.querySelectorAll(".nav-list li").forEach(li => {
          const ok = !q || (li.getAttribute("data-search") || "").includes(q);
          li.classList.toggle("hidden", !ok);
        });
      });
    }
  }

  window.UnicornDoc = {
    setupCanvas(id, w, h) {
      const c = document.getElementById(id);
      if (!c) return null;
      const dpr = Math.min(window.devicePixelRatio || 1, 2);
      c.width = Math.round(w * dpr);
      c.height = Math.round(h * dpr);
      c.style.aspectRatio = `${w} / ${h}`;
      const ctx = c.getContext("2d");
      ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
      return { canvas: c, ctx, w, h };
    }
  };

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", buildSidebar);
  } else {
    buildSidebar();
  }
})();
