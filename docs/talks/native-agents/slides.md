---
theme: seriph
title: "6 Things You Didn't Know Native Java Agents Can Do"
info: |
  6 Things You Didn't Know Native Java Agents Can Do, 60 min. VENUE / DATE: TODO.
  Deck: light seriph style, notes under every slide with [click] script + clock.
  Fallbacks: every demo slide has a faint "▶ recording" button (bottom-right): full-screen player with chapters; → / PageDown = next chapter, space pause, Esc close.
  Re-record: demo/record-casts.sh. Stage terminal: cd demo && ./demo.sh setup, font up, prompt short.
class: text-center
highlighter: shiki
lineNumbers: false
drawings:
  persist: false
transition: none
mdc: true
fonts:
  sans: 'Lato'
  serif: 'Lobster'
  mono: 'JetBrains Mono'
  local: 'Arial Black'
  weights: '300,400,700,900'
  italic: false
layout: cover
background: '#ffffff'
---

<LightModeToggle />

<div class="statement medium" style="color:#111; font-size:2.6rem">6 Things You Didn't Know<br/>Native Java Agents Can Do</div>

<div class="mt-10" style="color:#111; font-size: 1.9rem">Johannes Bechberger</div>
<div style="color:#444; font-size: 1.3rem">mostlynerdless.de · OpenJDK Developer, SAP</div>

<img src="/sapmachine.svg" class="mascot" style="height: 9rem" />

<!--
⏱ 00:00 · (target end 00:30) · COLD OPEN. Don't talk over the title — walk to the terminal first (already open, font up, `cd demo`, `./demo.sh setup` ran before the talk; prompt short).
No "hi, I'm X, I work on Y" yet. That comes later, folded into the JVMTI history slide. The hook has to land in the first 30 seconds or the room checks out.
Say the subtitle out loud, slowly: "six tricks behind six things your JVM never consented to." Let it land, don't explain it yet — the whole talk explains both sixes: six use-cases you'll actually want, and the six patching tricks that make them possible.
CHECKPOINT: if the room is cold (early morning slot, people still filing in), add one line: "Everything you'll see tonight runs against a completely unmodified OpenJDK. No source patch, no custom build."
-->

---
layout: default
title: "Time checkpoints"
demoCue: true
---

<div class="cue-tag">presenter only</div>

# Clock and skip ladder

| Minute | Should be at | If behind: skip |
|---|---|---|
| 06 | "Three demos" | nothing yet |
| 16 | the toolbox | D2 cover |
| 25 | the interpreter | **T1, T2 vtable demo** |
| 35 | the gallery | **T6**, then **T5** |
| 40 | audience poll | **G2**, then the whole poll |
| 44 | close | gallery slides 1-3 |

<!--
This slide is for you only (demoCue: hidden from the exported/public deck). Glance at it, don't read it aloud.
Every technique demo is one slide tagged "skippable" in its corner — skipping it is one → press, the explainer slides immediately before and after still stand alone and make sense without it.
Never skip D1, D2, D3 (the headline three), T3 (thread-hider — it's the best "wait, what?" moment after the interpreter section) or T4 (instruction-hooks — it's the longest section's payoff). Those five carry the talk; everything else is bonus depth.
Rule of thumb while live: check this table roughly every 10 minutes. If you're more than 3 minutes behind the "should be at" column, cut the next skippable demo rather than rushing the explainer before it — a rushed explanation of a technique is worse than no demo of it.
-->

---
layout: center
title: "Hands up"
---

<div class="statement">Who has used a Java agent?</div>
<div class="sub">a <span class="mono">-javaagent</span> or <span class="mono">-agentpath</span> flag, even once</div>

<!--
⏱ 00:30 · 30 s (target end 01:00). REALLY ask, count hands, don't just rhetorical-pause through it.
"Keep your hand up if it was a profiler. … an APM tool. … code coverage. … a debugger." Count out loud if the room is small enough: "okay, nearly everyone."
Almost everybody has used one without knowing it: IntelliJ's and VS Code's debuggers are agents. Every single "Debug ▶" click in your IDE starts one.
Transition line: "So let's look at what you already use — before we go somewhere weirder."
-->

---
layout: default
title: "Java agents"
---

# Java agents: you've used them already

<div class="grid grid-cols-2 gap-x-12 gap-y-8 mt-10" style="font-size:2.4rem; font-weight:300">
  <div v-click><b>OpenTelemetry</b></div>
  <div v-click><b>JaCoCo</b></div>
  <div v-click><b>Mockito</b></div>
  <div v-click><b>your APM tracer</b></div>
</div>

<div v-click class="mt-12 mono" style="font-size:1.6rem">java <span style="color:#e3001b">-javaagent:agent.jar</span> -jar app.jar</div>

<!--
⏱ 01:00 · 60 s (target end 02:00)
[click ×4, one per tile, ~5 s each] OpenTelemetry instruments method entry/exit to emit spans — most commercial APM tracers do the identical thing under their own name. JaCoCo instruments every bytecode branch to count coverage. Mockito's `inline` mock maker rewrites a final class's methods so it can be mocked. All four do the exact same trick underneath: when the JVM loads a class, `ClassFileTransformer.transform()` gets the raw bytes and hands back new ones.
[click] One flag, one jar, written entirely in Java — `java.lang.instrument`, standardized, no native code at all. That's the familiar, sanctioned world of "Java agent."
Say it plainly: "Powerful. But all of this lives inside what the JVM is willing to let Java code do. Bytecode in, different bytecode out. That's the whole budget."
Transition: "There's a second kind of agent — most people have used one of these too, just never thought of it that way."
-->

---
layout: default
title: "Native agents"
---

# Native agents: same idea, written in C/C++

<div class="grid grid-cols-2 gap-10 mt-8">
<div>

<div v-click class="dbox big">-javaagent:x.jar</div>
<div v-click class="lbl mt-2">Java, bytecode, <span class="mono">java.lang.instrument</span></div>

</div>
<div>

<div v-click class="dbox big red">-agentpath:libx.so</div>
<div v-click class="lbl mt-2">C/C++, loaded into the JVM process, talks <b>JVMTI</b></div>

</div>
</div>

<div v-click class="mt-12" style="font-size:1.5rem">The most famous native agent: <b>the debugger</b></div>
<div v-click class="mono mt-2" style="font-size:1.2rem">-agentlib:jdwp=transport=dt_socket,server=y,address=5005</div>

<!--
⏱ 02:00 · 60 s (target end 03:00)
[click] -javaagent: pure Java, sandboxed inside the bytecode transform contract.
[click] what it is: Java, bytecode, java.lang.instrument — the world you just saw.
[click] -agentpath: a .so/.dylib the JVM `dlopen`s straight into its own process. Same heap, same address space, same C++ objects the JVM itself uses.
[click] what it is: C/C++, no bytecode contract at all, talks a completely different interface.
[click] The one native agent almost everyone has actually run, even non-Java people: the debugger. JDWP (Java Debug Wire Protocol) is implemented as a native agent.
[click] That exact flag is what IntelliJ, VS Code and every other IDE silently append when you click "Debug" instead of "Run."
KEY SENTENCE, say it slowly and let it sit: "Native code. Running inside the JVM's own process. Remember that one sentence — the whole rest of the talk is what that sentence makes possible."
-->

---
layout: default
title: "async-profiler"
---

<div class="statement" style="font-size:2rem">async-profiler is a native agent too.</div>
<div class="sub mono" style="font-size:0.95rem">java -agentpath:libasyncProfiler.so=start,event=cpu,file=profile.html -jar app.jar</div>

<div class="grid grid-cols-2 gap-4 mt-4" style="align-items:start">
<div>

<img src="/flamegraph-async-profiler.png" style="width:100%; max-height:280px; object-fit:contain; border:1px solid #ccc; border-radius:6px" />
<div class="lbl mt-1" style="font-size:0.9rem">a real flamegraph — CPU profile, four worker threads</div>

</div>
<div v-click>

<img src="/intellij-debugger.png" style="width:100%; max-height:280px; object-fit:contain; border:1px solid #ccc; border-radius:6px" />
<div class="lbl mt-1" style="font-size:0.9rem">sampling profilers, and your IDE's debugger: usually native agents too</div>

</div>
</div>

<!--
⏱ 03:00 · 30 s (target end 03:30)
Why native, and not java.lang.instrument? A sampling profiler fires from a signal handler — it must not allocate a Java object, must not take a lock, must not even safely call most JNI functions from that context. Only native code can walk the JVM's own stack-walking machinery from inside a signal handler. Not every Java profiler does this (some just poll via JMX or JVMTI's own thread APIs), but any true sampling profiler — one that interrupts threads asynchronously via a signal, the technique async-profiler is named for — needs native code for exactly this reason.
Left: a real async-profiler CPU flamegraph (not a mockup) — generated this session from a small multi-threaded app, showing the genuine fan-out shape: distinct call paths per worker, real JDK method names (ComparableTimSort, Integer.compare).
[click] Right: IntelliJ's own debugger, paused at a breakpoint — screenshot from JetBrains' own official documentation (jetbrains.com/help/idea), not a mockup. It is, underneath, a native agent too: the JDWP protocol it speaks to the JVM is itself backed by the JVMTI native interface.
Plant the seed for later, don't resolve it yet: "async-profiler doesn't just call JVMTI either — it reads HotSpot's own private data structures directly, the exact same table we'll use ourselves in about fifteen minutes." Hold the thought, it pays off at the vmStructs quote slide.
-->

---
layout: default
title: "JVMTI"
---

# JVMTI: the official interface for native agents

<QuoteCard attr="JVM TI Specification, JDK 25" accentColor="#e3001b">

A programming interface used by development and monitoring tools. It provides both a way to inspect the state and to control the execution of applications running in the Java virtual machine.

</QuoteCard>

<!--
⏱ 03:30 · 30 s (target end 04:00) · SOURCE: JVM TI Specification, docs.oracle.com/en/java/javase/25/docs/specs/jvmti.html, section "Introduction"
Read the bolded phrase out loud: "inspect the state AND to control the execution." Both halves matter — JVMTI is not read-only, by design.
What it actually gives you: callbacks for class load, thread start/end, GC start/end, method entry/exit, field access/modification, breakpoints, exception throw/catch, and full heap iteration — about 50 event types in total.
-->

---
layout: center
title: "History"
---

<div class="shout" style="font-size:3.6rem">2004</div>
<div class="statement medium" style="margin-top:0.6rem">one interface to replace two</div>
<div v-click class="sub" style="margin-top:1.6rem">JVMPI (profiling) + JVMDI (debugging) → <b>JVMTI</b></div>
<div v-click class="sub" style="margin-top:0.4rem">27 new functions · 84 from JVMDI · 4 from JVMPI</div>

<!--
⏱ 04:00 · 30 s (target end 04:30) · BACKGROUND · SOURCES: JDK-4914266 (bugs.java.com), openjdk.org/groups/hotspot/docs/jvmtiImpl.pdf
This is where the "who am I" goes, folded in rather than up front: "I'm Johannes, I work on OpenJDK at SAP — SapMachine is our OpenJDK build. I spend a fair amount of time in exactly this corner of the JVM."
Before 2004 there were two separate interfaces: JVMPI for profilers, JVMDI for debuggers (the one behind JDWP). JSR-163 merged them into one for J2SE 5.0. The expert group assumed one release cycle (Java 6) would be enough for tool vendors to migrate — and it was: JVMPI and JVMDI were deleted outright in Java SE 6.
Precise numbers from HotSpot's own implementation notes: JVMTI kept 84 functions migrated from JVMDI, added 4 straight from JVMPI, and introduced 27 genuinely new ones.
Line to land it: "The profiler interface and the debugger interface got merged into one. This talk is, in a sense, about what else you can do once you're standing at that same merge point."
-->

---
layout: default
title: "Hello agent"
---

# An agent is one function

<div class="code-md">

```cpp {all|1|3-4|5-7|8}
JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    jvmtiEnv* jvmti;
    vm->GetEnv((void**)&jvmti, JVMTI_VERSION_1_2);
    jvmtiEventCallbacks cb = {};  cb.VMDeath = on_death;
    jvmti->SetEventCallbacks(&cb, sizeof cb);
    jvmti->SetEventNotificationMode(
        JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);
    printf("hello from inside the JVM\n");
    return JNI_OK;
}
```

</div>

<div class="cmdline">java -agentpath:./libhello.so Main</div>

<!--
⏱ 04:30 · 60 s (target end 05:30)
[click 1] `Agent_OnLoad` — the JVM calls exactly this symbol when `-agentpath` loads your library. No registration, no manifest, nothing else required. It's `dlopen` + `dlsym`, same as any plugin system.
[click 2] `GetEnv` hands back the `jvmtiEnv*` — a struct of roughly 150 function pointers, one JVMTI call each.
[click 3] Subscribe to one event (`VMDeath`, here) so we get a clean shutdown hook.
[click 4] At this point `printf` already ran inside the JVM's own process, on its own thread. Nothing stopped it.
Callout, said while pointing at the whole block: "Every single agent in this talk — all thirty-odd of them in the repo — starts with some version of exactly these eight lines."
CHECKPOINT at 05:30: if the room feels like it needs it, a 10 s aside here: "println debugging, but the println is running inside the JVM's own guts." Otherwise skip straight on.
-->

---
layout: center
title: "They observe"
---

<div class="statement">Agents observe.</div>
<div class="sub">profile · trace · debug · cover</div>

<div v-click class="sub" style="margin-top:2rem">That is what the interfaces were designed for.</div>

<!--
⏱ 05:30 · 20 s (target end 05:50). Slow, almost deadpan.
"Agents watch. Profilers watch. Debuggers watch, then pause. Coverage tools watch every branch go by. That's the contract everyone signed up for — including the JDK team, when they designed JVMTI."
-->

---
layout: center
title: "More?"
---

<div class="shout xl">But what if<br/>we could do<br/>MORE?</div>

<!--
⏱ 05:50 · 20 s (target end 06:10) — THE pivot of the whole talk. Pause a full 3 seconds on this slide before saying anything; let the red text do the work.
"JVMTI is the front door. But remember that one sentence: the agent is native code, in the JVM's own address space. The JVM itself is a C++ program — HotSpot is about 2 million lines of it. It's made of vtables, function pointers, and metadata tables, exactly like any other C++ program. And every one of those is just a pointer sitting in memory. Pointers can be overwritten."
CHECKPOINT (06:10): you should be moving into the "three things" slide right about now. If the Q2/4/6 slides ran long, this is the only safe place left to compress — skip straight to "Act 2" and fold the three-things preview into the section-divider line instead of its own slide.
-->

---
layout: center
title: "Three things"
---

<div class="statement medium">Three things no Java API lets you do</div>

<div class="mt-10 grid grid-cols-3 gap-8" style="font-size:1.6rem">
  <div v-click><b>1</b><br/>Redact secrets from a heap dump while it is written</div>
  <div v-click><b>2</b><br/>Turn JVM logs into JFR events</div>
  <div v-click><b>3</b><br/>Switch the garbage collector off</div>
