(function () {
  const NAV_ITEMS = [
    { group: "总览", items: [
      { href: "index.html", num: "00", title: "架构总览与双管线 Pass 全景" }
    ]},
    { group: "底层与核心运行时", items: [
      { href: "01-Core.html", num: "01", title: "Core 核心基础" },
      { href: "02-RHI-VulkanRHI.html", num: "02", title: "RHI & VulkanRHI 1.3" },
      { href: "03-RenderCore.html", num: "03", title: "RenderCore 双/三线程与 RDG v2" },
      { href: "04-AssetCore.html", num: "04", title: "AssetCore 资产与 GPUScene" }
    ]},
    { group: "光栅化管线 13 阶段", items: [
      { href: "05-Visibility.html", num: "05", title: "Visibility 可见性" },
      { href: "06-Shadows.html", num: "06", title: "Shadows 阴影" },
      { href: "07-DeferredLighting.html", num: "07", title: "DeferredLighting 延迟光照" },
      { href: "08-GlobalIllumination.html", num: "08", title: "GlobalIllumination 全局光照" },
      { href: "09-GIDenoiser.html", num: "09", title: "GIDenoiser GI 降噪" },
      { href: "10-LightingComposite.html", num: "10", title: "LightingComposite & IBL/反射" },
      { href: "11-DeferredDecal.html", num: "11", title: "DeferredDecal 延迟贴花" },
      { href: "12-SkyAndCloud.html", num: "12", title: "SkyAndCloud 大气与体积云" },
      { href: "13-Translucency.html", num: "13", title: "Translucency 半透明" },
      { href: "14-ParticleAndBillboard.html", num: "14", title: "ParticleAndBillboard 粒子" },
      { href: "15-SkeletalSkinning-Vegetation.html", num: "15", title: "骨骼蒙皮 · Morph · 植被" },
      { href: "16-PostProcess-Engine-Editor.html", num: "16", title: "DLSS/TAA · 后处理 · 运行时 · 编辑器" }
    ]},
    { group: "独立纯光追管线", items: [
      { href: "18-PathTracing.html", num: "18", title: "纯光追管线 (ReSTIR PT / ReBLUR)" }
    ]},
    { group: "剖析、导出与工程门禁", items: [
      { href: "17-Export-Profiler-QA.html", num: "17", title: "多线程剖析 · 跨平台导出 · 门禁" }
    ]}
  ];

  const current = (location.pathname.split("/").pop() || "index.html").toLowerCase();

  function applyTheme(t) {
    document.documentElement.setAttribute("data-theme", t);
    try { localStorage.setItem("unicorn-doc-theme", t); } catch (e) {}
    const btn = document.getElementById("themeToggle");
    if (btn) btn.textContent = t === "light" ? "深色" : "浅色";
  }

  function buildSidebar() {
    const sb = document.querySelector(".sidebar");
    if (!sb) return;
    let html = `<div class="brand"><a href="index.html">UnicornEngine<small>模块交互式架构文档</small></a><button class="theme-btn" id="themeToggle" type="button">浅色</button></div>`;
    for (const g of NAV_ITEMS) {
      html += `<div class="nav-group">${g.group}</div><ul class="nav-list">`;
      for (const it of g.items) {
        const cls = it.href.toLowerCase() === current ? ' class="active"' : "";
        html += `<li><a href="${it.href}"${cls}><span class="nav-num">${it.num}</span><span>${it.title}</span></a></li>`;
      }
      html += `</ul>`;
    }
    sb.innerHTML = html;

    const saved = (() => { try { return localStorage.getItem("unicorn-doc-theme"); } catch (e) { return null; } })();
    applyTheme(saved === "light" ? "light" : "dark");
    document.getElementById("themeToggle").addEventListener("click", () => {
      const next = document.documentElement.getAttribute("data-theme") === "light" ? "dark" : "light";
      applyTheme(next);
    });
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
