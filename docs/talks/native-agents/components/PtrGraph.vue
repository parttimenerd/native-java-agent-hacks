<template>
  <svg :width="w" :height="h" class="pg" role="img" aria-label="pointer diagram">
    <defs>
      <marker id="pg-arrow" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">
        <path d="M0,0 L10,5 L0,10 z" fill="#3a3a3a" />
      </marker>
      <marker id="pg-arrow-red" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">
        <path d="M0,0 L10,5 L0,10 z" fill="#e3001b" />
      </marker>
    </defs>

    <!-- edges -->
    <g v-for="e in edgeList" :key="e.id">
      <path :d="e.path" fill="none" :class="['edge', e.red ? 'edge-red' : '']"
            :marker-end="e.red ? 'url(#pg-arrow-red)' : 'url(#pg-arrow)'" />
      <text v-if="e.label" :x="e.labelPos.x" :y="e.labelPos.y" class="edge-label" text-anchor="middle">{{ e.label }}</text>
    </g>

    <!-- blocks -->
    <g v-for="b in visibleBlocks" :key="b.id">
      <!-- optional icon to the left of a data block (e.g. a cat/dog silhouette) -->
      <g v-if="b.icon" :transform="`translate(${b.x - 58}, ${b.y - 7}) scale(0.019)`" class="iconG">
        <g v-if="ICONS[b.icon].transform" :transform="ICONS[b.icon].transform">
          <path :d="ICONS[b.icon].d" />
        </g>
        <path v-else :d="ICONS[b.icon].d" />
      </g>

      <!-- speech bubble: to the left of the block when there's room, otherwise above it
           (a block sitting near the diagram's left edge, like a thread at x:10, has no
           room for a left-side bubble — this was a real bug: the bubble rendered off-canvas) -->
      <g v-if="b.bubble && b.x >= 150" :transform="`translate(${b.x - 150}, ${b.y - 4})`">
        <rect x="0" y="0" width="84" height="28" rx="8" class="bubbleBox" />
        <path d="M80,10 L92,14 L80,18 Z" class="bubbleBox" />
        <text :key="b.bubble.text" x="42" y="19" text-anchor="middle" class="bubbleText">{{ b.bubble.text }}</text>
      </g>
      <g v-else-if="b.bubble" :transform="`translate(${b.x}, ${b.y - 78})`">
        <rect x="0" y="0" width="84" height="28" rx="8" class="bubbleBox" />
        <path d="M14,28 L18,40 L22,28 Z" class="bubbleBox" />
        <text :key="b.bubble.text" x="42" y="19" text-anchor="middle" class="bubbleText">{{ b.bubble.text }}</text>
      </g>

      <!-- offset ruler above a data block -->
      <g v-if="b.kind === 'data' && b.cells">
        <text v-for="(c, i) in b.cells" :key="'ofs'+i" class="ruler"
              :x="cellX(b, i) + cellW(b, i) / 2" :y="b.y - 8" text-anchor="middle">{{ c.offset || '' }}</text>
      </g>

      <!-- data block: row of white cells -->
      <g v-if="b.kind === 'data'">
        <rect :x="b.x" :y="b.y" :width="blockW(b)" :height="cellH" rx="4" class="data-outer" />
        <g v-for="(c, i) in b.cells" :key="i">
          <rect :x="cellX(b, i)" :y="b.y" :width="cellW(b, i)" :height="cellH"
                :class="['cell', c.flash ? 'cell-flash' : '']" />
          <text :x="cellX(b, i) + cellW(b, i) / 2" :y="b.y + cellH / 2 + 5" text-anchor="middle" class="cell-text">{{ c.label }}</text>
        </g>
        <text :x="b.x" :y="b.y - 22" class="blockTitle">{{ b.title }}</text>
      </g>

      <!-- code block: dark block with instruction lines -->
      <g v-else-if="b.kind === 'code'">
        <rect :x="b.x" :y="b.y" :width="b.w || 190" :height="codeH(b)" rx="6" :class="['code-outer', b.red ? 'code-outer-red' : '']" />
        <text v-for="(l, i) in b.lines" :key="i" :x="b.x + 12" :y="b.y + 24 + i * 19" class="code-line">{{ l }}</text>
        <text :x="b.x" :y="b.y - 10" class="blockTitle">{{ b.title }}</text>
      </g>
    </g>

    <!-- call token -->
    <circle v-if="tokenPos" :cx="tokenPos.x" :cy="tokenPos.y" r="7" class="token" />
    <text v-if="callBadge" :x="w - 14" :y="24" text-anchor="end" class="badge">{{ callBadge }}</text>
  </svg>
</template>