</div>

<!--
⏱ 06:10 · 20 s (target end 06:30). Three prerecorded demos, one per claim, all against a completely stock OpenJDK — no bytecode touched, no restart, no custom build.
Why prerecorded and not live, say it with a grin: "Demo gods are real, and a demo that pokes HotSpot's private internals is exactly the kind of demo that dies on stage in front of 300 people. These are recorded — but every single one of them you could run yourself, right now, from the repo, on your own laptop."
-->

---
layout: center
title: "Act 2"
---

<div class="shout" style="font-size:6rem">Three demos</div>

<!--
⏱ 06:30 · 5 s (target end 06:35). Section divider — just announce it and move, don't re-explain.
-->

---
layout: center
title: "D1 hook"
---

<div class="statement">A heap dump contains<br/>everything.</div>

<div v-click class="sub" style="margin-top:2rem">passwords · session tokens · card numbers · chat logs</div>

<!--
⏱ 06:35 · 30 s (target end 07:05) · D1 § opens
Ask it, don't just state it: "Who in this room has sent a heap dump to a vendor, a colleague, or attached one to a support ticket or bug tracker? Keep your hand up if you checked what was in it first."
Every `String`, every `byte[]`, every `char[]` content is in there, verbatim, in plain text — that's not a bug in the format, that's the entire point of a heap dump: it's a byte-for-byte snapshot of live memory.
-->

---
layout: default
title: "TeleMessage"
---

# May 2025: a heap dump took down a "secure" messenger

<div class="grid grid-cols-3 gap-8 mt-10">
  <div v-click><div class="num red">150 MB</div><div class="lbl">heap dump, no authentication</div></div>
  <div v-click><div class="num red">1 tool</div><div class="lbl"><span class="mono">strings</span></div></div>
  <div v-click><div class="num red">410 GB</div><div class="lbl">later published by DDoSecrets</div></div>
</div>

<div v-click class="cite bottom">TeleMessage · <span class="mono">/heapdump</span> · CVE-2025-48927 · on CISA's known-exploited list<span class="who">WIRED, Micah Lee</span></div>

<!--
⏱ 07:05 · 60 s (target end 08:05) · SOURCES: wired.com "How the Signal Knock-off App TeleMessage Got Hacked in 20 Minutes" (Micah Lee), micahflee.com writeups, CISA Known Exploited Vulnerabilities catalog, NVD CVE-2025-48927/CVE-2025-48928
TeleMessage (TM SGNL) was a Signal clone used by White House officials and government/enterprise customers.
[click] An attacker ran `feroxbuster` — a plain directory-enumeration tool, nothing clever — against the archive server and found an unauthenticated Spring Boot Actuator endpoint, `/management/heapdump`. Downloaded ~150 MB, no login, no exploit, no CVE needed to get in.
[click] Ran `strings` on it. That's it. Plaintext usernames, passwords, full chat logs, session tokens, encryption keys — all sitting there because someone, somewhere, held a reference to a `String` containing them.
[click] DDoSecrets later published 410 GB of dumps pulled from the same server.
[click] Customers caught up in it: DC Police, Andreessen Horowitz, JP Morgan, hundreds of government and enterprise orgs. CVE-2025-48927 landed on CISA's Known Exploited Vulnerabilities list two months later.
Line to land the whole story: "The heap dump WASN'T leaked alongside the attack surface. The heap dump WAS the attack surface. `feroxbuster` plus `strings` — that's the entire toolchain."
-->

---
layout: two-cols
title: "D1 idea"
---

# The idea: redact on the way to disk

<div class="flex flex-col items-start gap-1 mt-6" style="font-size:1rem">
  <div class="dbox big">VM_HeapDumper</div>
  <div class="lbl">↓</div>
  <div class="dbox big">DumpWriter</div>
  <div class="lbl">↓</div>
  <div v-click class="dbox big red">patched flush()</div>
  <div v-click class="lbl">↓</div>
  <div class="dbox big">dump.hprof</div>
</div>

<div v-click class="mt-4 statement" style="font-size:1.5rem">arrays zeroed.<br/>object graph intact.</div>

::right::

<div class="lbl" style="font-weight:700; margin-top:2.5rem">the zeroing, in place</div>

<div class="code-md two-col-code" style="margin-top:0.5rem">

```cpp {all|3-4|6}
// (64 KiB chunking loop elided)
void on_pa_chunk(HprofState& s,
                  uint8_t* at, size_t n) {
  if (memcmp(at, kZeroBlk, n) != 0)
    memset(at, 0, n);  // in the write buf

  g_zeroed_bytes += n;  // counted
}
```

</div>

<!--
⏱ 08:05 · 45 s (target end 08:50) · Real excerpt from heap-dumper-sanitizer.cpp's InStreamSink::on_pa_chunk (lightly trimmed), the actual callback hprof::scan() invokes on every primitive-array byte span it finds.
[click] We patch a vtable slot on HotSpot's `DumpWriter` (the class that streams the HPROF file to disk), so every chunk it writes passes through our code first, before a single byte hits the filesystem.
[click] We parse just enough of the HPROF binary format to recognise primitive-array dump records and zero their element bytes in place, in the writer's own output buffer — no copy, no second pass. That's `String` contents (backed by a `byte[]` since JDK 9's compact strings), `char[]`, raw `byte[]` secrets — gone. The object graph, class names, field *references*, scalar `int`/`long` fields: all untouched, so the dump still opens normally in MAT or any other viewer.
This isn't a party trick — it's a real, currently-open JDK feature request (JDK-8337517) asking for exactly this. JDK 27's JEP 536 does the equivalent for JFR recordings. Our agent is the prototype of that idea, built from the outside, against JDKs that don't have the official version yet.
Say it: "Works with `jcmd`, the diagnostic MXBean, gzip-compressed dumps, parallel multi-threaded dumps — anywhere HotSpot writes HPROF, this is in the path."
-->

---
layout: default
title: "D1 demo"
---

<div class="cue-tag">▶ demo</div>

<DemoCard id="D1" title="Dump a shop full of secrets">

```bash
./demo.sh d01-heap-redact
```

</DemoCard>

<ol class="cue-steps" style="top: 360px">
  <li><span class="mono">jcmd GC.heap_dump</span> of a shop full of secrets</li>
  <li><span class="mono">strings | grep 4111</span> finds the card number</li>
  <li>again with the agent: nothing</li>
</ol>

<Recording src="casts/d01-heap-redact.cast" />

<!--
⏱ 08:50 · D1 · ~45 s recorded (target end 09:35). Terminal: `./demo.sh d01-heap-redact` (also usable live — the dump is ~4 MB, everything is sub-second).
The app is SecretShop (30 lines): three customers, each with a card number `String`, a password `char[]`, an API key `byte[]`, built at run time so they're not compile-time constants.
Narrate as it plays: "No agent. `jcmd GC.heap_dump`. `strings | grep` for the card prefix — three hits: alice's, bob's, carol's card numbers, plus their passwords and API keys. Now, same app, same jcmd command, one extra flag: `-agentpath:libheap_dumper_sanitizer`. Same grep. Zero hits." The verifier script confirms the dump is still structurally valid — same record count, `redact marker: True` — it didn't just corrupt the file.
FALLBACK: ▶ recording, bottom right, if the live run hiccups.
-->

---
layout: default
title: "D1 cover"
demoCue: true
---

<div class="cue-tag">▶ demo</div>

# Run it

<div class="hero sm">

```bash
java -agentpath:libheap_dumper_sanitizer.dylib -jar shop.jar
jcmd <pid> GC.heap_dump /tmp/shop.hprof
```

</div>

<!--
⏱ 08:55 · cue slide, hidden in the public deck. Switch to the terminal now.
-->

---
layout: center
title: "D1 so what"
---

<div class="statement">Same JVM. Same <span class="mono">jcmd</span>.<br/>No secrets on disk.</div>

<div class="sub" style="margin-top:1.5rem">no restart · no code change · no bytecode touched</div>

<!--
⏱ 09:35 · 20 s (target end 09:55)
The "so what", say it explicitly, don't assume they connected it: "What you just saw: a completely unmodified OpenJDK wrote a heap dump with every secret zeroed, because exactly one function pointer in its dump writer pointed at our code instead of HotSpot's. Nobody recompiled anything."
Transition: "Demo 2 is about the JVM's *other* leaky surface: everything it already prints, that you're throwing away."
-->

---
layout: center
title: "D2 hook"
---

<div class="statement medium">The JVM prints a lot of useful things.<br/>Into the void.</div>

<div class="mt-8 mono" style="font-size:1.25rem; text-align:left; display:inline-block">
[0.412s][info][gc] GC(3) Pause Young 24M-&gt;6M<br/>
  412  91  3  java.util.HashMap::put (…)<br/>
Safepoint "G1CollectForAllocation", Time since last: …
</div>

<!--
⏱ 09:55 · 30 s (target end 10:25) · D2 § opens
`-Xlog:gc`, `-XX:+PrintCompilation`, every safepoint log line — all of it is just text on stdout or a log file. To get any of it into an observability stack, someone writes a log-scraper and a regex, and it rots the moment the message format changes.
Name what you actually want instead: "Structured events. In JFR, sitting right next to every other event the JVM already emits — GC pauses, allocation profiles, thread starts — timestamped, typed, queryable with `jfr print` or any JFR tool, no regex required."
-->

---
layout: two-cols
title: "D2 idea"
---

# One write path for all JVM output

<div class="flex flex-col items-start gap-1 mt-6" style="font-size:1rem">
  <div class="dbox big">JVM log</div>
  <div class="lbl">↓</div>
  <div class="dbox big">tty</div>
  <div class="lbl">↓</div>
  <div v-click class="dbox big red">our slot</div>
  <div v-click class="lbl">↓</div>
  <div v-click class="dbox big">JFR event</div>
</div>

<div v-click class="mt-4 statement" style="font-size:1.5rem">structured events,<br/>not strings to parse</div>

::right::

<div class="lbl" style="font-weight:700; margin-top:2.5rem">the hook, the hot path</div>

<div class="code-md two-col-code" style="margin-top:0.5rem">

```cpp {all|4-5|6}
void hooked_write(
    void* self, const char* str, size_t len)
{
  LogEntry e{};
  parse_xlog(str, len, e);  // splits
  push_entry(e);  // memcpy, no JNI

  g_orig_write(self, str, len);  // same
}
```

</div>

<!--
⏱ 10:25 · 40 s (target end 11:05) · Real excerpt from structured-jvm-log-bridge.cpp's hooked_write (lightly trimmed: error paths and counters elided).
Two separate HotSpot output paths funnel through here: the unified-logging framework's `LogStdoutOutput`/`LogStderrOutput` classes (that's `-Xlog`), and the older global `tty` stream the template interpreter and C1/C2 still use for `-XX:+PrintCompilation`-style output.
[click] We patch the `write()` vtable slot on those output objects, so our hook sees every line before it reaches the console.
[click] `parse_xlog` splits the line's own `[time][level][area] message` decoration (unified logging always writes it in that shape) — a tiny bracket-splitter, not a regex. `push_entry` is a plain struct copy into a ring buffer under a lock, no heap traffic.
Careful point, say it out loud, it's the one engineering detail worth landing: "Log calls can happen on a JIT compiler thread, deep inside code-generation locks. You cannot call back into JNI from there — it can deadlock the compiler. So the hook just copies the parsed fields into a pre-allocated ring buffer; a separate drain thread does the actual JNI call and emits the `me.bechberger.TtyLog` event. That's repo rule 8: hot paths touch nothing but atomics and pre-allocated memory." Then: `g_orig_write` still runs — the console output is completely unchanged, we're only ever adding a side channel.
-->

---
layout: default
title: "D2 demo"
---

<div class="cue-tag">▶ demo</div>

<DemoCard id="D2" title="JDK logs become JFR events">

```bash
./demo.sh d02-logs-to-jfr
```

</DemoCard>

<ol class="cue-steps" style="top: 360px">
  <li>JIT and GC logging on, JFR recording running</li>
  <li><span class="mono">jfr print --events me.bechberger.TtyLog</span></li>
  <li>filter: only <span class="mono">gc</span>, only warnings</li>
</ol>

<Recording src="casts/d02-logs-to-jfr.cast" />

<!--
⏱ 11:05 · D2 · ~45 s recorded (target end 11:50). Terminal: `./demo.sh d02-logs-to-jfr`. App is `TtyDemo`: two `System.gc()` calls plus a hot loop that gets JIT-compiled, runtime about 1 s.
Narrate: "Plain JVM, `-Xlog:gc` and `-XX:+PrintCompilation` — noisy console, this is the baseline. Same app, agent attached, console goes quiet — `System.out` bypasses the hook entirely by design, only `System.out` lines are left. Now `jfr summary` on the recording: ~1,700 `me.bechberger.TtyLog` events. `jfr print` and filter: GC pause lines with real numbers — `GC(0) Pause Young ... 9M->2M(24M) 1.374ms` — and JIT compile lines for `TtyDemo::hotMethod`, structured, typed, timestamped."
One honest detail if asked: the earliest log lines are deliberately held back by the agent until JFR actually starts recording (`-XX:StartFlightRecording` only takes effect after `VMInit`), otherwise they'd be silently dropped by JFR itself — we found and fixed exactly this bug while rehearsing the demo.
FALLBACK: ▶ recording.
-->

---
layout: default
title: "D2 cover"
demoCue: true
---

<div class="cue-tag">▶ demo</div>

# Run it

<div class="hero">

```bash
java -agentpath:libtty_jfr.dylib=capture_ul \
     -XX:StartFlightRecording=filename=demo.jfr \
     -XX:+PrintCompilation -Xlog:gc Checkout
```

</div>

<!--
⏱ 11:50 · cue slide. Switch to the terminal now.
-->

---
layout: center
title: "D2 so what"
---

<div class="statement">Logs are events now.<br/>Zero config changes.</div>

<!--
⏱ 12:00 · 15 s (target end 12:15)
"HotSpot only has one place it writes all of this. We just stand in that one place."
Transition, grin while saying it: "Demo 3 is the one I show people first, because it's the one that makes them laugh. The GC. Off. On purpose."
-->

---
layout: center
title: "D3 hook"
---

<div class="statement">What happens if the JVM<br/>never garbage collects?</div>

<div v-click class="sub" style="margin-top:2rem">benchmarking, OOM testing, GC-free windows</div>

<!--
⏱ 12:15 · 20 s (target end 12:35) · D3 § opens
"`-XX:+UseEpsilonGC` already exists in OpenJDK — a real, no-op collector that never frees memory. But it's a startup flag. You can't switch it on in a JVM that's already running. And critically, you can't switch it back off."
Why you'd want that anyway, two real use cases: measure exactly how much your code allocates with zero GC noise in the way, or deliberately exhaust the heap to test your OOM-handling code path — without reaching for `kill -9`.
-->

---
layout: default
title: "D3 api"
---

# Two static methods

<div class="code-md">

