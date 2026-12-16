---
theme: default
colorSchema: dark
highlighter: shiki
lineNumbers: false
transition: slide-left
title: Exploring Ideas with Native Java Agents
info: |
  Serviceability Meetup — 5-minute demo.
  JFR events for JDK logs and sanitized heap dumps, prototyped by
  monkey-patching HotSpot from a native (JVMTI) agent.
mdc: true
codeCopy: true
---

# Exploring Ideas with Native Java Agents

<div class="text-2xl mt-6 opacity-80">
JFR events for JDK logs, sanitized heap dumps —<br/>
experiments with monkey patching HotSpot
</div>

<div class="mt-12 small">
Johannes Bechberger · Serviceability Meetup · github.com/parttimenerd/native-java-agent-hacks
</div>

<!--
(~15 s)
SETUP (before the talk, from the repo root): docs/talks/serviceability-meetup/demo.sh build
- Two small experiments, both prototyped from the outside, against an unmodified JDK.
Transition: "Why from the outside? Because changing the JDK is hard."
-->

---

# Changing the JDK is hard — so are its logs

<div class="mt-8"></div>

<v-click>

**A new serviceability feature** = discussion, JEP or CSR, review, months until a release

</v-click>
<v-click>

**GC and JIT logs go to stdout or a file** — `-Xlog:gc`, `-XX:+PrintCompilation`, thread dumps

</v-click>
<v-click>

**…not into JFR** — separate files, separate timestamps, lost when nobody redirected stdout

</v-click>

<!--
(~40 s)
- Click 1: Good reasons for the process, but you need to know an idea is worth it
  before you start. You can't "just try it" in production JDKs.
- Click 2: HotSpot has two text outputs: unified logging (-Xlog) and the older tty
  stream (PrintCompilation, PrintInlining, thread dumps on SIGQUIT).
- Click 3: Both end up on stdout/stderr or in a log file. In containers stdout is
  often gone or interleaved with the app. JFR has structured GC events, but not the
  text people actually read; you can't line up "this compilation" with "this latency spike".
Transition: "So how do we try an idea without changing the JDK?"
-->

---
layout: center
class: text-center
---

<div class="big-statement">
Make the native agent intrusive
</div>

<div class="big-sub">
JVMTI agent finds private HotSpot symbols → swaps C++ vtable slots<br/>
→ new behaviour in an <b>unmodified</b> JDK, no bytecode changes
</div>

<!--
(~30 s)
- Normal JVMTI agents use the official API. Ours also look up private symbols
  (libjvm symbol table) and swap one entry in a C++ vtable: monkey patching for HotSpot.
- Load with -agentpath at startup, revert all patches at VM death.
- That gives a running prototype of a JDK feature in minutes, on JDK 25 and the latest JDK.
Transition: "And this is not a crazy idea — profilers already do it."
-->

---

# Profilers already walk HotSpot from the outside

<div class="flow mt-8">
<code>AsyncGetCallTrace</code> <span class="opacity-60">(in the JDK, crash-prone)</span> →
<b>own stack walkers</b> built on <b>VMStructs</b>
</div>

<v-click>

| profiler | how |
|---|---|
| **async-profiler** | in-process: VMStructs walker, `--cstack vm`, default since 4.2 |
| **eBPF profilers** (OpenTelemetry) | from the kernel: VMStructs from `libjvm`, Java unwinding in eBPF |

</v-click>
<v-click>

<div class="mt-6">
Same building blocks as our agents: private layouts from <code>gHotSpotVMStructs</code>, no JDK change
</div>

</v-click>

<!--
(~25 s)
- AsyncGetCallTrace: an unofficial, unsupported JDK export that profilers rely on;
  it crashed in corner cases, and fixing it means changing the JDK.
- async-profiler reimplemented it outside the JDK: it reads frame layouts, Method*,
  nmethod data via the VMStructs table (the one jhsdb uses) and walks Java frames itself.
- Productized in 4.0 (--cstack vm), default since 4.2 (Oct 2025). Bonus: shows
  the compilation level per frame, which AGCT never could.
- eBPF profilers (OpenTelemetry eBPF profiler, ex Elastic Universal Profiling) go
  further: no agent in the JVM at all. User space parses gHotSpotVMStructs from
  libjvm, an eBPF program walks interpreted + compiled Java frames from the kernel.
- Point: prototyping JDK features from the outside works, and can even replace JDK APIs.
Transition: "We go one step further and patch behaviour. First experiment: logs into JFR."
-->

---

# tty-capture: HotSpot output → JFR events

<div class="flow mt-8">
<code>tty</code> / <code>-Xlog</code> →
<b>defaultStream::write</b> <span class="opacity-60">(vtable slot swapped)</span> →
<b>JFR event</b> · gzip · WebSocket
</div>

```sh
java -agentpath:$PWD/libtty_jfr.dylib=capture_ul \
     -XX:StartFlightRecording=filename=demo.jfr \
     -XX:+PrintCompilation -Xlog:gc -cp . Checkout run

jfr print --events me.bechberger.TtyLog demo.jfr
```