<script setup>
import { computed, ref, watch, watchEffect } from 'vue'
import { useSlideContext } from '@slidev/client'
import { ICONS } from './animals.js'

const props = defineProps({
  blocks: { type: Array, required: true },   // [{id, kind:'data'|'code', x, y, w?, title, cells?:[{label, offset?}], lines?:[...]}]
  edges:  { type: Array, default: () => [] }, // [{id?, from:'blockId' | 'blockId.i', to:'blockId' | 'blockId.i', label?}]
  steps:  { type: Array, default: () => [] }, // [{show:[ids]}, {retarget:{edge, to}}, {setCell:{block,i,label}}, {call:[path]}]
  width:  { type: Number, default: 860 },
  height: { type: Number, default: 300 },
})

const w = props.width, h = props.height
const cellH = 34

let clicks = ref(0)
try {
  const { $clicks } = useSlideContext()
  clicks = $clicks
} catch (e) { /* not inside a Slidev slide context (e.g. isolated preview) */ }

const step = computed(() => Math.min(clicks.value, props.steps.length))

// Accumulate state from steps[0..step)
const state = computed(() => {
  const shown = new Set(props.blocks.filter(b => b.always !== false).map(b => b.id))
  const retargets = {}   // edgeId -> toId
  const cellOverrides = {} // "blockId.i" -> label
  const flashes = new Set()
  const bubbles = {}     // blockId -> {text, icon?} already "landed" (not the newest-pending one)
  let call = null
  let newestSpeakBlock = null
  let pendingBubble = null // the latest step's {block, text, icon}, held back until the token arrives
  for (let i = 0; i < step.value; i++) {
    const s = props.steps[i]
    if (!s) continue
    if (s.show) s.show.forEach(id => shown.add(id))
    if (s.hide) s.hide.forEach(id => shown.delete(id))
    if (s.retarget) {
      if (s.retarget.revert) {
        delete retargets[s.retarget.edge]
        flashes.delete(s.retarget.edge)
      } else {
        retargets[s.retarget.edge] = s.retarget.to
        flashes.add(s.retarget.edge)
      }
    }
    if (s.retargets) {
      for (const r of s.retargets) {
        if (r.revert) { delete retargets[r.edge]; flashes.delete(r.edge) }
        else { retargets[r.edge] = r.to; flashes.add(r.edge) }
      }
    }
    if (s.setCell) {
      cellOverrides[`${s.setCell.block}.${s.setCell.i}`] = s.setCell.label
      flashes.add(`${s.setCell.block}.${s.setCell.i}`)
    }
    if (s.call) call = s.call
    if (s.speak) {
      // Keep the PREVIOUS bubble text for this block until the token for this exact
      // step has arrived — bubblesPending holds the "next" text, bubbles holds what's
      // actually shown right now. The newest step's bubble is the only one gated.
      const isNewestStep = i === step.value - 1
      if (isNewestStep) {
        newestSpeakBlock = s.speak.block
        pendingBubble = { block: s.speak.block, text: s.speak.text, icon: s.speak.icon }
      } else {
        bubbles[s.speak.block] = { text: s.speak.text, icon: s.speak.icon }
      }
    }
  }
  return { shown, retargets, cellOverrides, flashes, call, bubbles, newestSpeakBlock, pendingBubble }
})

// The newest step's speech bubble waits for the call token to actually arrive before
// showing its new text — older bubbles (and any bubble on backward navigation) show
// immediately. Resets whenever the call path changes; "arrived" flips once the token's
// own animation reaches p>=1 (see the token watchEffect below).
const tokenArrived = ref(true)
watch(() => state.value.call, () => { tokenArrived.value = false })
watch(clicks, (now, prev) => {
  if (now < prev) tokenArrived.value = true // backward nav: never make them wait
})

const visibleBlocks = computed(() => props.blocks
  .filter(b => state.value.shown.has(b.id))
  .map(b => {
    const isNewest = state.value.newestSpeakBlock === b.id
    const landed = state.value.bubbles[b.id] || null
    // The newest step's bubble shows its NEW text/icon only once the token has arrived;
    // until then it shows whatever this block's bubble said before (or nothing, if this
    // is its first line). Every other block's bubble shows immediately, as already
    // resolved by the state accumulator above.
    const pending = isNewest && state.value.pendingBubble
    const useNew = pending && tokenArrived.value
    const bubbleContent = useNew ? state.value.pendingBubble : landed
    const bubble = bubbleContent ? { text: bubbleContent.text } : null
    if (useNew && state.value.pendingBubble.icon) b = { ...b, icon: state.value.pendingBubble.icon }
    if (b.kind !== 'data' || !b.cells) return { ...b, bubble }
    return {
      ...b,
      bubble,
      cells: b.cells.map((c, i) => ({
        ...c,
        label: state.value.cellOverrides[`${b.id}.${i}`] ?? c.label,
        flash: state.value.flashes.has(`${b.id}.${i}`),
      })),
    }
  }))