```java {all|2|4|6}
void main() {
    GcToggle.disable();      // every G1 pause: gone
    allocateLikeCrazy();
    GcToggle.enable();       // normal again
    System.gc();             // collected
}
```

</div>

<!--
⏱ 12:35 · 30 s (target end 13:05)
[click] `disable()` — every G1 pause-triggering VM operation (young collection, full collection, concurrent-mark start, remark, cleanup — six operations total) becomes a no-op that returns immediately.
[click] allocate as much as you like; the heap just... grows.
[click] `enable()` restores the original function pointers; the very next collection trigger runs exactly as if nothing happened.
Say the safety net explicitly, it's what makes this responsible rather than reckless: "If the heap genuinely runs out while GC is 'disabled', the agent doesn't let you crash the JVM for no reason — the allocation falls through to the real collector anyway. Suppression never replaces out-of-memory handling; it only skips GC *while there's still room*."
-->

---
layout: default
title: "D3 demo"
---

<div class="cue-tag">▶ demo</div>

<DemoCard id="D3" title="GC off. Watch the heap.">

```bash
./demo.sh d03-gc-toggle
```

</DemoCard>

<ol class="cue-steps" style="top: 360px">
  <li>allocation loop prints heap and GC count</li>
  <li><span class="mono">disable()</span>: GC count freezes, heap climbs</li>
  <li><span class="mono">enable()</span>: a collection, heap falls back</li>
</ol>

<Recording src="casts/d03-gc-toggle.cast" />

<!--
⏱ 13:05 · D3 · ~30 s recorded (target end 13:35). `-Xmx2g -Xms2g -Xmn40m` (fixed heap so G1 never expands instead of collecting; small young gen so the "on" phase collects often and visibly).
Narrate the three phases as they scroll: "GC on — a clean sawtooth, used memory climbing then dropping every collection, GC count ticking up. `disable()` — now watch the GC counter: it's frozen at 3, dead flat, while used memory marches straight up past 200 MB with no sawtooth at all. I even call `System.gc()` explicitly in there — swallowed, zero collections run, one request recorded as suppressed. `enable()` — next trigger, one real collection, heap drops straight back down, sawtooth resumes exactly as before."
FALLBACK: ▶ recording.
-->

---
layout: default
title: "D3 cover"
demoCue: true
---

<div class="cue-tag">▶ demo</div>

# Run it

<div class="hero sm">

```bash
java -agentpath:libgc_toggle.dylib -XX:+UseG1GC GcToggleDemo
```

</div>

<!--
⏱ 13:35 · cue slide. Switch to the terminal now.
-->

---
layout: default
title: "Watermark"
---

# Never poll the heap again

<div class="code-md">

```java {all|1|3}
HeapWatermark.onHeapAbove(0.80)
    .cooldown(60)
    .run(() -> cache.clear());
```

</div>

<div v-click class="statement medium" style="margin-top:2rem">the GC tells <b>us</b>.</div>

<!--
⏱ 13:40 · 30 s (target end 14:10) · bonus abstract use case, no demo, slides only — experiments/heap-watermark-hooks
Standard alternative today: poll `MemoryMXBean` on a timer. That means either polling so rarely you miss the window, or polling so often you burn CPU and add latency for nothing.
How this one works instead: a `VMThread` hook on `VM_GC_Operation::doit_epilogue` — fires across G1, Serial, Parallel, ZGC and Shenandoah alike — publishes a snapshot into a pre-allocated mailbox the moment every GC finishes; a dedicated worker thread drains the mailbox and calls your registered Java callback. No polling loop exists anywhere.
One precision detail worth saying: the threshold is a fraction of the *committed* heap right after that GC, not of `-Xmx` — `.doFullGcFirst()` optionally confirms with a real full collection first (G1 only) before firing, to rule out a false alarm from a partial collection.
-->

---
layout: center
title: "Disclaimer"
---

<div class="shout" style="font-size:3.4rem">Of course this is a hack.<br/>Do not run it in production.</div>

<div v-click class="sub" style="margin-top:2.5rem">memory safety · ABI stability · C++ semantics · the JVM's own assumptions: all ignored</div>

<div v-click class="sub" style="margin-top:1rem; color:#e3001b; font-weight:700">But look what that makes possible.</div>

<!--
⏱ 14:10 · 40 s (target end 14:50). Say it with a completely straight face; this is the one slide in the whole talk you don't play for laughs.
"A JDK point release can rename a class, reorder a vtable, or merge two functions into one address — and these agents become silent no-ops at best, crash the JVM at worst. This is research code, not a dependency to add to your build. Verified on JDK 25 and the latest GA release, macOS aarch64 and Linux x86_64 — nowhere else, and that's a promise about what's tested, not what's impossible."
Pivot, with energy back: "But that's not really what this talk is about. What this talk is about is: how do they actually work? Because once you see it, every single one of these agents turns out to be a variation on exactly one move — overwriting one pointer. Let's open the toolbox."
-->

---
layout: center
title: "Act 3"
---

<div class="shout" style="font-size:6rem">The toolbox</div>

<!--
⏱ 14:50 · 5 s (target end 14:55). Section divider.
-->

---
layout: default
title: "Toolbox overview"
---

# Everything is a pointer

| Trick | What gets overwritten | Demo |
|---|---|---|
| **Find** private things | nothing: we read symbols and struct tables | `vmstructs-probe` |
| **Shared vtable** patch | one slot, all objects | `vtable-shared-patch` |
| **Instance vtable** patch | one object's vptr | `thread-hider` |
| **Template interpreter** | one bytecode's dispatch entry | `instruction-hooks` |
| **`Method*`** surgery | one Java method's entry point | `math-live` |
| **Inline trampoline** | the first bytes of a C++ function | `metaspace watcher` |

<!--
⏱ 14:55 · 30 s (target end 15:25). One table, no clicks needed — point at each row with a hand or laser as you name it, don't read every cell aloud.
"Six tricks. Easiest first, hardest — the template interpreter — right in the middle where you'll need the most patience, easiest again after. Each one gets: a picture, five to ten lines of real code from the actual repo, and a live demo of a *different* agent than the three you already saw, so nothing repeats."
This slide is the map for the next ~20 minutes — if you get lost later, this is the slide to glance back at mentally.
-->

---
layout: center
title: "Find 1"
---

<div class="statement">First problem:<br/>finding things.</div>
<div class="sub">libjvm does not export what we need.</div>

<!--
⏱ 15:25 · 15 s (target end 15:40) · Trick 1 opens
"JNI gives you the surface Java is willing to expose. We want C++ internals that have never been part of any API: `Universe::_collectedHeap`, `Method::_i2i_entry`, whole vtables. None of them are exported symbols. First problem, before any patching: finding them at all."
-->

---
layout: default
title: "find_symbol"
clicks: 4
---

# 1 · Read the symbol table yourself

<SymbolHunt :width="600" :height="300" />

<div class="code-md two-col-code" style="margin-top:0.3rem">

```cpp
HP_MANGLE(collected_heap, "__ZN8Universe14_collectedHeapE");
void* field = hp::find_symbol("libjvm", collected_heap);
void* heap  = *(void**)field;  // the live G1CollectedHeap
```

</div>

<!--
⏱ 15:40 · 50 s (target end 16:30). Real counts, measured on this talk's own build (SapMachine 26, aarch64): `nm libjvm.dylib | wc -l` = 71,821; `nm -gU libjvm.dylib | wc -l` = 237 exported. `Universe::_collectedHeap` is classified `s` (local) by `nm` — truly not exported, not a trick of the slide.
[click 1] The search beam sweeps the full symbol table; the left column (what `dlsym` can see) stays flat at 237.
[click 2] `dlsym("Universe::_collectedHeapE")` → NULL. Every time, on every build. That's not a bug to work around — it's the actual rule: `dlsym` only ever sees the 237.
[click 3] The real mangled name, decoded piece by piece: `_ZN` (nested name begins), `8Universe` (8-char identifier "Universe"), `14_collectedHeap` (14-char identifier), `E` (end). Folds to `Universe::_collectedHeap`. Say the bridge: "Java has the same idea — a method descriptor like `(II)I` is Java's own compact encoding of a signature. C++ name mangling is the identical move, just encoding a scope instead of a parameter list."
[click 4] `hp::find_symbol` returns the address of that local symbol directly — a linear scan of the Mach-O/ELF symbol table, not `dlsym`. Dereference it once and you have the live `G1CollectedHeap*`. async-profiler solves this exact problem the exact same way, because there is no other way.
Gotcha worth a laugh if there's time: `find_symbol` strips exactly one leading underscore from the query, so `"__Z…"` and `"_Z…"` are two genuinely different probes on some platforms. Never "clean up" a working literal by removing what looks like a redundant underscore.
-->

---
layout: default
title: "SA quote"
---

<QuoteCard attr="The HotSpot Serviceability Agent, USENIX JVM '01" accentColor="#e3001b">

The SA does not actually use hard-coded offsets.

</QuoteCard>

<div class="sub" style="margin-top:-1rem">neither do we. Neither does async-profiler.</div>

<!--
⏱ 16:25 · 25 s (target end 16:50) · BACKGROUND · SOURCE: vmStructs.hpp (openjdk.org), async-profiler README v3.0
Full context for the quote: this is how `jhsdb` — the HotSpot Serviceability Agent — reads a crashed or paused JVM's internals from the *outside*, as a separate process, without any of HotSpot's own code running.
async-profiler walks this exact same table for exactly the same reason we're about to. Its own README has a line worth quoting for the laugh: "JVM shared library does not export `gHotSpotVMStructs*` symbols — apparently this is not a HotSpot JVM." That's async-profiler's own error message when the table isn't there.
Other production Java profilers document the identical technique under the name "vmstructs walking, pioneered by async-profiler" — this isn't a one-off hack, it's a recognised, named technique with multiple independent production implementations.
-->

---
layout: default
title: "vmStructs"
---

# 2 · And offsets? Ask the JVM.

<div class="grid grid-cols-3 gap-4 mt-6" style="font-family:'JetBrains Mono',monospace; font-size:1.1rem">
  <div class="lbl" style="font-weight:700">type</div><div class="lbl" style="font-weight:700">field</div><div class="lbl" style="font-weight:700">offset</div>
  <div>Method</div><div>_i2i_entry</div><div v-click class="red" style="color:#e3001b">+ 0x38</div>
  <div>Method</div><div>_from_interpreted_entry</div><div v-click class="red" style="color:#e3001b">+ 0x50</div>
  <div>Thread</div><div>_osthread</div><div v-click class="red" style="color:#e3001b">+ …</div>
</div>

<div v-click class="sub" style="margin-top:2.5rem"><span class="mono">gHotSpotVMStructs</span></div>

<!--
⏱ 16:50 · 45 s (target end 17:35)
The offsets on the slide are the real, verified numbers from this talk's own build (SapMachine 26, aarch64 macOS): `Method::_i2i_entry` at +0x38 (that's decimal 56 — matches the agent's own printed output), `Method::_from_interpreted_entry` at +0x50 (80). These two fields are exactly what `math-live` patches later.
HotSpot ships `gHotSpotVMStructs` — a self-describing table of its own internal structs, built in specifically for the Serviceability Agent to consume. Type name, field name, byte offset, one entry per field. We scan it at load time, the same way jhsdb and async-profiler do.
This is repo rule 5, said plainly: hard-coded byte offsets are forbidden, full stop. A new JDK release just changes the table's contents — our code reads it fresh every time it loads, so it never goes stale.
-->

---
layout: default
title: "T1 demo"
---

<div class="cue-tag">▶ demo · skippable</div>

<DemoCard id="T1" title="Ask the JVM about its own structs">

```bash
./demo.sh t1-vmstructs
```

</DemoCard>

<Recording src="casts/t1-vmstructs.cast" />

<!--
⏱ 17:35 · T1 · skippable · ~25 s recorded (target end 18:00). `java -agentpath:libvmstructs_probe.dylib=quiet,Method::_i2i_entry,Method::_from_interpreted_entry -version` — the exact two offsets from the previous slide, printed live.
"Zero bytecode touched, zero source patch — this agent just reads the table and prints what it found. Run it again on JDK 24 instead and you'd get different numbers; the agent doesn't care, it never assumed a number in the first place."
FALLBACK: ▶ recording.
-->

---
layout: default
title: "Aside: pahole"
---

# Aside: a tool that does this generically

<div class="code-md" style="margin-top:0.5rem">

```c
struct Method_like {
	void*  _i2i_entry;                /*     0     8 */
	void*  _from_interpreted_entry;   /*     8     8 */
	int    _access_flags;             /*    16     4 */
	/* XXX 4 bytes hole, try to pack */
	void*  _code;                     /*    24     8 */

	/* size: 32, cachelines: 1, members: 4 */
	/* sum members: 28, holes: 1, sum holes: 4 */
};
```

</div>

<div class="sub" style="margin-top:0.6rem; color:#e3001b; font-weight:700">Illustrative — pahole's real output format, not run here.</div>

<!--
⏱ 18:00 · 25 s (target end 18:25) · ASIDE, not in the original talk draft — a 20-30 second detour, don't let it eat into T1's momentum.
`pahole` (the `dwarves` package) reads DWARF debug info and prints exactly this: every field's byte offset and size, padding holes flagged inline, a trailing size/cacheline/hole summary — for ANY struct, not just vtables. It's the generic version of what `gHotSpotVMStructs` does for HotSpot specifically: one reads a self-describing table the JVM ships on purpose, the other reads DWARF info any DWARF-enabled binary ships.
Say the honesty line out loud, don't skip it: "I could not run this live — `pahole` needs DWARF debug info and isn't packaged for this machine. The code block is pahole's own documented output format, applied by hand to a struct shaped like the one from the last slide, not a real dump of HotSpot's actual Method struct." The struct on screen is illustrative, built to echo the `_i2i_entry`/`_from_interpreted_entry` offsets already shown — it is not what pahole would print for the real, much larger `Method` class.
`-R`/`--reorganize` is pahole's other party trick: suggests a field reordering that eliminates the padding holes, printing "saved N bytes!" — mention it exists, skip the example, this aside is already running long enough.
Transition: "Two ways to ask a binary about its own shape: HotSpot's own vmStructs table, or a generic DWARF reader like pahole. Either way — never hard-code the offset."
-->

---
layout: center
title: "Why vtables exist"
clicks: 1
---

# A puzzle Java already solved for you

<div class="code-md">

```cpp
Animal* a = new Dog();
a->speak();   // which speak() runs: Animal's, Dog's, some Poodle's?
```

</div>

<div v-click class="statement medium" style="margin-top:2rem">The COMPILER can't know.<br/>It depends on what <span class="mono">a</span> points to <b>at runtime</b>.</div>

<!--
⏱ 18:00 · 30 s (target end 18:30) · Trick 2 prerequisite — zero red, zero hooks here, this is the NORMAL mechanism
"In Java, @Override and dynamic dispatch feel automatic — the JVM just handles it. But ask the question underneath: this is compiled C++. The compiler emits one instruction stream, once, ahead of time. At the call site `a->speak()`, the compiler genuinely does not know — cannot know — whether `a` points at an `Animal`, a `Dog`, or some third subclass someone writes next year."
[click] "Java's JVM has its own runtime answer, resolved by the interpreter or the JIT. C++ has no such runtime standing by. The answer has to be baked into the object itself, at compile time. That's the whole reason a vtable exists."
-->

