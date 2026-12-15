// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The web control page, built into the program so the console needs no
// files besides itself.
namespace playplay::console {

extern const char* const kControlPage;
const char* const kControlPage = R"PAGE(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>PlayPlay OS console</title>
<style>
:root{color-scheme:dark}
body{margin:0;font:15px/1.4 system-ui,sans-serif;background:#0e1016;color:#e6e8ee}
header{display:flex;justify-content:space-between;align-items:center;padding:10px 16px;background:#1c1f28}
header b{color:#ffaa00;font-size:18px}
main{display:grid;grid-template-columns:minmax(0,3fr) minmax(260px,1fr);gap:16px;padding:16px}
img{width:100%;background:#000;border-radius:4px;display:block}
section{background:#1c1f28;border-radius:6px;padding:12px;margin-bottom:12px}
h2{font-size:13px;letter-spacing:.08em;color:#8c92a0;margin:0 0 8px}
.row{display:flex;flex-wrap:wrap;gap:8px}
button{font:inherit;padding:10px 14px;border-radius:5px;border:1px solid #3a3f4c;background:#262a35;color:inherit;cursor:pointer}
button.pgm{background:#c81e28;border-color:#c81e28}
button.pvw{background:#1e9e50;border-color:#1e9e50}
button.take{font-weight:700;min-width:84px}
button.on{outline:2px solid #ffaa00}
input{font:inherit;width:100%;box-sizing:border-box;margin:4px 0;padding:8px;border-radius:5px;border:1px solid #3a3f4c;background:#12141a;color:inherit}
#status{color:#8c92a0;font-size:13px}
.note{color:#8c92a0;font-size:13px;margin-bottom:8px}
.scr{display:flex;align-items:center;gap:8px;margin-bottom:6px}.scr span{flex:1}
.scr small{color:#8c92a0}.scr .live{color:#1e9e50}.scr .bad{color:#ffaa00}
@media (max-width:800px){main{grid-template-columns:1fr}}
</style></head><body>
<header><b>PlayPlay OS</b><span id="status">connecting…</span></header>
<main>
<div><img id="screen" alt="Multiviewer"></div>
<div>
<section><h2>PREVIEW</h2><div class="row" id="sources"></div></section>
<section><h2>TRANSITION</h2><div class="row">
<button class="take" data-op="cut">CUT</button><button class="take" data-op="auto">AUTO</button><button class="take" data-op="wipe">WIPE</button></div></section>
<section><h2>LOWER THIRD</h2>
<input id="l3name" placeholder="Name" maxlength="200"><input id="l3title" placeholder="Title" maxlength="200">
<div class="row"><button id="l3set">Update text</button><button id="l3">On / off</button></div></section>
<section><h2>CRAWL</h2><input id="crawltext" placeholder="Crawl text" maxlength="2000">
<div class="row"><button id="crawlset">Update text</button><button id="crawl">On / off</button></div></section>
<section><h2>CAST TO SCREENS</h2><div id="castnote" class="note"></div><div id="screens"></div>
<div class="row"><button id="castscan">Search again</button></div></section>
</div></main>
<script>
"use strict";
const q = (id) => document.getElementById(id);
async function cmd(params) {
  const r = await fetch("/api/cmd?" + new URLSearchParams(params), {method: "POST", headers: {"X-PlayPlay": "1"}});
  if (!r.ok) q("status").textContent = "command refused: " + r.status;
  refresh();
}
document.querySelectorAll("[data-op]").forEach(b => b.onclick = () => cmd({op: b.dataset.op}));
q("l3").onclick = () => cmd({op: "l3"});
q("crawl").onclick = () => cmd({op: "crawl"});
q("l3set").onclick = () => cmd({op: "l3set", name: q("l3name").value, title: q("l3title").value});
q("castscan").onclick = () => cmd({op: "castscan"});
q("crawlset").onclick = () => { if (q("crawltext").value) cmd({op: "crawlset", text: q("crawltext").value}); };
let filled = false;
async function refresh() {
  try {
    const s = await (await fetch("/api/state")).json();
    const box = q("sources");
    if (box.children.length !== s.sources.length) {
      box.replaceChildren(...s.sources.map((name, i) => {
        const b = document.createElement("button");
        b.textContent = (i + 1) + "  " + name;
        b.onclick = () => cmd({op: "preview", src: i});
        return b;
      }));
    }
    [...box.children].forEach((b, i) => { b.className = i === s.program ? "pgm" : i === s.preview ? "pvw" : ""; });
    q("l3").classList.toggle("on", s.lower_third);
    q("crawl").classList.toggle("on", s.crawl);
    if (!filled) { q("l3name").value = s.l3_name; q("l3title").value = s.l3_title; q("crawltext").value = s.crawl_text; filled = true; }
    q("castnote").textContent = s.cast + (s.cast_scanning ? " · searching…" : "");
    const scr = q("screens");
    scr.replaceChildren(...s.screens.map(d => {
      const row = document.createElement("div"); row.className = "scr";
      const t = document.createElement("span");
      t.append(d.name + " ");
      const sm = document.createElement("small"); sm.textContent = d.kind + (d.model ? " · " + d.model : "") + " · " + d.address; t.append(sm);
      if (d.state) { const st = document.createElement("div"); st.textContent = d.state;
        st.className = d.state === "playing" ? "live" : d.state.startsWith("failed") ? "bad" : ""; t.append(st); }
      const b = document.createElement("button");
      b.textContent = d.casting ? "Stop" : "Cast";
      b.onclick = () => cmd({op: d.casting ? "caststop" : "cast", id: d.id});
      row.append(t, b); return row;
    }));
    if (!s.screens.length) scr.textContent = "No screens found yet.";
    q("status").textContent = s.format + " · frames " + s.frames + " · late " + s.late +
      (s.selftest ? " · self-test " + s.selftest : "") + " · browser " + s.browser;
  } catch (e) { q("status").textContent = "not connected"; }
}
function screen() { q("screen").src = "/screen.bmp?t=" + Date.now(); }
refresh(); screen();
setInterval(refresh, 500); setInterval(screen, 700);
</script></body></html>
)PAGE";

} // namespace playplay::console