function blockById(id) { return props.blocks.find(b => b.id === id) }
// Cell width respects its own label length (min 62px, ~8.2px/char at 13px mono + padding)
// so a short "speak" cell and a long "_from_interp" cell don't fight for the same 76px.
function cellW(b, i) {
  const label = b.cells?.[i]?.label ?? ''
  return Math.max(62, 20 + label.length * 8.2)
}
function blockW(b) {
  if (!b.cells) return 76
  let total = 0
  for (let i = 0; i < b.cells.length; i++) total += cellW(b, i)
  return total
}
function cellX(b, i) {
  let x = b.x
  for (let j = 0; j < i; j++) x += cellW(b, j)
  return x
}
function codeH(b) { return 28 + (b.lines?.length || 1) * 19 }

// A "blockId" or "blockId.i" anchor's center point and bounding box, in local coords.
function anchorGeom(spec) {
  const [id, idxStr] = spec.split('.')
  const b = blockById(id)
  if (!b) return { cx: 0, cy: 0, x: 0, y: 0, w: 0, h: 0 }
  if (b.kind === 'data' && idxStr !== undefined) {
    const i = +idxStr
    const x = cellX(b, i), w = cellW(b, i)
    return { cx: x + w / 2, cy: b.y + cellH / 2, x, y: b.y, w, h: cellH }
  }
  if (b.kind === 'code') {
    const w = b.w || 190, hh = codeH(b)
    return { cx: b.x + w / 2, cy: b.y + hh / 2, x: b.x, y: b.y, w, h: hh }
  }
  const w = blockW(b)
  return { cx: b.x + w / 2, cy: b.y + cellH / 2, x: b.x, y: b.y, w, h: cellH }
}

// Point where a line from the box's center toward (tx,ty) crosses the box border —
// i.e. the box's edge point facing the other shape, whichever side that is.
function borderPoint(g, tx, ty) {
  const dx = tx - g.cx, dy = ty - g.cy
  if (dx === 0 && dy === 0) return { x: g.cx, y: g.cy }
  const hw = g.w / 2, hh = g.h / 2
  const scaleX = dx !== 0 ? hw / Math.abs(dx) : Infinity
  const scaleY = dy !== 0 ? hh / Math.abs(dy) : Infinity
  const s = Math.min(scaleX, scaleY)
  return { x: g.cx + dx * s, y: g.cy + dy * s }
}

const edgeList = computed(() => props.edges
  .filter(e => {
    const fromId = e.from.split('.')[0]
    return state.value.shown.has(fromId)
  })
  .map((e, idx) => {
    const to = state.value.retargets[e.id || `${e.from}->${e.to}`] || e.to
    const toId = to.split('.')[0]
    if (!state.value.shown.has(toId)) return null
    const red = state.value.flashes.has(e.id || `${e.from}->${e.to}`)
    const gFrom = anchorGeom(e.from), gTo = anchorGeom(to)
    // Exit/entry points face each other's centers, each nudged out 6px so the
    // arrowhead marker (which sits ON the path end) clears the border cleanly.
    const p1raw = borderPoint(gFrom, gTo.cx, gTo.cy)
    const p2raw = borderPoint(gTo, gFrom.cx, gFrom.cy)
    const nudge = (from, to, d) => {
      const dx = to.x - from.x, dy = to.y - from.y, len = Math.hypot(dx, dy) || 1
      return { x: from.x - (dx / len) * d, y: from.y - (dy / len) * d }
    }
    const p1 = nudge(p1raw, p2raw, 0) // start: flush with the border, no gap needed
    const p2 = nudge(p2raw, p1raw, 6) // end: pull back 6px so the arrow tip, not the line, touches the box
    // Gentle horizontal-S curve only when the two points aren't roughly aligned;
    // a near-straight line stays straight (markers orient correctly on straight runs).
    const dx = p2.x - p1.x, dy = p2.y - p1.y
    const nearlyStraight = Math.abs(dy) < 14 || Math.abs(dx) < 14
    const path = nearlyStraight
      ? `M${p1.x},${p1.y} L${p2.x},${p2.y}`
      : `M${p1.x},${p1.y} C${p1.x + dx * 0.5},${p1.y} ${p2.x - dx * 0.5},${p2.y} ${p2.x},${p2.y}`
    return { id: e.id || idx, path, red, label: e.label, labelPos: { x: (p1.x + p2.x) / 2, y: (p1.y + p2.y) / 2 - 6 } }
  })
  .filter(Boolean))