<div class="mt-2 small">
PrintCompilation, PrintInlining, thread dumps, <code>-Xlog</code> — all in one recording, with level + tags
</div>

<div class="demo">

▶ **Demo 1**

```sh
docs/talks/serviceability-meetup/demo.sh tty
```

</div>

<!--
(~20 s slide, then DEMO 1, ~1:15)
- The agent swaps one vtable slot: defaultStream::write. Every line still goes to the
  console AND to a sink: gzip, a live browser view, or a JFR event.

DEMO (docs/talks/serviceability-meetup/demo.sh tty — Enter between steps):
1. java ... Checkout run | grep Checkout::   → normal console output, status lines on stderr
2. jfr print ... | grep Checkout::price     → the same lines, now as TtyLog events
3. jfr print ... | grep 'area = "gc"'       → -Xlog:gc lines with level=info, area=gc
SAY: "One recording holds JIT decisions, GC log and app events on one timeline."
FALLBACK: tty-capture/README.md, section "tty_jfr — JFR events"
Transition: "Second experiment: heap dumps are great — until they contain passwords."
-->

---

# heap-dumper-sanitizer: no secrets in heap dumps

<div class="flow mt-6">
<code>jcmd</code> / <code>jmap</code> / MXBean / OOM →
<b>DumpWriter</b> <span class="opacity-60">(hooked)</span> →
<b>zero primitive arrays</b> → file / gzip
</div>

```sh
java -agentpath:$PWD/libheap_dumper_sanitizer.dylib -cp . Checkout wait &
jcmd <pid> GC.heap_dump sanitized.hprof
grep -a 4111-1111-1111-1111 sanitized.hprof        # (not found)
```

| kept | zeroed |
|---|---|
| objects, classes, references, array lengths | `byte[]`, `char[]`, `long[]`, … → all `String` contents |

<div class="demo">

▶ **Demo 2**

```sh
docs/talks/serviceability-meetup/demo.sh heap
```

</div>

<!--
(~20 s slide, then DEMO 2, ~1:15)
- Heap dumps leave the machine: support tickets, CI artifacts, vendors.
  They contain every password, token, card number held in a String.
- Usual fix: post-process the dump; the unredacted file exists on disk in between.
- The agent hooks the dump writer and zeroes primitive array data in the buffer
  before it hits the file or the gzip compressor. jcmd, jmap, MXBean, OOM, -gz, -parallel.

DEMO (docs/talks/serviceability-meetup/demo.sh heap):
1. Checkout without agent, jcmd dump, grep → card number found
2. Checkout with agent, jcmd dump, grep → (not found)
3. verify_hprof.py → valid HPROF, 0 non-zero arrays, SANITIZED
4. ls -lh → same size: still useful for "who holds my memory" analysis
SAY: "Same dump, same objects, no secrets — never on disk unredacted."
Transition: "Sounds great. Now the honest part."
-->

---
layout: center
class: text-center
---

<div class="big-statement">
Limitations
</div>

<div class="big-sub">
HotSpot only · JDK 25 + latest · macOS aarch64 + Linux x86_64<br/>
loaded at startup · scalar fields (<code>int pin</code>) stay in the dump<br/>
a prototype, not a product
</div>

<!--
(~20 s)
- Private symbols and vtable layouts change between releases; we verify on 25 and the
  latest GA (JDK 27 already broke three agents via identical code folding).
- Sanitizer zeroes primitive arrays only; primitive instance fields remain.
- tty-capture only sees what goes through HotSpot's own output paths.
Transition: "And worse than limitations: risks."
-->

---
layout: center
class: text-center
---

<div class="big-statement warn">
Risks
</div>

<div class="big-sub">
patching private internals: a wrong offset = a crashed JVM<br/>
a silent no-op looks like success (we fail closed, but…)<br/>
never in production
</div>

<!--
(~20 s)
- We run in the JVM's own threads, sometimes inside a safepoint: no locks, no allocation.
- Worst case for the sanitizer is not a crash but a leak: if the hook misses a dump
  writer, secrets go to disk. We had exactly that bug; now it fails closed and truncates.
- That is why these should be JDK features, not agents.
Transition: "Which brings me to the question for you."
-->

---
layout: center
class: text-center
---

# Discussion

<div class="mt-6"></div>

<v-click>

Should JDK logs (tty + `-Xlog`) be **JFR events**?

</v-click>
<v-click>

Should HotSpot offer **redacted heap dumps** — and what must be redacted?

</v-click>
<v-click>

What would **you** prototype with an intrusive agent?

</v-click>

<div class="mt-10 small">
github.com/parttimenerd/native-java-agent-hacks<br/>
try it: agents in the <b>nightly</b> release · demo in <code>docs/talks/serviceability-meetup</code>
</div>

<!--
- Q1: overhead? one event per line vs. a structured event per log tag? only some tags?
- Q2: zero all primitive arrays (simple, safe) vs. selective (keep sizes / numbers useful)?
  Scalars too? Class names? Opt-in flag on jcmd, or a JVM-wide policy?
- Q3: open floor; examples from the repo: thread hiding, JIT suppression, safepoint logging.
-->