---
layout: default
title: "How a vtable works"
clicks: 2
---

# One shared table. Every instance points at it.

<PtrGraph :width="860" :height="260"
  :blocks="[
    {id:'fido', kind:'data', x:40, y:70, title:'fido', cells:[{label:'vptr'}], always:false},
    {id:'rex', kind:'data', x:40, y:160, title:'rex', cells:[{label:'vptr'}], always:false},
    {id:'vt', kind:'data', x:300, y:115, title:'Dog vtable — ONE copy, shared', cells:[{label:'speak', offset:'[0]'},{label:'~Dog', offset:'[1]'}], always:false},
    {id:'code', kind:'code', x:560, y:100, title:'Dog::speak', lines:['printf(&quot;Woof!&quot;)'], always:false},
  ]"
  :edges="[
    {id:'a', from:'fido.0', to:'vt'},
    {id:'b', from:'rex.0', to:'vt'},
    {id:'c', from:'vt.0', to:'code'},
  ]"
  :steps="[
    {show:['fido','vt','code']},
    {show:['rex']},
  ]"
/>

<!--
⏱ 18:30 · 40 s (target end 19:10)
[click 1] "Every object of a class with virtual methods gets one hidden extra field, first in memory, the compiler inserts it — the vptr. It points at the class's vtable: one array of function pointers, one slot per virtual method, built once at compile time. fido's vptr points at the Dog vtable; slot 0 — speak() — points at the one compiled Dog::speak."
[click 2] "rex — a completely separate object — gets the SAME vptr value. Not a copy of the table. The literal same table. This is the single most important picture in the next twenty minutes: two objects, one shared table. Hold onto it — watch what happens when we write to that one shared slot instead of just reading it."
-->

---
layout: default
title: "A normal call, once"
clicks: 2
---

# `fido->speak()` — completely ordinary

<PtrGraph :width="860" :height="260"
  :blocks="[
    {id:'fido', kind:'data', x:40, y:70, title:'fido', cells:[{label:'vptr'}]},
    {id:'rex', kind:'data', x:40, y:160, title:'rex', cells:[{label:'vptr'}]},
    {id:'vt', kind:'data', x:300, y:115, title:'Dog vtable', cells:[{label:'speak', offset:'[0]'},{label:'~Dog', offset:'[1]'}]},
    {id:'code', kind:'code', x:560, y:100, title:'Dog::speak', lines:['printf(&quot;Woof!&quot;)']},
  ]"
  :edges="[
    {id:'a', from:'fido.0', to:'vt'},
    {id:'b', from:'rex.0', to:'vt'},
    {id:'c', from:'vt.0', to:'code'},
  ]"
  :steps="[
    {show:['fido','rex','vt','code']},
    {call:['fido.0','vt','vt.0','code']},
  ]"
/>

<div v-click="2" class="sub" style="margin-top:0.5rem">load the vptr → load the slot → jump. Nothing we haven't seen.</div>

<!--
⏱ 19:10 · 25 s (target end 19:35)
[click] Fire the call: watch the token leave fido, read the vptr, land on slot 0, jump into Dog::speak. Narrate it as it travels: "load, load, jump — that's a virtual call. Every single one, every time, in every C++ program with inheritance."
"That pointer at slot 0 normally only gets READ. Every call just follows it. What if, instead, we WRITE it?"
-->

---
layout: default
title: "Phrack"
---

<QuoteCard attr="rix, Phrack #56, 2000: the first public vtable attack" accentColor="#e3001b">

To construct our own VTABLE, whose addresses will point to the code that we want to run. To overflow the content of the VPTR so that it points on our VTABLE.

</QuoteCard>

<div class="sub" style="margin-top:-1rem">The vtable trick is 25 years old. It started as an exploit.</div>

<!--
⏱ 18:00 · 30 s (target end 18:30) · BACKGROUND · Trick 2 opens · SOURCE: Phrack #56, article 8, "Smashing C++ VPTRs" by rix, May 2000 (phrack.org/issues/56/8)
This is a 25-year-old technique, and its origin is a buffer-overflow exploit, not a debugging tool. In Phrack #56, rix shows exactly this mechanic — build a fake vtable, overwrite the vptr to point at it — as a way to hijack control flow in a vulnerable C++ program.
Say it with a wink: "We're doing the identical mechanical operation this paper describes. The difference is we're the owner of the process doing it to our own JVM on purpose, not an attacker doing it to someone else's program by accident."
Later hardening research took the opposite side of this: VTint (NDSS 2015) states flatly "no vtables are ever modified during runtime in legitimate programs" — their whole defense is built on that assumption. We are, by that definition, not a legitimate program. Game studios have used the identical hook for decades too, to intercept DirectX/Vulkan calls for overlays and mods — same trick, different industry.
-->

---
layout: default
title: "Shared vtable quote"
---

# 3 · The vtable: read-only table, writable pointer

<QuoteCard attr="VTrust: Regaining Trust on Virtual Calls, NDSS 2016" accentColor="#e3001b">

These VTables are read-only, but pointers to them are not.

</QuoteCard>

<!--
⏱ 18:30 · 25 s (target end 18:55) · SOURCE: VTrust: Regaining Trust on Virtual Calls, NDSS 2016
Say the title of this slide and the quote together, they're the same sentence restated twice on purpose: a vtable sits in read-only memory, true. But the *pointer to it* — the vptr, inside every C++ object — lives in ordinary writable heap memory.
"Security researchers have been pointing this exact gap out for over a decade now: the hardening schemes protect the table. Almost none of them protect the pointer to the table. That's the gap every agent in this toolbox section walks straight through."
-->

---
layout: default
title: "Vtable diagram"
clicks: 7
---

# One write. Every cat.

<PtrGraph :width="900" :height="340"
  :blocks="[
    {id:'tom', kind:'data', x:170, y:30, title:'tom (Cat)', cells:[{label:'vptr'}], icon:'cat'},
    {id:'felix', kind:'data', x:170, y:105, title:'felix (Cat)', cells:[{label:'vptr'}], icon:'cat'},
    {id:'late', kind:'data', x:170, y:180, title:'late (Cat, made after patch)', cells:[{label:'vptr'}], icon:'cat', always:false},
    {id:'fido', kind:'data', x:170, y:275, title:'fido (Dog)', cells:[{label:'vptr'}], icon:'dog'},
    {id:'catvt', kind:'data', x:380, y:100, title:'Cat vtable — shared', cells:[{label:'speak', offset:'[0]'},{label:'~Cat', offset:'[1]'}]},
    {id:'dogvt', kind:'data', x:380, y:265, title:'Dog vtable', cells:[{label:'speak', offset:'[0]'},{label:'~Dog', offset:'[1]'}]},
    {id:'catsp', kind:'code', x:650, y:60, title:'Cat::speak', lines:['printf(&quot;Meow!&quot;)']},
    {id:'dogsp', kind:'code', x:650, y:230, title:'Dog::speak', lines:['printf(&quot;Woof!&quot;)']},
  ]"
  :edges="[
    {id:'a', from:'tom.0', to:'catvt'},
    {id:'b', from:'felix.0', to:'catvt'},
    {id:'l', from:'late.0', to:'catvt'},
    {id:'c', from:'fido.0', to:'dogvt'},
    {id:'d', from:'catvt.0', to:'catsp'},
    {id:'e', from:'dogvt.0', to:'dogsp'},
  ]"
  :steps="[
    {call:['tom.0','catvt','catvt.0','catsp'], speak:{block:'tom', text:'Meow!'}},
    {call:['fido.0','dogvt','dogvt.0','dogsp'], speak:{block:'fido', text:'Woof!'}},
    {retarget:{edge:'d', to:'dogsp'}},
    {call:['tom.0','catvt','catvt.0','dogsp'], speak:{block:'tom', text:'Woof!', icon:'dog'}, callCount:'cat barked 1 time(s)'},
    {call:['felix.0','catvt','catvt.0','dogsp'], speak:{block:'felix', text:'Woof!', icon:'dog'}, callCount:'cat barked 2 time(s)'},
    {show:['late'], call:['late.0','catvt','catvt.0','dogsp'], speak:{block:'late', text:'Woof!', icon:'dog'}, callCount:'cat barked 3 time(s)'},
    {retarget:{edge:'d', to:'catsp', revert:true}, call:['tom.0','catvt','catvt.0','catsp'], speak:{block:'tom', text:'Meow!'}, callCount:'reverted'},
  ]"
/>

<div v-click="3" class="statement medium" style="margin-top:0.5rem">one write. every cat.</div>

<!--
⏱ 18:55 · 60 s (target end 19:55). Real names, real mechanism — the exact Cat/Dog classes from techniques/vtable-shared-patch/demo.cpp, this IS what the T2 recording runs.
[click 1] tom meows, normally — through the shared Cat vtable, slot 0, into Cat::speak. Nothing patched yet.
[click 2] fido barks, normally too — through a COMPLETELY SEPARATE Dog vtable. Two different tables, never confused.
[click 3] The one write: slot 0 of the Cat vtable retargets from Cat::speak to Dog::speak — the edge goes red, because this is the thing that just got overwritten. "One write. Every cat." Ask the room: "Meow, or Woof?" before you click again.
[click 4] tom speaks again — through the SAME call site as click 1 — and barks. `cat barked 1 time(s)`.
[click 5] felix, who was never touched directly, ALSO barks. Same shared table, same effect.
[click 6] A cat born AFTER the patch, `late`, is created and immediately barks too — proof the table, not the object, decides.
[click 7] Revert: the edge goes back to Cat::speak (no longer red — this uses the retarget's `revert` flag, which clears the overwritten-highlight too), and tom meows again.
Tie it back explicitly: "Demo 1 and demo 3, which you already saw, are exactly this move: HotSpot's dump writer vtable, and six G1 VM-operation vtables. One write, every instance, forever — until you revert it. fido's row never moved, on purpose: Dog's own vtable is never touched by any of this."
-->

---
layout: two-cols
title: "Vtable code"
clicks: 3
---

# Patch a slot, call through, revert

<div class="code-md two-col-code">

```cpp {all|1-4|6-7|9}
static void hook_doit(void* op) {
    if (!gc_disabled())
        g_orig(op);   // call through
    // else: drop it (D3's gc-toggle)
}

auto& p = g_ctx.patch_vtable(
    HP_SLOT(VM_G1CollectFull, doit),
    hook_doit);
g_orig = p.orig;  // kept for revert

// p.revert() on VMDeath —
// no slot number stored, ever
```

</div>

::right::

<PtrGraph :width="420" :height="320"
  :blocks="[
    {id:'op', kind:'data', x:10, y:40, title:'VM_G1CollectFull', cells:[{label:'vptr'}]},
    {id:'vt', kind:'data', x:10, y:150, title:'vtable', cells:[{label:'doit', offset:'[0]'}]},
    {id:'orig', kind:'code', x:230, y:130, title:'doit() — real', lines:['run full GC']},
    {id:'hook', kind:'code', x:230, y:230, title:'hook_doit', lines:['if enabled:','  call orig','else: drop'], red:true, always:false},
  ]"
  :edges="[
    {id:'a', from:'op.0', to:'vt'},
    {id:'b', from:'vt.0', to:'orig'},
  ]"
  :steps="[
    {},
    {show:['hook']},
    {retarget:{edge:'b', to:'hook'}, call:['op.0','vt','vt.0','hook']},
  ]"
/>

<!--
⏱ 19:40 · 55 s (target end 20:35). Real code, lightly trimmed, from gc-toggle/gc_toggle.cpp — the picture on the right is this exact code, not a separate illustration.
[click 1] The replacement has the exact same C++ signature as the original. `g_orig` is kept as a *typed* function pointer specifically so the hook can call through — most agents observe-and-forward, not replace-and-hide. On the right: the hook function exists, not installed yet.
[click 2] `g_ctx.patch_vtable(HP_SLOT(Class, method), hook)` is the real call. `HP_SLOT` builds a descriptor from the unmangled class and method name — no slot number anywhere in it. `find_vtable_slot` scans the LIVE vtable at load time for the entry whose address matches the method's real symbol; the source comment says it outright: "no slot number is stored — scanning is fast (~75ns worst case)."
[click 3] Watch the slot retarget (red) and a call travel through it into the hook, not the original — this is `gc_orig(op)` really dropping the real GC. Every agent does this scan-then-patch on every single load, on every JDK.
-->

---
layout: two-cols
title: "Real compiler output"
---

# Not a diagram — real compiler output

<div class="lbl" style="font-weight:700">slot 0 is literally <span class="mono">speak()</span></div>

<div class="code-md two-col-code" style="margin-top:0.6rem">

```cpp
struct Animal {
  virtual void speak();
};
struct Dog : Animal {
  void speak() override;
};
void Dog::speak() {}
```

</div>

<div class="sub" style="margin-top:1rem">clang -O2, x86-64 — compiled this morning, not drawn by us</div>

::right::

<GodboltEmbed id="vtable-dog" :height="380" />

<!--
⏱ 20:35 · 30 s (target end 21:05) · NEW — not in the original deck draft. Live network needed; static screenshot is the pre-captured fallback if the venue's wifi is bad (toggle the embed's "📷 screenshot" button).
This is exactly `Animal`/`Dog` from three slides ago, compiled right now by clang at -O2. Point at the embed: `vtable for Dog:` — slot 0 is `.quad Dog::speak()`. That's not an illustration of what a vtable is, that's what clang actually emitted for the exact classes on the left.
If presenting without reliable wifi: toggle to the screenshot before the talk starts, during setup — don't discover a bad connection live.
-->

---
layout: two-cols
title: "Real compiler output 2"
---

# load → load → jump, literally

<div class="lbl" style="font-weight:700">the call site, disassembled</div>

<div class="code-md two-col-code" style="margin-top:0.6rem">

```cpp
struct Animal { virtual void speak(); };

__attribute__((noinline))
void call_speak(Animal* a) {
    a->speak();
}
```

</div>

<div class="sub" style="margin-top:1rem">clang -O0, aarch64 — nothing inlined away</div>

::right::

<GodboltEmbed id="call-site" :height="380" />

<!--
⏱ 21:05 · 35 s (target end 21:40)
The call site `a->speak()`, aarch64, -O0 so nothing is inlined away. Point at the four instructions in the embed: `ldr x0,[sp,#8]` loads `a`. `ldr x8,[x0]` loads the vptr — the hidden first field. `ldr x8,[x8]` loads slot 0. `blr x8` jumps. That's "load the vptr → load the slot → jump" — not a claim, the literal disassembly.
If presenting without reliable wifi: toggle to the screenshot before the talk starts, during setup — don't discover a bad connection live.
-->

---
layout: default
title: "ICF"
---

# JDK 27 made this harder, on purpose

