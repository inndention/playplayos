// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The PlayPlay OS authors
//
// The remote desktop's page: a sign-in box, then the console's screen with
// its mouse and keyboard.
namespace playplay::console {

extern const char* const kRemotePage;
const char* const kRemotePage = R"PP(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>PlayPlay remote desktop</title>
<style>
html,body{margin:0;height:100%;background:#090b0e;color:#e8e8ec;font:15px system-ui,sans-serif}
#bar{display:flex;align-items:center;gap:12px;height:36px;padding:0 12px;background:#1c1f26;border-bottom:1px solid #2c303a}
body.out{background:#090b0e url(/brand/login.png) center/cover no-repeat fixed}
#logo{height:16px;display:block}
#bar b{font-weight:600}#state{color:#9aa0ac;flex:1}
button{background:#2c303a;color:#e8e8ec;border:1px solid #3a3f4b;border-radius:4px;padding:5px 12px;font:inherit;cursor:pointer}
button.go{background:#ff7300;border-color:#ff7300;color:#090b0e;font-weight:600}
#login{max-width:340px;margin:12vh auto;padding:24px;background:rgba(20,23,29,.92);border:1px solid #2c303a;border-radius:8px}
#login h1{font-size:19px;margin:0 0 6px}#login p{color:#9aa0ac;margin:0 0 16px}
#login input{width:100%;box-sizing:border-box;padding:8px;margin:0 0 12px;background:#111317;color:#e8e8ec;border:1px solid #3a3f4b;border-radius:4px;font:inherit}
@media (min-width:900px) and (min-height:560px){body.out #login{margin:58vh 0 0 9vw}}
#why{color:#f87171;min-height:20px;margin-top:10px}
#view{display:none;height:calc(100% - 37px);align-items:center;justify-content:center}
#screen{max-width:100%;max-height:100%;cursor:default;outline:none;image-rendering:auto}
</style></head><body>
<div id="bar"><img id="logo" src="/brand/logo.png" alt=""><b>PlayPlay remote desktop</b><span id="state">Not signed in</span>
<button id="full" hidden>Full screen</button><button id="out" hidden>Sign out</button></div>
<form id="login" autocomplete="off">
<h1>Sign in</h1><p>The password is the one set in the console's Settings, under Remote desktop.</p>
<input id="pw" type="password" placeholder="Password" autocomplete="current-password" autofocus>
<button class="go" type="submit">Sign in</button><div id="why"></div></form>
<div id="view"><canvas id="screen" tabindex="0" width="1280" height="720"></canvas></div>
<script>
'use strict';
const $=id=>document.getElementById(id);
const cv=$('screen'),g=cv.getContext('2d');
let ws=null,busy=false,next=null,frames=0,shownAt=0,want=null;
// Browser key names to the console's (Linux) key numbers.
const K={Escape:1,Minus:12,Equal:13,Backspace:14,Tab:15,BracketLeft:26,BracketRight:27,Enter:28,
Semicolon:39,Quote:40,Backquote:41,Backslash:43,Comma:51,Period:52,Slash:53,NumpadMultiply:55,Space:57,
NumpadEnter:96,NumpadDivide:98,Home:102,ArrowUp:103,PageUp:104,ArrowLeft:105,ArrowRight:106,End:107,
ArrowDown:108,PageDown:109,Insert:110,Delete:111,Numpad7:71,Numpad8:72,Numpad9:73,NumpadSubtract:74,
Numpad4:75,Numpad5:76,Numpad6:77,NumpadAdd:78,Numpad1:79,Numpad2:80,Numpad3:81,Numpad0:82,NumpadDecimal:83,
F11:87,F12:88};
'1234567890'.split('').forEach((c,i)=>K['Digit'+c]=2+i);
'QWERTYUIOP'.split('').forEach((c,i)=>K['Key'+c]=16+i);
'ASDFGHJKL'.split('').forEach((c,i)=>K['Key'+c]=30+i);
'ZXCVBNM'.split('').forEach((c,i)=>K['Key'+c]=44+i);
for(let i=1;i<=10;i++)K['F'+i]=58+i;
$('logo').addEventListener('error',()=>{$('logo').style.display='none'});
function state(t){$('state').textContent=t}
function send(o){if(ws&&ws.readyState===1)ws.send(JSON.stringify(o))}
function showLogin(why){
  document.body.classList.add('out');$('login').style.display='block';$('view').style.display='none';
  $('out').hidden=true;$('full').hidden=true;$('why').textContent=why||'';state('Not signed in');$('pw').focus();
}
async function check(){
  try{
    const r=await fetch('/session',{cache:'no-store'});const j=await r.json();
    if(j.signed_in)watch();else showLogin(j.password_set?'':'No password is set on the console yet. Set one in Settings, under Remote desktop.');
  }catch(e){showLogin('The console isn\'t answering.')}
}
$('login').addEventListener('submit',async e=>{
  e.preventDefault();$('why').textContent='';
  const r=await fetch('/login',{method:'POST',headers:{'Content-Type':'application/json','X-PlayPlay':'1'},
    body:JSON.stringify({password:$('pw').value})});
  $('pw').value='';
  if(r.ok){watch();return}
  let j={};try{j=await r.json()}catch(_){}
  $('why').textContent=j.error||'That didn\'t work.';
});
$('out').onclick=async()=>{
  if(ws){ws.onclose=null;ws.close()}
  await fetch('/logout',{method:'POST',headers:{'X-PlayPlay':'1'}});showLogin('Signed out.');
};
$('full').onclick=()=>{const v=$('view');(v.requestFullscreen?v.requestFullscreen():null);cv.focus()};
function draw(blob){
  if(busy){next=blob;return}
  busy=true;
  createImageBitmap(blob).then(bm=>{
    if(cv.width!==bm.width||cv.height!==bm.height){cv.width=bm.width;cv.height=bm.height}
    g.drawImage(bm,0,0);bm.close();frames++;
  }).catch(()=>{}).finally(()=>{busy=false;if(next){const n=next;next=null;draw(n)}});
}
function watch(){
  document.body.classList.remove('out');$('login').style.display='none';$('view').style.display='flex';$('out').hidden=false;$('full').hidden=false;
  state('Connecting…');
  ws=new WebSocket((location.protocol==='https:'?'wss://':'ws://')+location.host+'/ws');
  ws.binaryType='blob';
  ws.onopen=()=>{state('Connected');cv.focus()};
  ws.onmessage=e=>{if(e.data instanceof Blob)draw(e.data)};
  ws.onclose=e=>{
    ws=null;
    if(e.code===4000){showLogin('You were signed out: the password changed or the session ended.');return}
    state('Disconnected. Trying again…');setTimeout(check,2000);
  };
}
setInterval(()=>{if(ws&&ws.readyState===1){state('Connected, '+frames+' frames a second');frames=0}},1000);
function at(e){
  const r=cv.getBoundingClientRect();
  return {t:'m',x:Math.min(1,Math.max(0,(e.clientX-r.left)/r.width)),y:Math.min(1,Math.max(0,(e.clientY-r.top)/r.height))};
}
cv.addEventListener('mousemove',e=>{
  if(!want)requestAnimationFrame(()=>{if(want)send(want);want=null});
  want=at(e);
});
cv.addEventListener('mousedown',e=>{if(e.button!==0&&e.button!==2)return;cv.focus();want=null;send(at(e));send({t:'b',d:true,r:e.button===2});e.preventDefault()});
window.addEventListener('mouseup',e=>{if((e.button!==0&&e.button!==2)||!ws)return;send({t:'b',d:false,r:e.button===2})});
cv.addEventListener('contextmenu',e=>e.preventDefault());
cv.addEventListener('keydown',e=>{
  const c=K[e.code];if(!c)return;
  e.preventDefault();
  send({t:'k',c:c,s:e.shiftKey,C:e.ctrlKey||e.metaKey,a:e.altKey,r:e.repeat});
});
check();
</script></body></html>
)PP";

} // namespace playplay::console
