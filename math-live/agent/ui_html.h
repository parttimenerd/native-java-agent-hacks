/*
 * ui_html.h — the browser UI served at GET / by the math-live agent.
 *
 * A single self-contained page (Alpine.js + D3 from CDNs) that polls
 * GET /status every 500 ms and drives POST /control. It talks to the server it
 * was loaded from, so it works on any port= the agent is started with.
 */
#pragma once

namespace ml {

inline const char* index_html() {
    static const char html[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>math-live — Method* patch visualiser</title>
<script src="https://unpkg.com/alpinejs@3.13.3/dist/cdn.min.js" defer></script>
<script src="https://d3js.org/d3.v7.min.js"></script>
<style>
:root{--bg:#0f1117;--panel:#1a1d27;--border:#2e3347;--accent:#5b8dee;--red:#e06c75;--green:#56b6c2;--yellow:#e5c07b;--purple:#c678dd;--text:#abb2bf;--bright:#e6e9f0;--mono:'JetBrains Mono','Fira Code',monospace}
*{box-sizing:border-box;margin:0;padding:0}
body{background:var(--bg);color:var(--text);font-family:-apple-system,sans-serif;padding:20px}
h1{color:var(--bright);font-size:1.3rem;margin-bottom:4px}
.subtitle{font-size:.8rem;margin-bottom:20px;opacity:.7}
.badge{display:inline-flex;align-items:center;gap:5px;font-size:.75rem;padding:3px 10px;border-radius:20px;border:1px solid}
.badge.live{border-color:var(--green);color:var(--green)}
.badge.dead{border-color:var(--red);color:var(--red)}
.dot{width:7px;height:7px;border-radius:50%;background:currentColor}
.badge.live .dot{animation:pulse 1.5s infinite}
@keyframes pulse{0%,100%{opacity:1}50%{opacity:.3}}
.layout{display:grid;grid-template-columns:1fr 1fr;gap:20px;margin-top:20px}
@media(max-width:900px){.layout{grid-template-columns:1fr}}
.panel{background:var(--panel);border:1px solid var(--border);border-radius:8px;padding:16px}
.panel-title{font-size:.7rem;text-transform:uppercase;letter-spacing:.1em;color:var(--accent);margin-bottom:14px}
.method-card{border:1px solid var(--border);border-radius:6px;padding:10px 12px;margin-bottom:10px;transition:border-color .3s}
.method-card.mode-zero{border-color:var(--yellow)}.method-card.mode-swap{border-color:var(--red)}
.method-header{display:flex;align-items:center;justify-content:space-between;margin-bottom:6px}
.method-name{font-family:var(--mono);font-size:.85rem;color:var(--bright);font-weight:600}
.method-sig{font-family:var(--mono);font-size:.72rem;color:#555d73;margin-top:1px}
.call-count{font-family:var(--mono);font-size:.85rem;font-weight:700;color:var(--yellow);min-width:60px;text-align:right;transition:all .15s}
.call-count.flash{color:#fff;text-shadow:0 0 8px var(--yellow)}
.mode-badge{font-size:.68rem;padding:2px 8px;border-radius:3px;font-family:var(--mono)}
.mode-badge.normal{background:#22273a;color:var(--green)}.mode-badge.zero{background:#2a2200;color:var(--yellow)}.mode-badge.swap{background:#2a1e1e;color:var(--red)}
select,input[type=number],input[type=range]{background:#22273a;border:1px solid var(--border);border-radius:4px;color:var(--bright);padding:5px 8px;font-size:.8rem;width:100%;margin-top:4px;font-family:var(--mono)}
.ctrl-row{margin-bottom:12px}.ctrl-label{font-size:.75rem;color:var(--text);margin-bottom:3px}
button{background:#252836;border:1px solid var(--border);border-radius:5px;color:var(--bright);padding:6px 14px;cursor:pointer;font-size:.8rem;transition:all .2s}
button:hover{background:var(--accent);border-color:var(--accent);color:#fff}
button.danger{border-color:var(--red)}button.danger:hover{background:var(--red)}
.toggle-btn{padding:5px 12px;font-size:.75rem}.toggle-btn.on{background:var(--accent);border-color:var(--accent);color:#fff}
#vtable-svg{width:100%;overflow:visible;margin-top:8px}
.vtable-explain{font-size:.78rem;line-height:1.6;color:var(--text);margin-bottom:10px}
.vtable-explain code{background:#22273a;padding:1px 5px;border-radius:3px;font-family:var(--mono);font-size:.75em;color:var(--yellow)}
.log-panel{margin-top:20px}.log-area{background:#0d0f18;border:1px solid var(--border);border-radius:6px;padding:10px;height:140px;overflow-y:auto;font-family:var(--mono);font-size:.75rem}
.log-line{padding:1px 0;color:var(--text)}.log-line .ts{color:#555d73}.log-line .ev{color:var(--accent)}.log-line .change{color:var(--yellow)}
</style>
</head>
<body x-data="app()" x-init="init()">
<div style="display:flex;align-items:center;gap:12px;flex-wrap:wrap">
  <h1>math-live</h1>
  <span class="badge" :class="connected?'live':'dead'"><span class="dot"></span><span x-text="connected?'LIVE':'DISCONNECTED'"></span></span>
  <span style="font-size:.75rem;color:#555d73" x-show="connected">polling 500ms · Method* surgery via gHotSpotVMStructs</span>
</div>
<p class="subtitle">Live Method entry-point patch visualiser — no debugger APIs, pure Method* surgery</p>
<div class="layout">
  <div>
    <div class="panel">
      <div class="panel-title">Intercepted methods</div>
      <template x-for="m in methods" :key="m.key">
        <div class="method-card" :class="cardClass(m)">
          <div class="method-header">
            <div><div class="method-name" x-text="m.label"></div><div class="method-sig" x-text="m.sig"></div></div>
            <div style="text-align:right">
              <div class="call-count" :id="'cnt-'+m.key" x-text="m.calls.toLocaleString()"></div>
              <div style="margin-top:4px"><span class="mode-badge" :class="modeBadgeClass(m)" x-text="modeLabel(m)"></span></div>
            </div>
          </div>
        </div>
      </template>
      <button class="danger" style="width:100%;margin-top:6px" @click="resetCounters()">↺ Reset counters</button>
    </div>
    <div class="panel" style="margin-top:20px">
      <div class="panel-title">How it works</div>
      <p class="vtable-explain">
        This agent reads <code>gHotSpotVMStructs</code> to find the byte offset of
        <code>Method::_from_interpreted_entry</code>, then locates each target
        <code>Method*</code> via <code>checked_resolve_jmethod_id</code> (private libjvm symbol).<br><br>
        For each method, an aarch64 machine-code stub is written into an
        <code>mmap(RWX)</code> page. The stub reads args from the Java expression stack
        (<code>r20/esp</code>), computes the patched result, restores the caller's SP
        (<code>r19</code>), and returns — matching the interpreter entry ABI exactly.<br><br>
        Switching modes atomically swaps the <code>_from_interpreted_entry</code> pointer
        to a different pre-compiled stub in the same page.
      </p>
      <svg id="vtable-svg" height="180"></svg>
    </div>
  </div>
  <div>
    <div class="panel">
      <div class="panel-title">Patch controls</div>
      <div class="ctrl-row"><div class="ctrl-label">Math.min(int a, int b)</div>
        <select x-model.number="ctrl.minMode" @change="setMode('setMinMode',ctrl.minMode)">
          <option value="0">Normal — return min(a,b)</option><option value="1">Always return 0</option><option value="2">⇄ Swapped — return max(a,b)</option>
        </select></div>
      <div class="ctrl-row"><div class="ctrl-label">Math.max(int a, int b)</div>
        <select x-model.number="ctrl.maxMode" @change="setMode('setMaxMode',ctrl.maxMode)">
          <option value="0">Normal — return max(a,b)</option><option value="1">Always return 0</option><option value="2">⇄ Swapped — return min(a,b)</option>
        </select></div>
      <div class="ctrl-row"><div class="ctrl-label">Math.abs(int x)</div>
        <select x-model.number="ctrl.absMode" @change="setMode('setAbsMode',ctrl.absMode)">
          <option value="0">Normal — return |x|</option><option value="1">Always return 0</option>
        </select></div>
      <div class="ctrl-row"><div class="ctrl-label">Math.floor(double x)</div>
        <select x-model.number="ctrl.floorMode" @change="setMode('setFloorMode',ctrl.floorMode)">
          <option value="0">Normal — return ⌊x⌋</option><option value="1">Always return 0.0</option>
        </select></div>
      <hr style="border-color:var(--border);margin:14px 0">
      <div class="ctrl-row">
        <div class="ctrl-label" style="display:flex;align-items:center;justify-content:space-between">
          <span>Math.random()</span>
          <button class="toggle-btn" :class="ctrl.randomOverride?'on':''" @click="ctrl.randomOverride=!ctrl.randomOverride;sendRandomOverride()">
            <span x-text="ctrl.randomOverride?'⚡ Override ON':'Override OFF'"></span>
          </button>
        </div>
        <div x-show="ctrl.randomOverride" style="margin-top:8px">
          <div class="ctrl-label">Fixed value: <span x-text="ctrl.randomValue.toFixed(4)" style="color:var(--yellow)"></span></div>
          <input type="range" min="0" max="1" step="0.01" x-model.number="ctrl.randomValue" @change="sendRandomOverride()">
          <input type="number" min="0" max="1" step="0.01" x-model.number="ctrl.randomValue" @change="sendRandomOverride()" style="margin-top:6px">
        </div>
      </div>
    </div>
    <div class="panel" style="margin-top:20px">
      <div class="panel-title">Try in the REPL</div>
      <div style="font-family:var(--mono);font-size:.78rem;line-height:2;color:var(--text)">
        <div><span style="color:#555d73">&gt;</span> min(3, 7)  <span style="color:#555d73">→ normally 3</span></div>
        <div><span style="color:#555d73">&gt;</span> max(3, 7)  <span style="color:#555d73">→ normally 7</span></div>
        <div><span style="color:#555d73">&gt;</span> abs(-5)    <span style="color:#555d73">→ normally 5</span></div>
        <div><span style="color:#555d73">&gt;</span> floor(3.9) <span style="color:#555d73">→ normally 3</span></div>
        <div><span style="color:#555d73">&gt;</span> random()   <span style="color:#555d73">→ 0.0–1.0</span></div>
      </div>
    </div>
  </div>
</div>
<div class="log-panel"><div class="panel">
  <div class="panel-title" style="display:flex;justify-content:space-between">
    <span>Event log</span><button style="padding:2px 8px;font-size:.7rem" @click="log=[]">clear</button>
  </div>
  <div class="log-area" id="logArea">
    <template x-for="(l,i) in log" :key="i"><div class="log-line" x-html="l"></div></template>
  </div>
</div></div>
<script>
// Same origin as the page, so the UI works on whatever port= the agent uses.
const API='';
function app(){return{
  connected:false,
  methods:[
    {key:'min',  label:'Math.min',  sig:'(int a, int b) → int',   calls:0,mode:0},
    {key:'max',  label:'Math.max',  sig:'(int a, int b) → int',   calls:0,mode:0},
    {key:'random',label:'Math.random',sig:'() → double',          calls:0,mode:0,isRandom:true},
    {key:'abs',  label:'Math.abs',  sig:'(int x) → int',          calls:0,mode:0},
    {key:'floor',label:'Math.floor',sig:'(double x) → double',    calls:0,mode:0},
  ],
  ctrl:{minMode:0,maxMode:0,absMode:0,floorMode:0,randomOverride:false,randomValue:0.42},
  log:[],prevCalls:{},
  init(){this.poll();setInterval(()=>this.poll(),500);setTimeout(()=>this.drawDiagram(),300)},
  async poll(){try{const r=await fetch(API+'/status');if(!r.ok)throw 0;const d=await r.json();this.connected=true;this.update(d);}catch{this.connected=false;}},
  update(d){
    const modes={min:d.min_mode,max:d.max_mode,abs:d.abs_mode,floor:d.floor_mode,random:0};
    const calls=d.calls;
    for(const m of this.methods){
      const nc=calls[m.key]??0,oc=this.prevCalls[m.key]??0,delta=nc-oc;
      if(delta>0){this.flash('cnt-'+m.key);this.addLog(`<span class="ts">${ts()}</span> <span class="ev">${m.label}</span> called <span class="change">+${delta}</span> (total ${nc.toLocaleString()})`);}
      m.calls=nc;m.mode=modes[m.key]??0;this.prevCalls[m.key]=nc;
    }
    if(document.activeElement.tagName!=='SELECT'){this.ctrl.minMode=d.min_mode;this.ctrl.maxMode=d.max_mode;this.ctrl.absMode=d.abs_mode;this.ctrl.floorMode=d.floor_mode;}
    this.ctrl.randomOverride=d.random_override;
    if(!document.activeElement.closest('input'))this.ctrl.randomValue=parseFloat(d.random_value.toFixed(4));
    this.updateDiagram(d);
  },
  flash(id){const el=document.getElementById(id);if(!el)return;el.classList.add('flash');setTimeout(()=>el.classList.remove('flash'),300);},
  addLog(msg){this.log.unshift(msg);if(this.log.length>60)this.log.pop();this.$nextTick(()=>{const a=document.getElementById('logArea');if(a)a.scrollTop=0;});},
  cardClass(m){if(m.mode===1)return'method-card mode-zero';if(m.mode===2)return'method-card mode-swap';return'method-card';},
  modeBadgeClass(m){if(m.mode===1)return'mode-badge zero';if(m.mode===2)return'mode-badge swap';return'mode-badge normal';},
  modeLabel(m){if(m.key==='random')return this.ctrl.randomOverride?`fixed ${this.ctrl.randomValue.toFixed(3)}`:'normal';if(m.mode===1)return'always 0';if(m.mode===2)return'swapped';return'normal';},
  async setMode(method,arg){this.addLog(`<span class="ts">${ts()}</span> <span class="change">→ ${method}(${arg})</span>`);await fetch(API+'/control',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({method,arg})});},
  async sendRandomOverride(){await fetch(API+'/control',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({method:'setRandomOverride',enabled:this.ctrl.randomOverride,value:this.ctrl.randomValue})});this.addLog(`<span class="ts">${ts()}</span> <span class="change">→ random override: ${this.ctrl.randomOverride?this.ctrl.randomValue.toFixed(4):'off'}</span>`);},
  async resetCounters(){await fetch(API+'/control',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({method:'resetCounters'})});this.addLog(`<span class="ts">${ts()}</span> <span class="change">counters reset</span>`);},
  drawDiagram(){
    const svg=d3.select('#vtable-svg');
    svg.selectAll('*').remove();
    const W=document.getElementById('vtable-svg').getBoundingClientRect().width||400,H=180;
    svg.attr('viewBox',`0 0 ${W} ${H}`);
    const slotH=26,slotW=200,startX=W/2-slotW/2,startY=10;
    const labels=['min(II)I','max(II)I','random()D','abs(I)I','floor(D)D'];
    const colors={0:'#3a4256',1:'#2a2200',2:'#2a1e1e'};
    const tc={0:'#abb2bf',1:'#e5c07b',2:'#e06c75'};
    svg.append('text').attr('x',startX-70).attr('y',startY+slotH/2+8).attr('fill','#5b8dee').attr('font-size',11).attr('font-family','monospace').text('_from_interp →');
    labels.forEach((name,i)=>{
      const y=startY+i*(slotH+3);
      const mode=i===0?this.ctrl.minMode:i===1?this.ctrl.maxMode:i===3?this.ctrl.absMode:i===4?this.ctrl.floorMode:0;
      const bg=mode===1?colors[1]:mode===2?colors[2]:colors[0];
      const tcol=mode===1?tc[1]:mode===2?tc[2]:tc[0];
      svg.append('rect').attr('x',startX).attr('y',y).attr('width',slotW).attr('height',slotH).attr('rx',3).attr('fill',bg).attr('stroke','#2e3347').attr('stroke-width',1).attr('id','slot-rect-'+i);
      svg.append('text').attr('x',startX+8).attr('y',y+17).attr('fill','#555d73').attr('font-size',10).attr('font-family','monospace').text(`[${i}]`);
      svg.append('text').attr('x',startX+30).attr('y',y+17).attr('fill',tcol).attr('font-size',11).attr('font-family','monospace').attr('id','slot-text-'+i).text(name);
      svg.append('text').attr('x',startX+slotW-6).attr('y',y+17).attr('fill','#e5c07b').attr('font-size',10).attr('font-family','monospace').attr('text-anchor','end').attr('id','slot-cnt-'+i).text(this.methods[i]?.calls??0);
    });
    svg.append('text').attr('x',startX+slotW+8).attr('y',startY+18).attr('fill','#56b6c2').attr('font-size',10).text('← mmap RWX stub');
  },
  updateDiagram(d){
    const modes=[d.min_mode,d.max_mode,0,d.abs_mode,d.floor_mode];
    const colors={0:'#3a4256',1:'#2a2200',2:'#2a1e1e'};
    const tc={0:'#abb2bf',1:'#e5c07b',2:'#e06c75'};
    for(let i=0;i<5;i++){
      const m=modes[i]??0;
      d3.select('#slot-rect-'+i).attr('fill',colors[m]);
      d3.select('#slot-text-'+i).attr('fill',tc[m]);
      d3.select('#slot-cnt-'+i).text(this.methods[i]?.calls??0);
    }
    const rc=d.random_override?'#2e1e3a':'#3a4256';
    d3.select('#slot-rect-2').attr('fill',rc);
    d3.select('#slot-text-2').attr('fill',d.random_override?'#c678dd':'#abb2bf');
  },
};}
function ts(){const n=new Date();return`${String(n.getHours()).padStart(2,'0')}:${String(n.getMinutes()).padStart(2,'0')}:${String(n.getSeconds()).padStart(2,'0')}`;}
</script>
</body>
</html>)HTML";
    return html;
}

} // namespace ml