<div v-click class="mt-8" style="font-size:1.5rem">The linker merges functions with <b>identical machine code</b> (<span class="mono">--icf=all</span>, JDK-8371626)</div>

<div v-click class="mt-6 dbox big red">is_VM_thread · is_Compiler_thread<br/>is_service_thread · is_hidden_from_external_view</div>
<div v-click class="lbl mt-1">four different methods, ONE folded address — which slot is which?</div>

<div v-click class="statement medium" style="margin-top:2rem">the agents notice, and disambiguate.</div>

<!--
⏱ 21:40 · 40 s (target end 22:20) · SOURCES: JDK-8371626 ("use icf=all for linking libraries"), JDK-8386805 (disables MSVC /OPT:ICF), thread-hider/thread_hider.cpp lines ~84-98
[click] Identical Code Folding is a linker optimization: when it finds two functions whose compiled machine code, relocations and section properties are byte-identical, it keeps one copy and points every caller at it. JDK-8371626 switched this on for libjvm.so release builds in JDK 27, shrinking the binary by 3-5%.
[click] This is the real one that bit us, not a hypothetical: `Thread::is_VM_thread()`, `is_Compiler_thread()`, `is_service_thread()`, and the one we actually want, `is_hidden_from_external_view()` — all four are trivial `return false;` bodies. After ICF, all four fold to ONE address, in the SAME `JavaThread` vtable (not two different classes — the same table, several slots, one shared address).
[click] "Find the slot whose entry equals this symbol's address" now returns several slots, with no way to tell which is `is_hidden_from_external_view` by address alone.
[click] `thread-hider`'s actual fix: collect every slot holding that address, then disambiguate by declaration order relative to `is_Java_thread()` — the one neighbouring method ICF never folds, because its body isn't trivial. Falls back to the verified slot number only if that anchor search fails. Worth a smile: JDK-8386805 shows the JDK's *own* AOT code cache now asserts every function has a distinct address — the compiler team is independently hitting the same problem, from the opposite direction.
-->

---
layout: default
title: "T2 demo"
---

<div class="cue-tag">▶ demo · skippable</div>

<DemoCard id="T2" title="A vtable patch with no JVM at all — the cat barks">

```bash
./demo.sh t2a-vtable-demo
```

</DemoCard>

<Recording src="casts/t2a-vtable-demo.cast" />

<!--
⏱ 22:20 · T2a · skippable · ~21 s recorded (target end 22:40). Standalone C++ demo, no JVM at all (techniques/vtable-shared-patch/demo.cpp): the exact Cat/Dog classes from the foundational slides a few minutes ago — tom and felix (Cats), fido (a Dog).
"Patch slot 0 in the ONE shared Cat vtable, once. Watch tom and felix — both of them: `[HOOK] cat barked #1` then `#2`. Then a THIRD cat, `late`, constructed after the patch already happened: `#3` — it never existed when we patched, and it still barks, because it got the same shared vptr every Cat gets. fido never changes: `(original) Woof!`, same as always — his vtable was never touched. Ends with `Hook fired 3 time(s) — expected 3: PASS`. Revert, and all three cats meow again."
This is the same class, same mechanism, as the "How a vtable works" picture — the demo is just that picture, running.
FALLBACK: ▶ recording.
-->

---
layout: center
title: "Instance"
---

<div class="statement">What if I only want<br/><b>one</b> object?</div>

<!--
⏱ 22:40 · 10 s (target end 22:50) · Trick 3 opens
"The shared patch you just saw hits every instance, no exceptions. Sometimes that's exactly wrong — you want one specific thread hidden, or one specific heap object behaving differently, and every other instance of the same class left completely alone."
-->

---
layout: two-cols
title: "Instance patch"
clicks: 4
---

# 4 · Copy the vtable, swap one pointer

<div class="sub" style="margin-top:1rem; text-align:left">
<span class="mono">malloc</span> a copy · patch the copy · write the copy's address into <b>one</b> object's vptr
</div>

::right::

<PtrGraph :width="420" :height="360"
  :blocks="[
    {id:'main', kind:'data', x:10, y:88, title:'main', cells:[{label:'vptr'}]},
    {id:'worker', kind:'data', x:10, y:210, title:'secret-worker', cells:[{label:'vptr'}]},
    {id:'vt', kind:'data', x:230, y:133, title:'JavaThread vtable', cells:[{label:'is_hidden', offset:'[10]'}]},
    {id:'orig', kind:'code', x:230, y:213, title:'is_hidden_from_external_view', lines:['return false'], always:false},
    {id:'copy', kind:'data', x:230, y:293, title:'private copy (malloc)', cells:[{label:'is_hidden', offset:'[10]'}], always:false},
    {id:'hook', kind:'code', x:10, y:293, title:'our override', lines:['return true'], red:true, always:false},
  ]"
  :edges="[
    {id:'a', from:'main.0', to:'vt'},
    {id:'b', from:'worker.0', to:'vt'},
    {id:'c', from:'vt.0', to:'orig'},
    {id:'d', from:'copy.0', to:'hook'},
  ]"
  :steps="[
    {show:['orig'], call:['main.0','vt','vt.0','orig'], speak:{block:'main', text:'visible'}},
    {show:['copy']},
    {show:['hook'], retarget:{edge:'d', to:'hook'}},
    {retarget:{edge:'b', to:'copy'}, call:['worker.0','copy','copy.0','hook'], speak:{block:'worker', text:'hidden'}},
  ]"
/>

<!--
⏱ 22:50 · 45 s (target end 23:35). Real names from thread-hider: a daemon `secret-worker` and `main`, both JavaThreads, both pointing at the one shared vtable, slot 10 = `is_hidden_from_external_view()`.
[click 1] `main` asks slot 10: `false` — visible to `getAllStackTraces()`. Both threads still share the one original table; nothing copied yet.
[click 2] `malloc` a private copy of the ENTIRE vtable — every slot except 10 stays byte-identical to the original, copied verbatim.
[click 3] Patch slot 10 in the COPY only: now it answers `true`. The original, shared table is untouched — watch the edge from the copy turn red, because that's the one write that just happened.
[click 4] Watch only `secret-worker`'s vptr retarget to the private copy, and `secret-worker` asks the SAME question `main` did in click 1 — but gets `true` this time: `hidden`. `main`'s arrow never moved. One 8-byte pointer write, one thread affected. Revert is the mirror image: write the old vptr back, free the copy — `thread-hider` does exactly this.
-->

---
layout: default
title: "hello-patch code"
---

# The smallest complete example

<div class="code-md">

```cpp {all|1-6|8-11}
static const char* replacement_name(void* self) {
    thread_local char buf[256];       // no malloc here
    snprintf(buf, sizeof buf, "[patched] %s",
             original_name_fn()(self));
    return buf;
}

// heap->name() == "[patched] G1"
// the shared vtable: untouched
g_patch.prepare(heap_obj, HP_SLOT(G1CollectedHeap, name));
```

</div>

<!--
⏱ 23:30 · 45 s (target end 24:15)
[click 1] This is `hello-patch` — the repo's own "hello world" for the whole technique, deliberately the smallest complete agent in it. It replaces `G1CollectedHeap::name()` on the one live heap object. Note the `thread_local` buffer instead of a heap allocation: this hook can run from inside JVM machinery, so no `malloc`, no locks, no JNI — repo rule 8 again, the same discipline as the D2 log hook.
[click 2] Only `Universe::_collectedHeap` — the single live G1 heap object — ever gets the copied vtable. There's only one heap, so "per-instance" here means "exactly this one object, nothing else in the process changes at all."
Say it as the closing line for this trick: "Eighty lines of C++, one pointer swapped, one object affected. That's the floor of what this entire talk is built on."
-->

---
layout: default
title: "T3 demo"
---

<div class="cue-tag">▶ demo</div>

<DemoCard id="T3" title="A thread the JVM stops listing">

```bash
./demo.sh t3-thread-hider
```

</DemoCard>

<ol class="cue-steps" style="top: 360px">
  <li><span class="mono">getAllStackTraces()</span> lists the worker</li>
  <li>with the agent: gone, but still alive</li>
  <li>honest limit: <span class="mono">jcmd Thread.print</span> still sees it</li>
</ol>

<Recording src="casts/t3-thread-hider.cast" />

<!--
⏱ 24:15 · T3 · ~60 s recorded (target end 25:15). App: a daemon thread named `secret-worker`, sleeping in a loop. First run, no agent: `jcmd Thread.dump_to_file` finds it — one line, `"secret-worker" #N ... waiting on condition`. Second run, `-agentpath:libthread_hider=secret-worker`: the exact same dump command, zero mentions of `secret-worker` anywhere in the file.
Then the honest beat, narrate it as a feature of understanding the JVM, not a limitation to apologize for: "Watch this, though" — run `jcmd Thread.print` on the *same* hidden-thread process. There it is. Full stack trace, still sleeping, clearly alive. Say it out loud: "`jcmd Thread.print`, `jstack`, `kill -3`, a JFR thread dump — none of those are fooled, because they all walk HotSpot's raw thread list directly and never once ask `is_hidden_from_external_view()`. `Thread.getAllStackTraces()`, the thread MXBean, and `Thread.dump_to_file` *do* ask it — so those three are blind, and `jcmd Thread.print` sees right through."
Land it: "The gap between 'this thread exists' and 'this particular API lists it' is exactly one virtual method call. Every diagnostic tool in the ecosystem has its own private way of walking the thread list — and now you know which ones take the shortcut through that one method."
FALLBACK: ▶ recording.
-->

---
layout: center
title: "Interpreter intro"
---

<div class="shout xl">The<br/>interpreter.</div>

<!--
⏱ 25:15 · 10 s (target end 25:25). Slow breath, let the shout slide breathe for a second before talking. This is the deliberate middle of the talk — the "wait, what?" section, about 7 minutes end to end.
If you need to compress the whole talk by a couple of minutes, this section (bytecode through "Interpreter limits") is the one with the most internal headroom — several slides here can be told in one sentence each instead of two, without losing the arc.
-->

---
layout: default
title: "Bytecode"
---

# Java bytecode: one tiny instruction at a time

<div class="grid grid-cols-2 gap-10 mt-6">
<div class="code-md">

```java
int add(int a, int b) {
  return a + b;
}
```

</div>
<div class="code-md">

```text {all|1-2|3|4}
iload_1
iload_2
iadd
ireturn
```

</div>
</div>

<div v-click class="sub" style="margin-top:2rem">How does the JVM <b>run</b> <span class="mono">iadd</span>?</div>

<!--
⏱ 25:25 · 40 s (target end 26:05) · Trick 4 opens. This is literally `javap -c` output on a trivial method, nothing invented.
[click 1] push local variable 1, push local variable 2. [click 2] add them. [click 3] return the result.
"Before anything gets JIT-compiled, the JVM runs code one instruction at a time, exactly like this. The question worth asking: how? Is there a giant C++ `switch` statement somewhere with 240 cases? A dispatch loop?"
-->

---
layout: default
title: "Template interpreter"
---

# HotSpot generates its interpreter at startup

<QuoteCard attr="HotSpot Runtime Overview, openjdk.org" accentColor="#e3001b">

The HotSpot runtime a.k.a. InterpreterGenerator generates an interpreter in memory at the startup using the information in the TemplateTable.

</QuoteCard>

<!--
⏱ 26:05 · 30 s (target end 26:35) · SOURCE: openjdk.org/groups/hotspot/docs/RuntimeOverview.html
Answer the question from the last slide directly: "Neither. At JVM startup — before your first line of Java code runs — HotSpot's InterpreterGenerator writes out actual machine code into memory, one small routine per bytecode. HotSpot calls each of these a 'codelet.' The interpreter you're running on right now is generated machine code, assembled at startup, not a C++ switch statement being compiled once and reused."
-->

---
layout: default
title: "Codelets"
---

# ~240 bytecodes. ~240 pieces of machine code.

<div class="mono mt-6" style="font-size:1.35rem; line-height:1.9; text-align:left; display:inline-block">
[ 96] <b>iadd</b> &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;codelet=0x…fdc0<br/>
[132] <b>iinc</b> &nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;codelet=0x…07ca<br/>
[182] <b>invokevirtual</b> &nbsp;codelet=0x…748a<br/>
<span style="opacity:0.4">… (count differs per JDK)</span>
</div>

<div v-click class="statement medium" style="margin-top:1.6rem">and we can list them all.</div>

<!--
⏱ 26:35 · 25 s (target end 27:00)
This is real, printed output from `InstructionHooks.discover()` on this exact build. The agent reads `TemplateInterpreter::_normal_table` and `Bytecodes::_name` — both private, non-exported libjvm symbols, found with `find_local_symbol` (on Linux that reads libjvm's on-disk `.symtab`, so a stripped libjvm makes the agent cleanly inert rather than crash — it checks and logs, doesn't guess).
"And we can list them all: every bytecode in this JVM, its number, its name, and the exact address of the machine code that runs it." The count — about 240 — is read at runtime, not hard-coded, because it genuinely differs between JDK versions.
-->

---
layout: default
title: "Dispatch table"
clicks: 3
---

# Dispatch = jump through a table

<PtrGraph :width="820" :height="280"
  :blocks="[
    {id:'bc', kind:'code', x:10, y:120, w:150, title:'interpreter loop', lines:['fetch opcode','iadd (0x60)']},
    {id:'tbl', kind:'data', x:260, y:120, title:'_active_table[tos][iadd]', cells:[{label:'codelet'}]},
    {id:'codelet', kind:'code', x:560, y:40, w:200, title:'iadd codelet (original)', lines:['add  w0, w0, w1','… (real add)']},
    {id:'wrapper', kind:'code', x:560, y:200, w:200, title:'our wrapper', lines:['call ih_dispatch(iadd)','jmp  original codelet'], red:true, always:false},
  ]"
  :edges="[
    {id:'a', from:'bc', to:'tbl.0'},
    {id:'b', from:'tbl.0', to:'codelet'},
  ]"
  :steps="[
    {call:['bc','tbl.0','codelet']},
    {show:['wrapper'], retarget:{edge:'b', to:'wrapper'}},
    {call:['bc','tbl.0','wrapper','codelet']},
  ]"
/>

<div v-click="3" class="sub" style="margin-top:1.5rem">writable memory. No <span class="mono">mprotect</span>. The table is just <b>data</b>.</div>

<!--
⏱ 27:00 · 45 s (target end 27:45)
The interpreter's inner loop does, every single bytecode, forever: fetch the next opcode, then `jmp *_active_table[tos][bytecode]` — a 2D table indexed by top-of-stack type and the bytecode value (10 TOS states × 256 possible bytecodes).
[click 1] Watch the token: bytecode → table lookup → straight into the real codelet. This is the unmodified JVM.
[click 2] We overwrite exactly one entry — `iadd`'s — with the address of our generated wrapper codelet (this is literally what `instr_core.cpp`'s `build_wrapper`/`publish_wrappers` do).
[click 3] Now the token takes a detour: bytecode → table → wrapper (calls our C hook) → jumps on to the real, original codelet. The actual addition still happens exactly as before — we just got to see it first.
And here's the detail that makes this easy compared to vtables: these dispatch tables live in ordinary writable `.bss` memory. No `mprotect`, no `vm_protect` dance at all — it's a plain pointer write, like updating any other global variable.
-->

