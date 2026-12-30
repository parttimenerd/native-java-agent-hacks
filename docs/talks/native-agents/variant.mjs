// Writes the public version of the deck: the stage deck (slides.md) minus the demo cue slides.
//
//   node variant.mjs [out.md] [--hash]
//
// Slides whose frontmatter has `demoCue: true` ("Run it", ...) get `hide: true`, so Slidev
// leaves them out of the build and the overview; the "▶ demo" tags on the slides that stay are
// removed. --hash switches on the hash router (deep links like /talk/#/12). Default output:
// slides.public.md, next to slides.md, so components/, public/ and style.css resolve the same way.
import { readFileSync, writeFileSync } from 'node:fs'

const args = process.argv.slice(2)
const out = args.find(a => !a.startsWith('--')) ?? 'slides.public.md'
let src = readFileSync(new URL('./slides.md', import.meta.url), 'utf8')

let cues = 0
src = src.replace(/\n---\n((?:[A-Za-z][A-Za-z0-9_]*:[^\n]*\n)+)---\n/g, (block, fm) => {
  if (!/^demoCue:\s*true\s*$/m.test(fm) || /^hide:/m.test(fm)) return block
  cues++
  return `\n---\n${fm}hide: true\n---\n`
})
const tags = (src.match(/<div class="cue-tag">▶ demo[^<]*<\/div>\n?/g) ?? []).length
src = src.replace(/\n?<div class="cue-tag">▶ demo[^<]*<\/div>\n?/g, '\n')
if (args.includes('--hash')) src = src.replace(/^---\n/, '---\nrouterMode: hash\n')

writeFileSync(new URL(`./${out}`, import.meta.url), src)
console.log(`${out}: ${cues} demo cue slides hidden, ${tags} demo tags removed`)
