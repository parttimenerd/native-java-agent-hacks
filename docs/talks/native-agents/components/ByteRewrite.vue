<template>
  <svg :width="w" :height="h" class="br" role="img" aria-label="inline byte patch">
    <defs>
      <marker id="br-arrow" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">
        <path d="M0,0 L10,5 L0,10 z" fill="#3a3a3a" />
      </marker>
      <marker id="br-arrow-red" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">
        <path d="M0,0 L10,5 L0,10 z" fill="#e3001b" />
      </marker>
    </defs>

    <!-- the function strip: instruction rows with an address ruler -->
    <text x="0" y="14" class="stripTitle">MetaspaceGC::compute_new_size</text>
    <g v-for="(row, i) in rows" :key="i">
      <text x="0" :y="rowY(i) + 15" class="ruler">+{{ i * 4 }}</text>
      <rect x="44" :y="rowY(i)" width="200" height="24" rx="3"
            :class="['instrRow', row.patched && step >= 1 ? 'instrRowRed' : '']" />
      <text x="54" :y="rowY(i) + 16" class="instrText">{{ row.patched && step >= 2 ? row.newText : row.text }}</text>
    </g>

    <!-- our hook: what the patched head now jumps into first -->
    <g v-if="step >= 1" transform="translate(290, 10)">
      <text x="0" y="4" class="stripTitle">hook_compute_new_size</text>
      <rect x="0" y="14" width="190" height="78" rx="4" class="hookBox" />
      <text x="10" y="34" class="instrText small">before = *capacity</text>
      <text x="10" y="54" class="instrText small">g_orig();  // → bounce stub</text>
      <text x="10" y="74" class="instrText small">log(after &gt; before…)</text>
    </g>

    <!-- bounce stub: appears on click 1, receives the displaced bytes on click 2 -->
    <g v-if="step >= 1" transform="translate(290, 105)">
      <text x="0" y="4" class="stripTitle">bounce stub</text>
      <rect x="0" y="14" width="190" :height="bounceRows.length * 20 + 10" rx="4" class="bounceBox" />
      <text v-for="(l, i) in (step >= 2 ? bounceRows : ['(empty)'])" :key="i"
            x="10" :y="32 + i * 18" class="instrText small">{{ l }}</text>
    </g>

    <!-- call token path -->
    <circle v-if="tokenPos" :cx="tokenPos.x" :cy="tokenPos.y" r="6" class="token" />
  </svg>
</template>

<script setup>
import { computed, ref, watchEffect } from 'vue'
import { useSlideContext } from '@slidev/client'

const props = defineProps({
  width: { type: Number, default: 500 },
  height: { type: Number, default: 300 },
})
const w = props.width, h = props.height

let clicks = ref(0)
try { clicks = useSlideContext().$clicks } catch (e) { /* preview outside Slidev */ }
const step = computed(() => clicks.value)

// The function's first 16 bytes (4 instructions) get displaced on aarch64;
// rows 4-6 are the untouched body, matching hotpatch.h's InlinePatch layout.
// Real disassembly of MetaspaceGC::compute_new_size on this talk's own build
// (SapMachine 26, aarch64 macOS): `lldb libjvm.dylib -o "disassemble -n
// 'MetaspaceGC::compute_new_size'"`. The patched rows are the real trampoline
// encoding from hotpatch.h's InlinePatch doc comment: ldr x9,#8 / br x9 /
// .quad <replacement> — the last row spans the 8-byte address (rows 3+4
// together are that one .quad, not two separate instructions).
const rows = [
  { text: 'sub sp, sp, #0xa0',       newText: 'ldr x9, #8',        patched: true },
  { text: 'stp d11,d10,[sp,#0x20]',  newText: 'br  x9',            patched: true },
  { text: 'stp d9,d8,[sp,#0x30]',    newText: '.quad hook (lo)',   patched: true },
  { text: 'stp x28,x27,[sp,#0x40]',  newText: '.quad hook (hi)',   patched: true },
  { text: 'stp x26,x25,[sp,#0x50]',  newText: 'stp x26,x25,[sp,#0x50]', patched: false },
  { text: '... (untouched body)',    newText: '... (untouched body)', patched: false },
  { text: 'ret',                     newText: 'ret',               patched: false },
]
function rowY(i) { return 24 + i * 28 }