// Call token: animate along the resolved path of block/cell ids in state.value.call
const tokenPos = ref(null)
let rafHandle = null
let rafGeneration = 0
watchEffect(() => {
  if (rafHandle) cancelAnimationFrame(rafHandle)
  const myGeneration = ++rafGeneration
  const path = state.value.call
  if (!path || path.length < 2) {
    tokenPos.value = null
    // No token animation this step — a bubble waiting on "the token arrived" would
    // otherwise wait forever, so resolve it immediately.
    tokenArrived.value = true
    return
  }
  const pts = []
  for (let i = 0; i < path.length - 1; i++) {
    const gFrom = anchorGeom(path[i]), gTo = anchorGeom(path[i + 1])
    pts.push(borderPoint(gFrom, gTo.cx, gTo.cy))
    pts.push(borderPoint(gTo, gFrom.cx, gFrom.cy))
  }
  if (pts.length < 2) { tokenPos.value = null; tokenArrived.value = true; return }
  const start = performance.now()
  const dur = 1400
  function frame(t) {
    // A watchEffect re-run bumps rafGeneration and cancels rafHandle, but a frame
    // already queued this tick can still fire once before cancellation lands —
    // this guard makes that stray fire a no-op instead of touching stale pts.
    if (myGeneration !== rafGeneration) return
    const p = Math.min(1, (t - start) / dur)
    const seg = Math.max(0, Math.min(pts.length - 1.0001, p * (pts.length - 1)))
    const i = Math.max(0, Math.min(pts.length - 2, Math.floor(seg)))
    const f = seg - i
    const a = pts[i], b = pts[i + 1]
    if (a && b) tokenPos.value = { x: a.x + (b.x - a.x) * f, y: a.y + (b.y - a.y) * f }
    if (p < 1) rafHandle = requestAnimationFrame(frame)
    else tokenArrived.value = true
  }
  rafHandle = requestAnimationFrame(frame)
})

const callBadge = computed(() => {
  const s = props.steps.slice(0, step.value).reverse().find(s => s.callCount)
  return s ? s.callCount : null
})
</script>

<style scoped>
.pg { overflow: visible; font-family: 'JetBrains Mono', monospace; }
.edge { stroke: #3a3a3a; stroke-width: 1.8; transition: d 0.4s ease; }
.edge-red { stroke: #e3001b; stroke-width: 2.2; }
.edge-label { font-size: 11px; fill: #777; font-family: 'Lato', sans-serif; }
.ruler { font-size: 10px; fill: #888; }
.data-outer { fill: none; stroke: none; }
.cell { fill: #fff; stroke: #222; stroke-width: 1.5; transition: fill 0.5s ease; }
.cell-flash { fill: #ffe3e3; stroke: #e3001b; stroke-width: 2; }
.cell-text { font-size: 13px; fill: #191919; }
.blockTitle { font-size: 12px; fill: #555; font-family: 'Lato', sans-serif; font-weight: 700; }
.code-outer { fill: #1e1e2a; stroke: #444; stroke-width: 1; transition: fill 0.4s ease, stroke 0.4s ease; }
.code-outer-red { fill: #3a1515; stroke: #e3001b; }
.code-line { font-size: 12.5px; fill: #d4d4e0; }
.token { fill: #e3001b; stroke: #fff; stroke-width: 1.5; filter: drop-shadow(0 0 3px rgba(227,0,27,0.6)); }
.badge { font-size: 14px; fill: #e3001b; font-weight: 700; font-family: 'Lato', sans-serif; }

html.dark .cell { fill: #16161f; stroke: #888; }
html.dark .cell-text { fill: #eee; }
html.dark .blockTitle { fill: #aaa; }
html.dark .edge { stroke: #aaa; }
html.dark .ruler { fill: #999; }

.iconG path { fill: #191919; transition: fill 0.3s ease; }
html.dark .iconG path { fill: #eee; }
.bubbleBox { fill: #fff; stroke: #222; stroke-width: 1.3; }
.bubbleText {
  font-size: 13px; fill: #191919; font-family: 'Lato', sans-serif; font-weight: 700;
  animation: pop-in 0.35s cubic-bezier(.34,1.56,.64,1);
  transform-box: fill-box; transform-origin: center;
}
@keyframes pop-in { from { opacity: 0; transform: scale(0.6); } to { opacity: 1; transform: scale(1); } }
html.dark .bubbleBox { fill: #16161f; stroke: #999; }
html.dark .bubbleText { fill: #eee; }
</style>