---
layout: default
title: "JVM does it itself"
---

# The JVM already does this: safepoints

<QuoteCard attr="HotSpot Runtime Overview, openjdk.org" accentColor="#e3001b">

When the safepoint is requested the interpreter switches to a different dispatch table that includes the code to ask the question. When the safepoint is over, the dispatch table is switched back again.

</QuoteCard>

<!--
⏱ 27:45 · 40 s (target end 28:25) · SOURCE: openjdk.org/groups/hotspot/docs/RuntimeOverview.html; Seaton et al., "Techniques and Applications for Guest-Language Safepoints", ICOOOLPS 2015
Read the quote, then explain the third table it refers to: `_safept_table`. When a safepoint is requested — a GC about to run, a thread dump requested, anything that needs every thread parked — HotSpot literally swaps `_active_table` to point at `_safept_table` instead, whose codelets check for the pending safepoint before running the real bytecode. When the safepoint ends, it switches back.
Seaton's paper on guest-language safepoints (Truffle/Ruby) independently documents the same mechanism as the standard way interpreters implement this check cheaply.
Land it as the credibility line for this whole trick: "This is not an exotic hack bolted onto the side of HotSpot. It is HotSpot's own internal mechanism for one of its most safety-critical operations — we're just pointing it at a codelet of our own instead."
-->

---
layout: default
title: "Three tables"
---

# Three tables. We touch two.

<div class="grid grid-cols-3 gap-6 mt-10">
  <div v-click><div class="dbox big">_normal_table</div><div class="lbl mt-2">source of truth<br/><b style="color:#e3001b">patched</b>: survives</div></div>
  <div v-click><div class="dbox big">_active_table</div><div class="lbl mt-2">what the loop reads<br/><b style="color:#e3001b">patched</b>: immediate</div></div>
  <div v-click><div class="dbox big grey">_safept_table</div><div class="lbl mt-2">safepoint polling<br/><b>left alone</b></div></div>
</div>

<!--
⏱ 28:25 · 30 s (target end 28:55)
We patch `_normal_table` — the source of truth, so if HotSpot later re-copies it into `_active_table` (which it does around every safepoint), our hook survives the copy — and `_active_table` itself, so the change is visible to the running interpreter immediately, not just on the next safepoint.
Deliberately, explicitly NOT `_safept_table`: we never want to interfere with the interpreter's own safepoint-polling path, full stop. Unhooking restores both patched tables from the `_normal_table`'s saved original entry, and it all reverts automatically on `VMDeath` and `Agent_OnUnload` — same discipline as every other agent in this talk.
-->

---
layout: default
title: "Wrapper codelet"
---

# A wrapper codelet: save, call C, restore, jump

<div class="code-md">

```text {all|1|2|3|4}
save flags + all GP registers + xmm/q regs
call ih_dispatch(bytecode, tos)          ; your hook, in C
restore everything
jmp  original_codelet                    ; real bytecode runs
```

</div>

<!--
⏱ 28:55 · 45 s (target end 29:40)
[click 1] Save every general-purpose register and every SIMD register the interpreter might have live right now — we're interrupting it mid-instruction, in its single hottest loop, with zero context about what it was about to do.
[click 2] Call a plain, ordinary C function — your hook, with the bytecode number and the TOS state as arguments.
[click 3] Restore every register exactly as saved.
[click 4] Tail-jump to the real, original codelet, so the actual `iadd` still executes, correctly, immediately after. The interpreter never detects anything happened.
End-to-end cost: zero bytecode changed, `javap -c` on the class shows the identical instructions before and after.
-->

---
layout: default
title: "Hook API"
---

# Hook any bytecode in one line

<div class="code-md">

```java {all|1|2|3}
InstructionHooks.hook("iadd");
long n = InstructionHooks.count("iadd");
InstructionHooks.unhookAll();
```

</div>

<div v-click class="statement medium" style="margin-top:2rem">or click it, in the browser.</div>

<!--
⏱ 29:40 · 30 s (target end 30:10)
Beyond the three-line Java API on the slide, the agent also starts a tiny embedded HTTP server, 127.0.0.1:7655 by default — a live page listing every single bytecode with its codelet address, a running fire count, and a hook/unhook toggle button right there in the browser.
"Click a checkbox next to `iadd` in a browser, and every addition in the entire JVM, running right now, starts printing a line." The hook itself is replaceable from native code (`ih::set_hook`), but with one hard constraint, same family as D2's rule: it must be leaf, async-signal-safe code — no JNI, no allocation, no locks, because it fires from inside the interpreter's hottest path.
-->

---
layout: default
title: "vs JVMTI"
---

# Why not just instrument the bytecode?

| | Dispatch-table patch | Bytecode instrumentation |
|---|---|---|
| Changes | one pointer table | the class bytes |
| Scope | an opcode, **everywhere** | one place in one method |
| JIT | bypassed (use `-Xint`) | seen and re-optimised |
| API | none: internals | standard JVMTI |

<!--
⏱ 30:10 · 30 s (target end 30:40) · BACKGROUND
Be genuinely even-handed here, this earns trust for the rest of the talk: standard JVMTI bytecode instrumentation (what ByteBuddy, JaCoCo and co. do) is fully portable across JVM implementations and the JIT sees the instrumented bytecode and can still optimise around it. This dispatch-table trick is the opposite on both counts — HotSpot-only, and invisible to the JIT entirely once compiled.
What it buys you that nothing else can: "how often does the interpreter execute bytecode X, anywhere in the whole process, with zero class files modified." JVMTI genuinely has no "a bytecode just executed" event at all — the closest thing is single-stepping, which needs the debugger APIs this repo has banned outright (rule 2 in AGENTS.md).
-->

---
layout: center
title: "Panel security"
---

<div class="statement medium">Even a hack gets<br/>a CSRF token.</div>
<div class="sub" style="margin-top:1.4rem">POST only · random per-process token · <span class="mono">Host</span> must be localhost</div>

<!--
⏱ 30:40 · 25 s (target end 31:05) · FUN, lighten the mood here
The embedded panel actually defends against DNS rebinding: every state-changing request must be a POST, must carry a per-process random token embedded in the served HTML page, and the `Host` header must literally read `127.0.0.1:<port>` or `localhost:<port>` — a wrong token or wrong host gets a flat 403.
Deliver the punchline: "A web server, embedded inside your JVM's interpreter loop, that takes CSRF more seriously than you'd expect from a weekend hack."
One more engineering detail if there's time: the hook's own print lines are rate-limited to about 5 per second per bytecode and go through raw `write(2)`, not `fprintf` — `fprintf` from inside the interpreter's hottest path would flood the terminal and can deadlock on its internal buffer lock.
-->

---
layout: default
title: "T4 demo"
---

<div class="cue-tag">▶ demo</div>

<DemoCard id="T4" title="Count every iadd in the JVM">

```bash
./demo.sh t4-instruction-hooks
```

</DemoCard>

<ol class="cue-steps" style="top: 360px">
  <li>a busy loop runs under <span class="mono">-Xint</span></li>
  <li>open the panel, hook <span class="mono">iadd</span>: lines appear</li>
  <li>unhook: the prints stop, the loop never noticed</li>
</ol>

<Recording src="casts/t4-instruction-hooks.cast" />

<!--
⏱ 31:05 · T4 · ~71 s recorded (target end 32:15). This is the longest demo of the talk and the payoff for the whole interpreter section — don't rush it.
Narrate: "A tiny program calls `new`, `invokevirtual`, and does five additions, all under `-Xint`. Hook all three opcodes first, run the program, unhook, then print the counts — unhooking before printing is what makes the final numbers exact instead of also counting the print statements themselves. `new fired 1`, `invokevirtual fired 5`, `iadd fired 5` — matches exactly what the five-iteration loop actually did."
Then the live panel: "GET /instructions — JSON, every bytecode, codelet address, live count. POST /hook?op=iadd with the per-process token — 303 redirect — and now the terminal is scrolling `[instr-hook] iadd executed (count=..., tos=4)` lines in real time while the workload keeps running untouched. POST /unhook — the lines stop instantly, the workload never noticed either transition."
Land it: "JVMTI genuinely cannot do this — there is no 'a bytecode just executed' event in the official API, anywhere, for any JDK. This is the only way to get it."
FALLBACK: ▶ recording.
-->

---
layout: center
title: "Rewrites"
---

<div class="statement medium">HotSpot rewrites bytecode<br/>as it runs.</div>
<div class="sub" style="margin-top:1.4rem"><span class="mono">getfield</span> → <span class="mono">fast_igetfield</span> · hook both</div>

<!--
⏱ 32:15 · 25 s (target end 32:40) · BACKGROUND, straight from the README's Limits section
Say it as a genuine gotcha, not a footnote: HotSpot's interpreter quietly rewrites certain bytecodes the first time a call site resolves — `getfield` becomes `fast_igetfield`, `invokevirtual` gets a resolved fast-path variant, and so on. Hook only the original opcode, and the hook can simply stop firing the moment a hot site gets rewritten underneath you — not a bug, just an interpreter optimization you have to know about and hook both entries for.
Second honest limit, mention briefly: this is global, not per-method — every `iadd` in the process fires the hook, you can't scope it to "only inside this one method" without adding a check on the interpreter's current `Method*` register inside the hook itself, which costs hot-path time you usually don't want to pay.
-->

---
layout: default
title: "Interpreter limits"
---

# Only while the JVM interprets

<div class="grid grid-cols-2 gap-10 mt-8" style="font-size:1.5rem">
  <div v-click><span class="tag-ok">interpreter</span><br/>every <span class="mono">iadd</span>, always hooked</div>
  <div v-click><span class="tag-bad">JIT-compiled code</span><br/>bypasses the table entirely</div>
</div>

<div v-click class="sub" style="margin-top:3rem">so the demos run with <span class="mono">-Xint</span>, and say so in the README</div>

<div v-click class="sub mono" style="margin-top:1rem">npe-stub · system-gc-interceptor · interrupt-suppressor</div>

<!--
⏱ 32:40 · 30 s (target end 33:10)
The ceiling of this whole trick, stated plainly: once HotSpot's JIT compiles a method with C1 or C2, that method's interpreted dispatch table is never consulted again for it — the compiled code calls other compiled code directly, bypassing the table entirely. Everything you just saw runs with `-Xint` (interpreter-only, no JIT at all) for exactly this reason.
That's a documented, deliberate constraint, not a bug we're hiding: AGENTS.md requires any `-Xint` dependency to be stated in the README and enforced in `make check`, so a demo can't silently stop working.
Two more agents lean on this exact same seam: `npe-stub` swaps interpreter entry points to translate or suppress NullPointerExceptions; `system-gc-interceptor` and `interrupt-suppressor` (seen later in the gallery) use `Method*` surgery instead for the same reason — different trick, same interpreter-only ceiling.
-->

---
layout: center
title: "Method*"
---

<div class="statement">Static methods have no vtable.<br/>They still have a <span class="mono">Method*</span>.</div>

<!--
⏱ 33:10 · 15 s (target end 33:25) · Trick 5 opens
"Everything so far hit every object of a class, or every execution of a bytecode. What if you want to change one specific Java method — including a `static` one, with no object and no vtable involved at all?"
-->

---
layout: default
title: "Method surgery"
---

# 5 · Every Java method has an entry-point pointer

<div class="flex items-center justify-center gap-6 mt-10">
  <div class="dbox big">Java: Math.abs(x)</div>
  <div class="lbl">→</div>
  <div class="dbox big">Method* <span class="lbl">(in Metaspace)</span><br/><span class="mono" style="font-size:0.9rem">_from_interpreted_entry</span><br/><span class="mono" style="font-size:0.9rem">_i2i_entry</span></div>
  <div v-click class="lbl">→</div>
  <div v-click class="dbox big red">our stub</div>
</div>

<div v-click class="sub" style="margin-top:2.5rem">offsets from <span class="mono">gHotSpotVMStructs</span> · stub in an <span class="mono">mmap(MAP_JIT)</span> page</div>

<!--
⏱ 33:25 · 45 s (target end 34:10)
Every Java method — static or not — has one corresponding `Method*` object living in Metaspace, resolved from the JNI `jmethodID` via a private libjvm function. That `Method*` carries two entry-point fields, `_from_interpreted_entry` and `_i2i_entry`, and the interpreter's call-site dispatch jumps through exactly one of them to actually invoke the method.
[click] Swap both fields to point at a hand-written stub instead, saving the originals for a clean revert.
[click] The field offsets — the ones from the vmStructs slide earlier, +0x38 and +0x50 — are read, not assumed. The stub itself is real machine code, generated at runtime, written into an `mmap(MAP_JIT)` page — because on Apple Silicon a page can be writable or executable but never both at once (W^X), so you write it, flip the permission bit, then execute it.
-->

---
layout: two-cols
title: "Method code"
clicks: 2
---

# One pointer swap per entry point

<div class="code-md two-col-code">

```cpp {all|1|3}
// g_off_* from gHotSpotVMStructs —
// the SAME +56 / +80 as trick 1
write(method + g_off_i2i_entry, stub);
write(method + g_off_from_interp, stub);
```

</div>

::right::

<PtrGraph :width="440" :height="320"
  :blocks="[
    {id:'m', kind:'data', x:20, y:70, title:'Method (min)', cells:[{label:'_i2i', offset:'+56'},{label:'_from_interp', offset:'+80'}]},
    {id:'interp', kind:'code', x:270, y:30, title:'interpreter entry', lines:['run min(a,b)']},
    {id:'stub', kind:'code', x:270, y:140, title:'swapped stub', lines:['cmp a,b','csel GT','return max!'], red:true, always:false},
  ]"
  :edges="[
    {id:'a', from:'m.0', to:'interp'},
    {id:'b', from:'m.1', to:'interp'},
  ]"
  :steps="[
    {call:['m.0','interp'], speak:{block:'interp', text:'min(3,7)→3'}},
    {show:['stub'], retargets:[{edge:'a', to:'stub'},{edge:'b', to:'stub'}], call:['m.0','stub'], speak:{block:'stub', text:'min(3,7)→7'}},
  ]"
/>

<!--
⏱ 34:10 · 35 s (target end 34:45). Real offsets and real call, from math-live/agent/math_live_agent.cpp (read_method_offsets + apply_mode_locked) — this is trick 1's memory strip, same Method object, same +56/+80, now being WRITTEN instead of just read.
[click 1] Both entry-point fields get the SAME new value — `_i2i_entry` for the pure interpreter, `_from_interpreted_entry` for interpreted callers. Two pointers, one stub.
[click 2] Watch both arrows retarget to the browser-toggled stub, and a call land there instead of the real interpreter entry. This is literally how math-live's browser toggle works: `min(3,7)` calls the SAME jmethodID, gets a different answer, because the pointer it's dispatched through just changed.
-->



