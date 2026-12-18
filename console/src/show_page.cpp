// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The show's operator page (/control, docs/nhtv.md): the override that
// locks the show's agents out, the live clock and the recorder, every
// channel's fader, the radio's bleed, the bus meters and the batch render.
// It drives the same bus.* and show.* actions as everything else, as the
// operator.
namespace playplay::console {

extern const char* const kShowControlPage;
const char* const kShowControlPage = R"PAGE(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Show control</title>
<style>
:root{color-scheme:dark}
body{margin:0;font:15px/1.4 system-ui,sans-serif;background:#0e1016;color:#e6e8ee}
header{display:flex;justify-content:space-between;align-items:center;padding:10px 16px;background:#1c1f28}
header b{color:#ff7300;font-size:18px}
main{display:grid;grid-template-columns:repeat(auto-fit,minmax(300px,1fr));gap:16px;padding:16px}
section{background:#1c1f28;border-radius:6px;padding:12px}
h2{font-size:13px;letter-spacing:.08em;color:#8c92a0;margin:0 0 8px;text-transform:uppercase}
button{font:inherit;padding:10px 14px;border-radius:5px;border:1px solid #3a3f4c;background:#262a35;color:inherit;cursor:pointer}
button.big{width:100%;font-size:18px;font-weight:700;padding:16px}
button.hot{background:#c81e28;border-color:#c81e28}
button.go{background:#1e9e50;border-color:#1e9e50}
.row{display:flex;align-items:center;gap:8px;margin:6px 0}
.row label{width:76px}
.row input[type=range]{flex:1}
.row output{width:64px;text-align:right;font-variant-numeric:tabular-nums}
.meter{height:14px;background:#12141a;border-radius:3px;overflow:hidden;flex:1}
.meter i{display:block;height:100%;width:0;background:#1e9e50}
.meter i.hot{background:#c81e28}
.note{color:#8c92a0;font-size:13px}
#msg{color:#ffb000;font-size:13px;min-height:18px;padding:0 16px}
</style></head><body>
<header><b>Show control</b><span class="note" id="clock">…</span></header>
<div id="msg"></div>
<main>
<section><h2>Operator override</h2>
<button class="big" id="ov"></button>
<p class="note">While it is on, the show's agents, automations and links can't change any of the show. Only you can.</p>
</section>
<section><h2>Live and recording</h2>
<div class="row"><button id="live"></button><button id="rec"></button></div>
<p class="note" id="recnote"></p>
</section>
<section><h2>Buses</h2><div id="meters"></div></section>
<section><h2>Channels</h2><div id="chans"></div>
<div class="row"><label>radio bleed</label><input type="range" id="bleed" min="-60" max="0" step="0.5"><output id="bleedv"></output></div>
</section>
<section><h2>Render</h2><p class="note" id="render">No render yet.</p><button id="rstop">Stop render</button></section>
</main>
<script>
"use strict";
let st=null, dragging=false;
const $=id=>document.getElementById(id);
async function call(action,args){
  const r=await fetch("/api/show",{method:"POST",headers:{"X-PlayPlay":"1","Content-Type":"application/json"},
    body:JSON.stringify({action,args:args||{}})});
  const j=await r.json().catch(()=>({ok:false,error:"no answer"}));
  if(!j.ok){$("msg").textContent=j.error||"failed";return null}
  $("msg").textContent="";return j.result;
}
function db(v){return v<=-96?"off":(v>0?"+":"")+v.toFixed(1)+" dB"}
function draw(s){
  st=s;
  const ov=s.override&&s.override.on;
  $("ov").textContent=ov?"You have the show. Hand it back":"Take over the show";
  $("ov").className="big "+(ov?"hot":"");
  $("live").textContent=s.live?"Stop live audio":"Start live audio";
  $("live").className=s.live?"hot":"go";
  $("rec").textContent=s.recording.on?"Finish the take":"Record a take";
  $("rec").className=s.recording.on?"hot":"";
  $("recnote").textContent=(s.recording.error?s.recording.error+" ":"")+
    (s.recording.on?s.recording.stems.length+" stems recording to "+s.recording.archive:"")+
    (s.pipewire&&s.pipewire.note?" "+s.pipewire.note:"");
  $("clock").textContent=s.live?"live, "+(s.position_samples/s.rate).toFixed(1)+" s, "+s.xruns+" xruns":"not live";
  if(!dragging){
    const box=$("chans");
    if(box.children.length!==s.channels.length){
      box.innerHTML="";
      for(const c of s.channels){
        const d=document.createElement("div");d.className="row";
        d.innerHTML='<label></label><input type="range" min="-60" max="12" step="0.5"><output></output><button>Stop</button>';
        d.querySelector("label").textContent=c.name;
        const r=d.querySelector("input");
        r.oninput=()=>{dragging=true;d.querySelector("output").textContent=db(+r.value)};
        r.onchange=async()=>{const v=+r.value<=-60?-96:+r.value;const x=await call("bus.gain",{channel:c.name,db:v,ramp_ms:100});dragging=false;if(x)draw(x)};
        d.querySelector("button").onclick=async()=>{const x=await call("bus.stop",{channel:c.name});if(x)draw(x)};
        box.appendChild(d);
      }
    }
    s.channels.forEach((c,i)=>{const d=box.children[i];d.querySelector("input").value=Math.max(-60,c.gain_db);
      d.querySelector("output").textContent=db(c.gain_db);d.querySelector("button").disabled=!c.playing;
      d.title=c.file?c.file:""});
    $("bleed").value=Math.max(-60,s.bleed_db);$("bleedv").textContent=db(s.bleed_db);
  }
  const r=s.render;
  $("render").textContent=!r?"No render yet.":r.state==="running"?
    "Rendering "+r.scene+": frame "+r.frames_done+" of "+r.frames:
    r.state==="done"?"Finished "+r.out+" ("+r.frames+" frames in "+r.seconds+" s)":
    "Render "+r.state+(r.error?": "+r.error:"");
  $("rstop").disabled=!r||r.state!=="running";
  if(s.meters){
    const m=$("meters");m.innerHTML="";
    for(const b of s.meters){
      const d=document.createElement("div");d.className="row";
      const pct=Math.max(0,Math.min(100,(b.peak_db+60)/60*100));
      d.innerHTML='<label></label><div class="meter"><i></i></div><output></output>';
      d.querySelector("label").textContent=b.bus.replace("BUS_","").toLowerCase();
      const i=d.querySelector("i");i.style.width=pct+"%";if(b.peak_db>-1||b.overs)i.className="hot";
      d.querySelector("output").textContent=b.peak_db<=-96?"-inf":b.peak_db.toFixed(1);
      m.appendChild(d);
    }
  }
}
$("ov").onclick=async()=>{const on=!(st&&st.override.on);const x=await call("show.override",{on,note:"from the control page"});if(x)draw(x)};
$("live").onclick=async()=>{const x=await call("bus.live",{on:!st.live});if(x)draw(x)};
$("rec").onclick=async()=>{const x=await call("bus.record",{on:!st.recording.on,buses:true});if(x)draw(x)};
$("bleed").oninput=()=>{dragging=true;$("bleedv").textContent=db(+$("bleed").value)};
$("bleed").onchange=async()=>{const v=+$("bleed").value<=-60?-96:+$("bleed").value;const x=await call("bus.bleed",{db:v,ramp_ms:200});dragging=false;if(x)draw(x)};
$("rstop").onclick=async()=>{const x=await call("show.render.stop");if(x)draw(x)};
async function poll(){
  const s=await call("show.status");
  if(s){const m=await call("bus.status",{meters:true});if(m)s.meters=m.meters;draw(s)}
  setTimeout(poll,250);
}
poll();
</script></body></html>
)PAGE";

} // namespace playplay::console