// The 4 real displaced instructions, copied verbatim (no relocation needed — none
// of these 4 happen to be PC-relative on this build), followed by the SAME
// ldr-x9/br-x9/.quad trampoline encoding, now pointing at fn+16 instead of the hook.
const bounceRows = [
  'sub sp, sp, #0xa0',
  'stp d11,d10,[sp,#0x20]',
  'stp d9,d8,[sp,#0x30]',
  'stp x28,x27,[sp,#0x40]',
  'ldr x9, #8  ; jump back',
  'br  x9',
  '.quad fn+16',
]

// Call token: on click >=2, trace caller -> patched head -> (red) -> bounce stub ->
// its copied bytes -> jump back into row 4 of the original -> ret.
const tokenPos = ref(null)
let rafHandle = null, generation = 0
watchEffect(() => {
  if (rafHandle) cancelAnimationFrame(rafHandle)
  const myGen = ++generation
  if (step.value < 2) { tokenPos.value = null; return }
  const pts = [
    { x: 144, y: rowY(0) + 12 },                       // enters the patched head
    { x: 290 + 10, y: 10 + 14 + 40 },                  // jumps straight into our hook
    { x: 290 + 10, y: 10 + 14 + 55 },                  // hook calls g_orig() -> bounce stub
    { x: 290 + 10, y: 105 + 14 + 8 },                  // bounce stub: top row
    { x: 290 + 10, y: 105 + 14 + 8 + 3 * 18 },         // runs the 4 displaced instructions
    { x: 144, y: rowY(4) + 12 },                       // trampoline jumps back into row 4
    { x: 144, y: rowY(6) + 12 },                       // falls through to ret
  ]
  const start = performance.now(), dur = 1800
  function frame(t) {
    if (myGen !== generation) return
    const p = Math.min(1, (t - start) / dur)
    const seg = Math.max(0, Math.min(pts.length - 1.0001, p * (pts.length - 1)))
    const i = Math.max(0, Math.min(pts.length - 2, Math.floor(seg)))
    const f = seg - i
    const a = pts[i], b = pts[i + 1]
    if (a && b) tokenPos.value = { x: a.x + (b.x - a.x) * f, y: a.y + (b.y - a.y) * f }
    if (p < 1) rafHandle = requestAnimationFrame(frame)
  }
  rafHandle = requestAnimationFrame(frame)
})
</script>

<style scoped>
.br { overflow: visible; font-family: 'JetBrains Mono', monospace; }
.stripTitle { font-size: 12px; fill: #555; font-family: 'Lato', sans-serif; font-weight: 700; }
.ruler { font-size: 10px; fill: #888; }
.instrRow { fill: #fff; stroke: #222; stroke-width: 1.5; transition: fill 0.4s ease, stroke 0.4s ease; }
.instrRowRed { fill: #fde8e8; stroke: #e3001b; stroke-width: 2; }
.instrText { font-size: 12.5px; fill: #191919; }
.instrText.small { font-size: 11.5px; fill: #d4d4e0; }
.bounceBox { fill: #1e1e2a; stroke: #444; }
.hookBox { fill: #3a1515; stroke: #e3001b; }
.token { fill: #e3001b; stroke: #fff; stroke-width: 1.5; filter: drop-shadow(0 0 3px rgba(227,0,27,0.6)); }

html.dark .instrRow { fill: #16161f; stroke: #999; }
html.dark .instrText { fill: #eee; }
html.dark .stripTitle { fill: #aaa; }
html.dark .ruler { fill: #999; }
</style>