---
layout: default
title: "T5 demo"
---

<div class="cue-tag">▶ demo · skippable</div>

<DemoCard id="T5" title="math-live: change the maths while it runs">

```bash
./demo.sh t5-math-live
```

</DemoCard>

<Recording src="casts/t5-math-live.cast" />

<!--
⏱ 34:40 · T5 · skippable · ~33 s recorded (target end 35:15). A tiny REPL and browser UI, running with `-Xint`: type `min(3, 7)`.
Narrate the four transitions exactly as they happen: "Normal mode: `min(3, 7)` = 3, correct. Flip a toggle in the browser — no restart, same running JVM — `setMinMode` to 'always zero': `min(3, 7)` now returns 0. Set it to 'swap with max': `min(3, 7)` returns 7 — min and max have traded places for every caller in the process. Flip back to normal: 3 again."
Cameo, mention it then move on: "The same repo has `interrupt-suppressor`, which patches `Thread.interrupt0()` the identical way — call `Thread.interrupt()` on a thread patched like this, and nothing happens. It needs `-Xint` too; it's the demo you'll see in the gallery in a few minutes."
FALLBACK: ▶ recording.
-->

---
layout: default
title: "Inline patch"
clicks: 2
---

# 6 · Not virtual, no Method*? Rewrite the first bytes.

<ByteRewrite :width="520" :height="280" />

<div v-click="2" class="sub" style="margin-top:0.5rem">a call still ends at <span class="mono">ret</span> — it just visits our code on the way</div>

<!--
⏱ 35:15 · 50 s (target end 36:05) · Trick 6 opens. The instructions on this slide are REAL — `lldb libjvm.dylib -o "disassemble -n 'MetaspaceGC::compute_new_size'"` on this talk's own build (SapMachine 26, aarch64 macOS), not invented pseudo-asm.
"Last one. What if the target isn't virtual, isn't a Java method, and doesn't have a `Method*` at all — just a plain, ordinary static C++ function, like HotSpot's own `MetaspaceGC::compute_new_size`?"
[click 1] The function's real first 16 bytes — `sub sp, sp, #0xa0` and three register-saving `stp` pairs, enough room for a full jump, never split mid-instruction — turn red: overwritten in place with the actual trampoline encoding from hotpatch.h: `ldr x9, #8` / `br x9` / an 8-byte `.quad` holding our hook's address. The rest of the body is completely untouched.
[click 2] Those 4 original instructions don't vanish — they're copied verbatim into a freshly-allocated "bounce stub," followed by the SAME three-instruction trampoline shape again, now pointing at `fn+16` instead of our hook. Watch the call: caller → patched head (red) → `hook_compute_new_size` runs (`before = *capacity`, `g_orig()`, `log(...)`) → bounce stub → the 4 displaced instructions run for real → the trampoline jumps back into the UNTOUCHED middle of the original function → falls through to `ret`, same as always.
Platform note for Q&A, not for the main flow: on macOS a code page's max protection is read-execute only, so the trick is copy-patch-`vm_remap` instead of a plain `mprotect`; on Linux x86_64 with CET (Ubuntu 26+ default), the bounce stub needs an `endbr64` landing pad. `techniques/inline-trampoline`'s README has both in full.
-->

---
layout: two-cols
title: "Inline patch code"
---

# The hook, the real one

<div class="code-md two-col-code">

```cpp
static void hook_compute_new_size() {
    size_t before = *g_capacity_until_gc;
    g_orig();              // runs real fn
    size_t after = *g_capacity_until_gc;
    log(after > before ? "grow" : "shrink");
}

g_ctx.patch_inline(
    HP_FN(MetaspaceGC, compute_new_size),
    hook_compute_new_size);
```

</div>

::right::

<div class="sub" style="margin-top:3rem; text-align:left; padding-right:1rem">
From <span class="mono">experiments/metaspace-grow-shrink-watch</span> — the T6 demo you're about to see.<br/><br/>
No vtable here at all: <span class="mono">compute_new_size()</span> is a plain static C++ function, so <span class="mono">patch_inline</span> is the only one of the six tricks that applies.<br/><br/>
<span class="mono">g_orig()</span> is the bounce stub — calling it runs the real, displaced instructions, then falls through to the untouched rest of the function.
</div>

<!--
⏱ 36:05 · 25 s (target end 36:30). Real code, lightly trimmed, from experiments/metaspace-grow-shrink-watch/metaspace_grow_shrink_watch.cpp.
Say it as the one-line summary of the whole toolbox: "Six tricks, and every single one is this same shape — find a pointer that decides where control goes next, save it, write a new one, and keep the old one around so you can still call through."
-->

---
layout: default
title: "T6 demo"
---

<div class="cue-tag">▶ demo · skippable</div>

<DemoCard id="T6" title="Watch Metaspace make decisions">

```bash
./demo.sh t6-inline-patch
```

</DemoCard>

<Recording src="casts/t6-inline-patch.cast" />

<!--
⏱ 36:15 · T6 · skippable · ~27 s recorded (target end 36:45). Load a steady stream of generated classes in a loop; the agent prints Metaspace's own internal grow/shrink decisions as they happen, in real byte counts.
Narrate: "15 `grow` lines as capacity climbs from about 8 MB to about 512 MB, 3 `shrink` lines as it backs off again — shrink factors 10, 40, 100 — then a one-line summary: `26 threshold decisions: 15 grow, 3 shrink, 8 steady`. This is HotSpot's Metaspace allocator deciding, on its own, when to grow or shrink committed memory — we're just watching it think out loud."
FALLBACK: ▶ recording.
-->

---
layout: default
title: "Safety rules"
---

# "Ignoring memory safety" still has rules

| Rule | Why |
|---|---|
| Revert every patch on `VMDeath` **and** `Agent_OnUnload` | the JVM must exit unmodified |
| No bare slot numbers or struct offsets | discovered at load time, auto-recovered |
| Named symbol constants (`HP_MANGLE`), checked by a test | no raw mangled strings at call sites |
| No JNI allocation, `fprintf` or `malloc` in hot paths | we run inside JVM locks |
| No `RedefineClasses`, no breakpoints | the bytecode stays untouched |

<!--
⏱ 36:45 · 45 s (target end 37:30)
"This is the part that lets me actually sleep at night working on this repo: ignoring memory safety doesn't mean ignoring discipline. The whole project runs under one hard rule — the JVM must be in a completely unmodified state the moment the agent leaves, whether that's a clean unload or the process exiting entirely."
Walk the table briefly, pointing not reading: revert on both `VMDeath` and `Agent_OnUnload` — covers normal shutdown and dynamic unload alike. No bare slot numbers — you saw `find_vtable_slot` re-discover them every load. Named symbol constants, enforced by an actual CI test that fails the build on a raw mangled string.
Callback to D2 as the concrete proof this isn't just policy on paper: "The log hook literally cannot call JNI from a JIT compiler thread without risking a deadlock — that's why it copies into a pre-allocated ring buffer and a separate drain thread does the real work. Rule 8, built into the one demo you already watched."
-->

---
layout: default
title: "Not new"
---

# This isn't new

<div class="mt-8" style="font-size:2rem; font-weight:300; line-height:1.9">
<div v-click><b>async-profiler</b> · vmStructs</div>
<div v-click><b>game modders</b> · vtable hooks</div>
<div v-click><b>Marrow</b> · "Frida for HotSpot"</div>
<div v-click><b>Neko</b> · Method* entry points</div>
</div>
<div v-click class="mt-10 shout" style="font-size:2rem">We just put it all in one repo.</div>

<!--
⏱ 37:30 · 45 s (target end 38:15) · SOURCES: github.com/async-profiler/async-profiler, github.com/TheQmaks/marrow, neko.turings.org
Frame this as a genuine three-tier spectrum, not "everyone else vs. us": tier one is standard, sanctioned JVMTI — everyone uses it. Tier two is "tolerated" — reading `gHotSpotVMStructs`, which async-profiler has done in production for years with nobody objecting. Tier three is where this whole talk lives: vtable patching, `Method*` surgery, dispatch-table rewrites.
[click×4, one per line] async-profiler: vmStructs walking, already covered. Game modders: vtable hooks on DirectX/Vulkan, decades old. Marrow (2026): a genuinely new project billing itself as "a Frida for HotSpot" — reads the same `gHotSpotVMTypes`/`gHotSpotVMStructEntries` tables directly, claims JDK 8 through 25 support, and does it all without JNI, JVMTI or the Attach API at all. Neko Obfuscator: patches `Method*` entry points to generated trampolines for what it calls "zero-overhead native execution" — the identical technique as this repo's `math-live` and `system-gc-interceptor`.
Mention them as real, independent, production-adjacent related work, genuinely — don't oversell this repo as the only one doing it. Land the final line as the honest summary of what makes this repo different: "We didn't invent any of these six tricks. We just collected all of them, documented them properly, and put them in one place you can actually read and run."
-->

---
layout: center
title: "Act 4"
---

<div class="shout" style="font-size:6rem">The gallery</div>

<!--
⏱ 38:15 · 5 s (target end 38:20). Section divider. "Now that you know the six tricks, here's everything else that falls straight out of them — I'll go fast."
Format for the next three slides: one agent per line, one sentence each, no deep explanation — you already taught the technique, this is "look how much it generalizes." Two of the twelve get a full recorded demo.
-->

---
layout: default
title: "Gallery 1"
---

# Observe what the JVM hides

<div class="grid grid-cols-2 gap-x-10 gap-y-7 mt-8" style="font-size:1.35rem">
  <div v-click><b>safepoint-logger</b><br/><span class="lbl">every VM operation, name + duration</span></div>
  <div v-click><b>handshake-watch</b><br/><span class="lbl">the hidden pauses your profiler causes</span></div>
  <div v-click><b>jit-cost</b><br/><span class="lbl">compile time per method (C1 + C2 hooks)</span></div>
  <div v-click><b>allocation-tracker</b><br/><span class="lbl">histogram on the <span class="mono">mem_allocate</span> seam</span></div>
</div>

<!--
⏱ 38:20 · 60 s (target end 39:20)
[click ×4, one per item, ~10 s each] `safepoint-logger` — a 16-byte inline trampoline on the VM-operation dispatch path, logs every single VM operation's name and duration. `handshake-watch` quantifies the pauses a sampling profiler itself causes you — the overhead of observing becomes observable. `jit-cost` hooks `AbstractCompiler::compile_method` on both C1 and C2 to profile compile time per method. `allocation-tracker` builds an allocation-size histogram straight off the `mem_allocate` seam (G1 only).
Land the generalisation: "None of these need a JVM flag, a special build, or a restart. They all sit on seams HotSpot already has — we're just the first ones listening there."
-->

---
layout: default
title: "Gallery 2"
---

# Change what the JVM does

<div class="grid grid-cols-2 gap-x-10 gap-y-7 mt-8" style="font-size:1.35rem">
  <div v-click><b>intrinsic-killer</b><br/><span class="lbl">veto C2 intrinsics: what is an intrinsic worth?</span></div>
  <div v-click><b>dcmd-policy</b><br/><span class="lbl">one policy for every <span class="mono">jcmd</span> command</span></div>
  <div v-click><b>jfr-throttle-override</b><br/><span class="lbl">pin JFR's adaptive sampler</span></div>
  <div v-click><b>system-gc-interceptor</b><br/><span class="lbl">your library calls <span class="mono">System.gc()</span>? Not any more.</span></div>
</div>

<!--
⏱ 39:20 · 60 s (target end 40:20)
[click ×4, one per item] `intrinsic-killer` vetoes C2 compiler intrinsics one at a time, so you can measure what a given intrinsic is actually worth to your workload instead of taking it on faith. `dcmd-policy` is an operator guardrail — one central X-macro table governing which `jcmd` commands are even allowed to run ("no heap dumps in prod without the right flag set"). `jfr-throttle-override` pins JFR's adaptive sampler to a fixed rate instead of letting it self-tune. `system-gc-interceptor` is `Method*` surgery applied straight to `System.gc()` itself — your library calls it, and simply nothing happens.
-->

---
layout: default
title: "Gallery 3"
---

# Lie to the tools

<div class="grid grid-cols-2 gap-x-10 gap-y-7 mt-8" style="font-size:1.35rem">
  <div v-click><b>thread-hider</b><br/><span class="lbl">hidden from <span class="mono">getAllStackTraces</span> and JMX</span></div>
  <div v-click><b>thread-namer</b><br/><span class="lbl">a new random name on every <span class="mono">getName()</span></span></div>
  <div v-click><b>memory-pool-faker</b><br/><span class="lbl">JMX reports Eden as almost empty</span></div>
  <div v-click><b>suspend-immunity</b><br/><span class="lbl">a thread no debugger can suspend</span></div>
</div>

<!--
⏱ 40:20 · 45 s (target end 41:05)
[click ×4] `thread-hider` — already demoed, the one from the toolbox section. `thread-namer` rolls a fresh random name on every single `getName()` call — same object, different name every time anyone asks. `memory-pool-faker` reports Eden usage to JMX as nearly empty no matter what's really allocated — your monitoring dashboard believes whatever the `MemoryPoolMXBean` call returns. `suspend-immunity` makes a thread that no debugger can suspend via JVMTI `SuspendThread`.
Tie it together, this is the one-sentence summary of the whole trick: "Every tool that monitors your JVM is, underneath, calling some function and trusting the answer. Replace the function, and the tool believes whatever you tell it."
Set up the next pair of demos with a grin: "You've seen invisible. Here's the opposite — unstoppable."
-->

---
layout: default
title: "G1 demo"
---

<div class="cue-tag">▶ demo</div>

<DemoCard id="G1" title="An unstoppable thread">

```bash
./demo.sh g1-unkillable
```

</DemoCard>

<ol class="cue-steps" style="top: 360px">
  <li>we <span class="mono">interrupt()</span> and <span class="mono">stop()</span> a worker</li>
  <li>plain JVM: it dies</li>
  <li>with the two agents (<span class="mono">-Xint</span>): it shrugs</li>
</ol>

<Recording src="casts/g1-unkillable.cast" />

<!--
⏱ 41:05 · G1 · ~42 s recorded (target end 41:50). A worker thread loops; on the plain JVM, both `thread.interrupt()` and a forced async exception kill it clean, printing `WORKER-DEAD` each time.
Narrate: "With `interrupt-suppressor` loaded — patches the native `Thread.interrupt0()` via `Method*` surgery — `interrupt()` does precisely nothing. The worker runs all 30 ticks to completion: `WORKER-ALIVE`. With `exception-suppressor` loaded instead — a vtable patch on `AsyncExceptionHandshake::do_thread` — a forced async exception, the mechanism behind the old `Thread.stop()`, also does nothing. Same `WORKER-ALIVE`, same 30 ticks."
Land the point: "Two completely different code paths inside HotSpot for two things that sound like the same feature — and two different tricks from today's toolbox, one each, with the identical silly outcome. Needs `-Xint`, same ceiling as the interpreter section."
FALLBACK: ▶ recording.
-->

