<!--
  Real, live Compiler Explorer (godbolt.org) output embedded in a slide — the
  content itself, not a last-resort fallback (unlike Recording.vue's cast player,
  which only opens on request). Looks up its content by `id` from
  ./godbolt-fragments.js, which holds real, pre-captured `g:!(...)` session-state
  strings: copied verbatim from godbolt.org's own Share → "Embed in iframe"
  dialog (confirmed real URL shape via a live browser session:
  `https://godbolt.org/e#g:!(...)`, NOT a `/z/<id>?embed=...` link — that was
  tried first and is wrong). Never hand-encode a new fragment by guessing the
  format; always go through the real Share dialog.
  The fragment lives in a .js data file, not inlined as a template attribute —
  this slide deck has `mdc: true` (Markdown Components) enabled, and inlining the
  raw, deeply-parenthesized fragment directly as a template attribute silently
  corrupted it (markdown-it's MDC parser ate a `(`). A plain imported string
  constant sidesteps the markdown layer entirely.
  Two confirmed-real query params toggle appearance without touching the
  fragment: `?hideEditorToolbars=true` and `&theme=dark` (also captured from the
  same live dialog, not guessed).
  For a venue with no/bad wifi: the small "screenshot" button in the corner
  swaps to a static pre-captured PNG. This is a manual toggle, not automatic
  failure detection — cross-origin iframes don't reliably fire `onerror` for a
  DNS failure or a timeout, so there is no reliable signal to automate this on.
-->
<template>
  <div class="godbolt-embed">
    <div class="godbolt-tag">
      <span>GODBOLT</span>
      <a v-if="entry.permalink" :href="entry.permalink" target="_blank" rel="noopener" class="godbolt-link"
         title="Open this exact session on godbolt.org">open ↗</a>
      <button class="godbolt-toggle" @click="showFallback = !showFallback"
              :title="showFallback ? 'Show the live embed' : 'Show a static screenshot (no wifi)'">
        {{ showFallback ? '▶ live' : '📷 screenshot' }}
      </button>
    </div>
    <div class="godbolt-frame-wrap" :style="{ height: height + 'px' }">
      <iframe v-if="!showFallback" :key="isDark" class="godbolt-frame" :src="iframeSrc" :title="entry.title"
              loading="lazy"></iframe>
      <img v-else class="godbolt-frame godbolt-fallback-img" :src="fallbackUrl" :alt="entry.title" />
    </div>
  </div>
</template>

<script setup>
import { computed, ref } from 'vue'
import { isDark } from '../dark.ts'
import { GODBOLT } from './godbolt-fragments.js'

const props = defineProps({
  id: { type: String, required: true }, // key into GODBOLT (see godbolt-fragments.js)
  height: { type: Number, default: 260 },
})

const entry = computed(() => {
  const e = GODBOLT[props.id]
  if (!e) throw new Error(`GodboltEmbed: unknown id "${props.id}" — add it to godbolt-fragments.js`)
  return e
})

const base = import.meta.env.BASE_URL || '/'
const showFallback = ref(false)

const iframeSrc = computed(() => {
  const frag = isDark.value ? entry.value.dark : entry.value.light
  const theme = isDark.value ? '&theme=dark' : ''
  return `https://godbolt.org/e?hideEditorToolbars=true${theme}#${frag}`
})
const fallbackUrl = computed(() => base + entry.value.fallback.replace(/^\//, ''))
</script>

<style scoped>
.godbolt-embed { width: 100%; border: 1.5px solid #ccc; border-radius: 8px; overflow: hidden; }
.godbolt-frame-wrap { width: 100%; position: relative; }
.godbolt-frame { width: 100%; height: 100%; border: none; display: block; object-fit: contain; background: #fff; }
.godbolt-fallback-img { object-fit: cover; object-position: top; }
.godbolt-tag {
  display: flex; align-items: center; gap: 0.6rem;
  font-family: 'Lato', sans-serif; font-weight: 700; font-size: 0.72rem; letter-spacing: 0.1em;
  text-transform: uppercase; color: #e3001b;
  background: #f7f7f7; border-bottom: 1px solid #ccc; padding: 3px 8px;
}
.godbolt-link, .godbolt-toggle {
  font-family: 'Lato', sans-serif; font-weight: 400; font-size: 0.72rem; letter-spacing: 0.02em;
  text-transform: none; color: #555; text-decoration: none; background: none; border: none; cursor: pointer;
  margin-left: auto; padding: 0;
}
.godbolt-toggle { margin-left: 0.6rem; }
.godbolt-link:hover, .godbolt-toggle:hover { color: #e3001b; }

html.dark .godbolt-embed { border-color: #444; }
html.dark .godbolt-tag { background: #1a1a1a; border-bottom-color: #444; color: #ff4d5e; }
html.dark .godbolt-link, html.dark .godbolt-toggle { color: #bbb; }
</style>
