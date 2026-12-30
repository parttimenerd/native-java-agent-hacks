<template>
  <svg :width="w" :height="h" class="sh" role="img" aria-label="symbol table hunt">
    <!-- Zone 1 (y 0-170): exported vs full symbol table columns -->
    <g>
      <text x="20" y="16" class="colTitle">dlsym sees</text>
      <rect x="20" y="24" width="150" height="110" rx="6" class="listBox" />
      <text x="95" y="80" text-anchor="middle" class="bigNum">237</text>
      <text x="95" y="100" text-anchor="middle" class="smallLbl">exported symbols</text>
      <text v-if="step >= 2" x="95" y="150" text-anchor="middle" class="nullTag">dlsym() → NULL</text>

      <text x="220" y="16" class="colTitle">libjvm actually has</text>
      <rect x="220" y="24" width="320" height="110" rx="6" class="listBox listBoxFull" />
      <g clip-path="url(#sh-clip)">
        <text v-for="i in 6" :key="i" x="230" :y="rowBaseline(i)" class="symRow"
              :class="{ beamHit: step === 1 && i === beamRow }">{{ fakeSym(i) }}</text>
      </g>
      <rect v-if="step === 1" x="220" :y="rowBaseline(beamRow) - 11" width="320" height="15" class="beam" />
      <text x="380" y="168" text-anchor="middle" class="bigNum">71,821</text>
      <text x="380" y="186" text-anchor="middle" class="smallLbl">symbols total (nm | wc -l)</text>
    </g>

    <defs><clipPath id="sh-clip"><rect x="220" y="24" width="320" height="110" /></clipPath></defs>

    <!-- Zone 2 (y 195-265): mangled name decode -->
    <g v-if="step >= 3" transform="translate(20, 180)">
      <text x="0" y="0" class="colTitle">the real symbol, demangled piece by piece</text>
      <g v-for="(chunk, i) in mangleChunks" :key="i">
        <rect :x="chunkX(i)" y="12" :width="chunk.w" height="28" rx="4" :class="'chunk c' + (i % 4)" />
        <text :x="chunkX(i) + chunk.w / 2" y="31" text-anchor="middle" class="chunkText">{{ chunk.t }}</text>
      </g>
      <text x="0" y="62" class="arrowDown">↓ folds into <tspan class="decoded">Universe::_collectedHeap</tspan></text>
      <text x="0" y="82" class="javaAnalogy">(like Java's own "(II)I" descriptors — same idea, C++ edition)</text>
    </g>

    <!-- Zone 3 (y 300-340): dereference the live object -->
    <g v-if="step >= 4" transform="translate(20, 268)">
      <rect x="0" y="0" width="170" height="34" rx="4" class="cellBox" />
      <text x="85" y="22" text-anchor="middle" class="cellText">Universe::_collectedHeap</text>
      <path d="M170,17 L290,17" class="derefArrow" marker-end="url(#sh-arrow)" />
      <rect x="300" y="0" width="170" height="34" rx="4" class="cellBox heapBox" />
      <text x="385" y="22" text-anchor="middle" class="cellText">live G1CollectedHeap*</text>
    </g>

    <defs>
      <marker id="sh-arrow" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">
        <path d="M0,0 L10,5 L0,10 z" fill="#3a3a3a" />
      </marker>
    </defs>
  </svg>
</template>

<script setup>
import { computed, ref, watch, onUnmounted } from 'vue'
import { useSlideContext } from '@slidev/client'

const props = defineProps({
  width: { type: Number, default: 560 },
  height: { type: Number, default: 300 },
})
const w = props.width, h = props.height

let clicks = ref(0)
try { clicks = useSlideContext().$clicks } catch (e) { /* preview outside Slidev */ }
const step = computed(() => clicks.value)

// A few real (representative) private libjvm symbols for the scrolling column flavor —
// labeled "fake" only in the sense that we show a handful, not all 71,821; the real
// target (row 4, _collectedHeap) and the real counts (237 / 71,821) are not invented.
const sampleSymbols = [
  '_ZN8Universe9_heap_sizeE', '_ZN11CodeCache_sizeE', '_ZN12VM_Operation4nameEv',
  '_ZN8Universe14_collectedHeapE', '_ZN6Method11_i2i_entryE', '_ZN10JavaThread4nameEv',
]
const TARGET_ROW = 4 // _ZN8Universe14_collectedHeapE, the one find_symbol actually looks for
function fakeSym(i) { return sampleSymbols[(i - 1) % sampleSymbols.length] }
// Single source of truth for row N's text baseline y — the beam rect and the
// beamHit text class both derive their row position from this, so they can
// never point at two different rows again.
function rowBaseline(i) { return 38 + i * 15 }

// Sweeping search beam: cycles through rows while step === 1, then settles and STAYS on
// the row holding the real target symbol (a linear scan that finds its target and stops).
// Starts fresh only on the TRANSITION into step 1 (not on mount — Slidev may mount a
// neighbouring slide well before it's shown, which would let the beam finish early and
// silently land before anyone ever sees it move) and is torn down on unmount so it never
// outlives the component.
const beamRow = ref(1)
let beamTimer = null
function stopBeam() { if (beamTimer) { clearInterval(beamTimer); beamTimer = null } }
function startBeam() {
  stopBeam()
  beamRow.value = 1
  let n = 0
  beamTimer = setInterval(() => {
    n++
    // Walk 1,2,3,...,6,1,2,3 then land on TARGET_ROW and stay — never passes through it early.
    beamRow.value = n < 9 ? (((n - 1) % 6) + 1) : TARGET_ROW
    if (beamRow.value === TARGET_ROW && n >= 9) stopBeam()
  }, 180)
}
watch(step, (now, prev) => {
  if (now === 1 && prev !== 1) startBeam()
  if (now !== 1) stopBeam()
}, { immediate: true })
onUnmounted(stopBeam)

const mangleChunks = [
  { t: '_ZN', w: 56 },
  { t: '8Universe', w: 128 },
  { t: '14_collectedHeap', w: 190 },
  { t: 'E', w: 36 },
]
function chunkX(i) {
  let x = 0
  for (let j = 0; j < i; j++) x += mangleChunks[j].w + 8
  return x
}
</script>

<style scoped>
.sh { overflow: visible; font-family: 'JetBrains Mono', monospace; }
.colTitle { font-size: 13px; fill: #555; font-family: 'Lato', sans-serif; font-weight: 700; }
.listBox { fill: #fafafa; stroke: #222; stroke-width: 1.5; }
.listBoxFull { fill: #fff; }
.bigNum { font-size: 34px; fill: #191919; font-weight: 700; }
.smallLbl { font-size: 11px; fill: #777; font-family: 'Lato', sans-serif; }
.symRow { font-size: 10.5px; fill: #999; }
.symRow.beamHit { fill: #e3001b; font-weight: 700; }
.beam { fill: rgba(227,0,27,0.12); stroke: #e3001b; stroke-width: 1; }
.nullTag { font-size: 16px; fill: #e3001b; font-weight: 700; font-family: 'Lato', sans-serif; }
.chunk { stroke-width: 1.5; }
.chunk.c0 { fill: #fde8e8; stroke: #e3001b; }
.chunk.c1 { fill: #e8f0fe; stroke: #3b82f6; }
.chunk.c2 { fill: #e8fbe8; stroke: #16a34a; }
.chunk.c3 { fill: #fdf6e3; stroke: #d97706; }
.chunkText { font-size: 13px; fill: #191919; font-weight: 700; }
.arrowDown { font-size: 13px; fill: #888; font-family: 'Lato', sans-serif; }
.decoded { font-size: 19px; fill: #191919; font-weight: 700; }
.javaAnalogy { font-size: 12px; fill: #888; font-family: 'Lato', sans-serif; font-style: italic; }
.cellBox { fill: #fff; stroke: #222; stroke-width: 1.5; }
.heapBox { stroke: #e3001b; }
.cellText { font-size: 12px; fill: #191919; }
.derefArrow { stroke: #3a3a3a; stroke-width: 1.8; fill: none; }

html.dark .listBox, html.dark .listBoxFull, html.dark .cellBox { fill: #16161f; stroke: #999; }
html.dark .bigNum, html.dark .decoded, html.dark .cellText, html.dark .chunkText { fill: #eee; }
html.dark .colTitle { fill: #aaa; }
html.dark .symRow { fill: #777; }
</style>