---
layout: default
title: "G2 demo"
---

<div class="cue-tag">▶ demo · skippable</div>

<DemoCard id="G2" title="JMX says Eden is empty">

```bash
./demo.sh g2-pool-faker
```

</DemoCard>

<Recording src="casts/g2-pool-faker.cast" />

<!--
⏱ 41:50 · G2 · skippable · ~30 s recorded (target end 42:20). A monitoring loop polls `MemoryPoolMXBean` for Eden while the app allocates steadily — plain JVM shows the real numbers climbing: roughly 4, 9, 13, 17, 21, 26 MB. Same app, agent loaded: the reported numbers are roughly a hundred times smaller — 40, 92, 133, 174, 215, 266 KB — while the real allocation never slowed down for a second.
Punchline, deliver deadpan: "Any monitoring dashboard is exactly as trustworthy as the function it calls underneath — and we just showed you how easy that function is to swap."
FALLBACK: ▶ recording.
-->

---
layout: center
title: "Pick one"
---

<div class="statement">Which one should have been<br/>in the JDK?</div>

<div class="sub" style="margin-top:2rem">hands up for: redacted dumps · logs as JFR events · hide thread · bytecode hooks</div>

<!--
⏱ 42:20 · 45 s (target end 43:05). AUDIENCE POLL, real one, count hands for each option out loud — it directly sets up the next slide, so don't rush it.
"Hands up for redacted dumps... logs as JFR events... hiding a thread... bytecode hooks." Whichever gets the most hands, call it out by name before moving on: "Looks like [X] wins the room tonight."
-->

---
layout: default
title: "Prototype"
---

# Agents as a prototyping tool for the JDK

<div class="mt-8" style="font-size:1.5rem">
<div v-click><b>Redacted heap dumps</b> → JDK-8337517 (open request)</div>
<div v-click class="mt-4"><b>JFR data redaction</b> → JEP 536 (JDK 27)</div>
<div v-click class="mt-4"><b>Logs as JFR events</b> → idea for the unified logging team</div>
<div v-click class="mt-4"><b>Bytecode-level tracing</b> → what the interpreter could expose</div>
</div>

<div v-click class="statement medium" style="margin-top:2rem">JEP: months.<br/>Function pointer: an afternoon.</div>

<!--
⏱ 43:05 · 60 s (target end 44:05)
The real value of this whole project for someone who actually works on the JDK, said from that chair: "Proposing a change to OpenJDK means a JEP, a CSR, a discussion thread, months of review, before a single user ever runs it. Building this instead means I find out, this afternoon, with real running code, whether the idea is actually useful at all — before I ask anyone else to spend their time reviewing it."
[click] Each line is a real, independently-tracked artifact: redacted heap dumps map directly to JDK-8337517, an open feature request. JFR data redaction *shipped* as JEP 536 in JDK 27 — the official version of exactly what D1 prototypes. Logs-as-JFR-events is an idea worth pitching to the unified-logging maintainers, not yet proposed anywhere. Bytecode-level tracing is speculative — what the interpreter could expose if anyone decided it should.
Close with the direct ask: "If one of tonight's six demos is something you'd actually use, tell the people who maintain your JDK. Or just open an issue on the repo — I read them."
-->

---
layout: center
title: "TeamCity"
---

<div class="shout xl">CVSS 10.0</div>
<div class="statement medium" style="margin-top:1rem">JVMTI left open on a build server</div>
<div v-click class="sub" style="margin-top:1.4rem">CVE-2022-48342 · JetBrains TeamCity · remote code execution</div>

<!--
⏱ 44:05 · 30 s (target end 44:35) · BACKGROUND — the one genuinely serious beat in an otherwise fun talk, say it that way · SOURCE: NVD CVE-2022-48342, tenable.com/cve/CVE-2022-48342
Shift tone here, deliberately: "This is the uncomfortable mirror of everything you just enjoyed watching."
JetBrains TeamCity shipped JVMTI enabled by default on its build agents, before version 2022.10.2. Any network-reachable attacker who could get a payload to that interface could load arbitrary native code straight into the JVM's process — maximum CVSS score, full remote code execution, no further exploitation chain required.
"In-process native access is, by definition, equivalent to arbitrary code execution. That's precisely why the platform is tightening up everywhere you look — which is the next slide."
-->

---
layout: default
title: "Integrity"
---

# Integrity by Default

<div class="mt-8" style="font-size:1.7rem; line-height:2.1">
<div v-click><span class="mono">JDK 17</span> &nbsp;internals encapsulated <span class="lbl">JEP 403</span></div>
<div v-click><span class="mono">JDK 21</span> &nbsp;warn on <b>dynamic</b> agent loading <span class="lbl">JEP 451</span></div>
<div v-click><span class="mono">JDK 24</span> &nbsp;warn on Unsafe and JNI <span class="lbl">JEP 498, 472</span></div>
<div v-click><span class="mono">next</span> &nbsp;dynamic loading <b>off</b> by default <span class="lbl">JEP 8388877 (submitted)</span></div>
</div>

<div v-click class="statement medium" style="margin-top:1.6rem; color:#e3001b">-agentpath at startup: still fine.</div>

<!--
⏱ 44:35 · 40 s (target end 45:15) · BACKGROUND · SOURCES: openjdk.org/jeps/8305968 ("Integrity by Default"), /451, /8388877 (submitted, not yet targeted to a release); inside.java, 2025-01-03
Walk the timeline left to right, it's a clean consistent pattern across five years of JDK releases: encapsulate internals (17), warn on dynamic agent loading (21), warn on `Unsafe` and raw JNI (24), and next — a JEP already submitted, not yet targeted to a specific release — disallow dynamic agent loading by default outright.
The crucial distinction, say it precisely because it's the one people get wrong: none of this touches agents loaded at JVM *startup* — `-agentpath`, `-agentlib`, `-javaagent` are all completely unaffected throughout this entire timeline. It's only loading an agent into an *already-running* JVM later (the Attach API, `jcmd JVMTI.agent_load`) that's being restricted — and `-XX:+EnableDynamicAgentLoading` brings even that back if you need it.
Say the red line out loud, it's the reassurance this slide exists to give: "Every single demo tonight used `-agentpath` at startup. Nothing in this entire talk is affected by any of this."
-->

---
layout: default
title: "When not"
---

# When NOT to do this

<div v-click class="mt-8" style="font-size:1.55rem"><span class="tag-bad">production</span> a JDK update can move a slot and the agent crashes the JVM</div>
<div v-click class="mt-6" style="font-size:1.55rem"><span class="tag-bad">compliance</span> a redacted dump is not an audit-approved control</div>
<div v-click class="mt-6" style="font-size:1.55rem"><span class="tag-bad">anything JIT-heavy</span> the interpreter tricks need <span class="mono">-Xint</span></div>
<div v-click class="mt-6" style="font-size:1.55rem"><span class="tag-ok">research &amp; prototyping</span> great</div>

<!--
⏱ 45:15 · 45 s (target end 46:00). This is the slide that earns trust for everything else you said — don't rush past it.
Read each tag-pair as its own small beat: production — a routine point-release can move a slot and silently crash the JVM in a way no stack trace explains. Compliance — a redacted heap dump is a mitigation, not an audit-approved control; don't put it in a compliance deck. Anything JIT-heavy — every interpreter-level trick needs `-Xint`, so it simply doesn't apply once your hot methods compile. Research and prototyping — genuinely great, that's the honest category this whole repo lives in.
"The JVM can change anything it likes in a minor release and remain fully spec-compliant. Every slot and offset here is re-discovered at load time, every agent tries to fail safe — log an error, do nothing, rather than crash. But 'tries to' is not the same word as 'guaranteed to', and I want to be precise about that distinction on stage."
Say the verified scope plainly: "SapMachine and OpenJDK 25 and the latest GA release, macOS aarch64 and Linux x86_64. Nowhere else has been tested."
-->

---
layout: center
title: "Possible"
---

<div class="shout xl">They show<br/>what's<br/>possible.</div>

<!--
⏱ 46:00 · 15 s (target end 46:15). Pause a full breath after the slide appears, before saying a single word.
"Nobody in this room should ship a single one of tonight's agents to production. But the next time someone tells you 'the JVM just can't do that' — you now know exactly where to go look."
-->

---
layout: default
title: "Links"
---

# Try it, break it, send a PR

<div class="grid grid-cols-2 gap-10 mt-8">
<div>

<div class="mono" style="font-size:1.35rem; font-weight:700">github.com/parttimenerd/<br/>native-java-agent-hacks</div>
<div class="lbl mt-1">agents, techniques/, hotpatch library, these slides</div>
<img src="/qr-repo.svg" style="height:9rem; margin-top:1rem" />

</div>
<div>

<div class="mono" style="font-size:1.35rem; font-weight:700">mostlynerdless.de</div>
<div class="lbl mt-1">blog · Mastodon / Bluesky / LinkedIn: TODO</div>
<img src="/qr-blog.svg" style="height:9rem; margin-top:1rem" />

</div>
</div>

<div class="cue-tag" style="top:auto; bottom:1.2rem">VENUE · DATE: TODO</div>

<!--
⏱ 46:15 · 15 s to introduce, then STAY on this slide for the entire Q&A — don't advance past it. Say the repo URL out loud twice, slowly, it's the one thing worth them writing down.
Mention nightly prebuilt binaries exist on the repo's releases page (currently heap-dumper-sanitizer, tty-capture and gc-toggle) for anyone who wants to try one tonight without compiling.
PLACEHOLDERS still to fill before this ships: social handles, venue and date in the corner tag.
-->

---
layout: center
appendix: true
title: "Appendix intro"
---

<div class="cue-tag">live-code · optional</div>

<div class="statement medium">If there's time left —<br/>let's type one.</div>
<div class="sub" style="margin-top:1rem">two techniques, small enough to live-code on stage</div>

<!--
PRESENTER-ONLY CONTEXT (this whole section is opt-in — reached only by
clicking past the Q&A slide, never part of the planned 45-60 minute run of
show; treat it the same way the "Clock and skip ladder" slide treats itself:
visible if you navigate to it, never forced into the main flow).
These two are deliberately simplified from the real, tested demos elsewhere in
this talk (techniques/vtable-shared-patch/demo.cpp, techniques/find-symbol/demo.cpp)
— single platform (macOS), no revert-safety harness beyond the one revert step
that's intrinsic to the trick, narrated rather than tested edge cases. Say that
plainly before typing: "this is the simplified, type-it-live version — the real
one in the repo handles Linux too, and has a few more checks."
-->

---
layout: two-cols
appendix: true
title: "Live-code: vtable"
---

<div class="cue-tag">live-code · optional</div>

# Live-code: one write, every cat

<div class="lbl">~33 lines, macOS only</div>
<div class="sub" style="margin-top:0.8rem; text-align:left">
Simplified from <span class="mono">vtable-shared-patch</span>: single platform,
one <span class="mono">vm_protect</span> call (no retry chain), no counting
harness. The "a cat made after the patch also barks" proof is narrated, not typed.
</div>

::right::

<div class="code-md two-col-code" style="margin-top:2.5rem">

```bash
clang++ -std=c++17 -O1 \
  vtable-live.cpp -o vtable-live
./vtable-live
```

</div>

<Recording src="casts/live-vtable.cast" />

<!--
File: docs/talks/native-agents/live-code/vtable-live.cpp — compiled and run
this session, verified output: Before "Meow! Meow! Woof!", After "Woof! Woof!
Woof!" (fido unaffected), After revert "Meow! Meow!".
On stage: open the file in an editor with large font, type it top to bottom,
narrate each comment aloud rather than typing it verbatim. The noinline speak()
helper is the one non-obvious line — explain why first: "if I call tom.speak()
directly, the compiler already knows tom is a Cat at compile time and skips the
vtable entirely — this one extra function forces a real virtual call."
FALLBACK: ▶ recording, same as every other demo tonight.
-->

---
layout: two-cols
appendix: true
title: "Live-code: find_symbol"
---

<div class="cue-tag">live-code · optional</div>

# Live-code: find a symbol dlsym can't

<div class="lbl">~44 lines, macOS only</div>
<div class="sub" style="margin-top:0.8rem; text-align:left">
Simplified from <span class="mono">find-symbol</span>: macOS/Mach-O only (the
real demo also handles Linux/ELF, which is most of its extra size), one
hardcoded target (<span class="mono">sprintf</span> — same choice the real
demo makes, so this never needs a JVM running on stage).
</div>

::right::

<div class="code-md two-col-code" style="margin-top:2.5rem">

```bash
clang++ -std=c++17 -O1 find-symbol-live.cpp \
  -o find-symbol-live
./find-symbol-live
```

</div>

<Recording src="casts/live-find-symbol.cast" />

<!--
File: docs/talks/native-agents/live-code/find-symbol-live.cpp — compiled and
run this session, verified output: dlsym and find_symbol addresses match, and
the call through find_symbol's own discovered pointer correctly prints
"3 + 4 = 7".
On stage: "sprintf is a bad example in one sense — dlsym CAN already find it.
I'm using it anyway because it needs no JVM and always works. The REAL target
in this repo is Universe::_collectedHeap — same code, same walk, and dlsym
genuinely returns NULL for that one, every time."
FALLBACK: ▶ recording, same as every other demo tonight.
-->

---
layout: center
title: "Q&A"
---

<div class="statement">Questions?</div>
<div class="sub">stay curious about the thing you think you cannot change</div>

<!--
⏱ 46:30 → 60:00. Roughly 14-15 minutes of genuine buffer — use it for Q&A first, then offer replays of any ▶ recording someone wants to see again, then the audience's earlier pick from the gallery slides if there's still time.
PREDICTED QUESTIONS, with full answers ready:
- "Does this work on other JVMs?" HotSpot only, by design. OpenJ9 has a completely different interpreter architecture and no vtable layout resembling this one — none of these six tricks transfer as-is.
- "Isn't this what -XX:+EnableDynamicAgentLoading is about?" Related but distinct: that flag and JEP 451 govern attaching an agent to an *already-running* JVM later. Every demo tonight used `-agentpath` at JVM startup, which is untouched by any of it.
- "What about control-flow integrity — CFI, CET, BTI?" Those hardware/compiler defenses protect return addresses and indirect *call* targets. A vtable is *data* a program reads before calling through it — writing to that data isn't a CFI violation by any current scheme. The inline trampoline does need `endbr64` landing pads on CET-enabled x86_64 Linux (Ubuntu 26+ default) — covered in `techniques/inline-trampoline`'s README.
- "Why not java.lang.instrument?" It only ever sees bytecode and class-load events — every single seam in this talk (vtables, dispatch tables, Metaspace, raw C++ functions) is invisible from inside that API, structurally, not as a missing feature.
- "Will any of this survive JDK 27?" Identical Code Folding means some vtable slots now alias to the same address — agents detect that ambiguity and either skip the class or disambiguate via a neighboring anchor method, as covered in the ICF slide. Nothing here is hard-coded, so "survive" mostly means "keep re-checking on each new JDK," which the repo's CI already does.
-->
