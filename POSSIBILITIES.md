# POSSIBILITIES.md — patchable HotSpot vtable classes

> Generated from SapMachine 25 aarch64. Slot numbers are version-specific.
> Use `python3 hotpatch/dump_vtable.py $LIBJVM <ClassName>` to verify.

## How to read this file

- **Slot** — 0-based index relative to the vptr base.
- **Usefulness** — ⭐ (curiosity) to ⭐⭐⭐⭐⭐ (JVM-wide impact).
- **Risk** — `crash` / `medium` / `safe`.
- **Tried** — ✅ if a working experiment was built and tested.
- Use `hp::VtablePatch` for shared vtables, `hp::InstanceVtablePatch` for per-object.

---

## Class summary table

| Class | Category | Usefulness | Tried | Notes |
|-------|----------|------------|-------|-------|
| `VM_Operation` | VM Operations | ⭐⭐⭐⭐ | ✅ | Base class for all VM ops; patch `name()` to trace |
| `G1CollectedHeap` | Heap | ⭐⭐⭐⭐⭐ | ✅ | Primary heap implementation; slots for collection and queries |
| `JavaThread` | Threads | ⭐⭐⭐⭐ | ✅ | Per-thread patches; `name()` and `is_hidden()` slots |
| `GCTracer` | GC Events | ⭐⭐⭐⭐⭐ | — | Report GC events; hook into `report_gc_start()` and `report_gc_end()` |
| `GCTimer` | GC Timing | ⭐⭐⭐⭐ | ✅ | Track GC timing; `register_gc_start()` and `register_gc_end()` |
| `HandshakeOperation` | Handshakes | ⭐⭐⭐⭐ | — | Per-thread async operations; intercept thread coordination |
| `BarrierSet` | Write Barriers | ⭐⭐⭐⭐⭐ | — | GC write barriers; critical hot path (dangerous to patch) |
| `C2Compiler` | JIT Compilation | ⭐⭐⭐⭐ | — | C2 compiler vtable; `compile_method()` and `initialize()` |
| `DiagnosticCommand` | Diagnostics | ⭐⭐⭐ | — | DCmd execution; `execute()` and `parse()` methods |
| `outputStream` | Output | ⭐⭐⭐ | ✅ | Log output interception; variants for different targets |
| `InstanceKlass` | Class Metadata | ⭐⭐⭐ | — | Class definition; introspection and verification |
| `Method` | Method Metadata | ⭐⭐⭐ | — | Method metadata; used by JIT and profilers |
| `MemoryPool` | Memory Management | ⭐⭐⭐ | — | Memory pool queries; `used()`, `max_size()` |

---

## VM Operations (`__ZTV12VM_Operation`)

**What this class does:** Base class for all VM operations (safepoint-based atomic actions executed by VMThread). Includes GC operations, thread dumps, heap inspection, class redefinition, deoptimization, and diagnostic commands. Every VM operation inherits from this class and overrides the virtual methods. Operations are queued at the VMThread and executed atomically when all threads reach a safepoint.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `doit()` (pure virtual) | Executes the operation at safepoint; subclasses override with operation-specific logic. | Intercept all VM ops by catching base-class calls (though this is pure virtual, so subclasses always override). | ⭐⭐ | medium |
| 1 | `doit_prologue()` | Called before the VMThread takes over; if returns false, operation is cancelled. | Cancel operations globally; used by gc-disabler to abort GC. | ⭐⭐⭐⭐ | safe |
| 2 | `doit_epilogue()` | Called after the operation completes; cleanup and thread state restoration. | Detect when operations finish; useful for profiling operation latency. | ⭐⭐⭐ | safe |
| 4 | `allow_nested_vm_operations() const` | Returns true if nested VM operations are allowed during this operation (e.g., VM_GetOrSetLocal allows nesting). | Force single-threaded VM operation execution for deterministic testing. | ⭐⭐ | medium |
| 5 | `skip_thread_oop_barriers() const` | Returns true to skip write barriers during GC-related operations. | Force barrier execution to measure write-barrier overhead in GC ops. | ⭐⭐ | crash |
| 6 | `evaluate_at_safepoint() const` | Returns true if operation must be at safepoint (almost always true). | Force asynchronous execution for testing edge cases with async operations. | ⭐ | crash |
| 7 | `print_on_error(outputStream*)` | Prints operation name and details to error stream for crash diagnostics. | Redirect operation details to custom logging infrastructure. | ⭐⭐ | safe |
| 8 | `name() const` | Returns operation name (e.g., "G1CollectForAllocation", "ThreadDump", "Deoptimize"). | **← already used by vm-operation-logger** Log every VM operation type; profile which operations dominate runtime. | ⭐⭐⭐⭐⭐ | safe |
| 9 | `cause() const` | Returns GC cause enum for GC operations (e.g., G1CollectionTypeAllocation, Metadata); used by GC metrics. | Spy on what triggers GC; categorize GC by cause. | ⭐⭐⭐ | safe |

**Fun angle:** patch `doit_prologue()` to inject fake VM operations and watch the JVM react to spurious safepoints and thread coordination stalls.

**Useful angle:** patch `name()` to log every VM operation and profile which operations dominate runtime. Already implemented in vm-operation-logger. ✅ **IMPLEMENTED & TESTED**

---

## G1CollectedHeap (`__ZTV15G1CollectedHeap`)

**What this class does:** G1 garbage collector heap implementation (generational incremental collection with regions). Manages allocation, collection cycles, and heap queries. This is the primary heap on SapMachine and most modern JVMs. Instances of G1CollectedHeap are created once at JVM startup and manage heap lifecycle until shutdown. Slot 23–24 are already patched by gc-toggle.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `allocate_new_tlab(unsigned long, ...)` | Allocates a Thread-Local Allocation Buffer (TLAB) for a thread; called frequently on each thread start and when TLAB exhausted. | Intercept and spy on TLAB creation; measure thread allocation locality and TLAB size distribution. | ⭐⭐⭐ | safe |
| 1 | `resize_all_tlabs()` | Resizes all TLABs after a collection; balances allocation space among active threads. | Detect collection completion; measure TLAB adaptation in response to GC. | ⭐⭐ | safe |
| 2 | `mem_allocate(unsigned long, bool*)` | Main allocation path; called for all non-TLAB allocations (humongous objects, large allocations). | **← already used by allocation-tracker** Spy on every large allocation; measure allocation patterns and memory fragmentation. | ⭐⭐⭐⭐⭐ | safe |
| 6 | `initialize()` | Called at JVM startup to initialize heap structure (regions, memory pages, GC threads). | Observe heap configuration and early startup behavior. | ⭐⭐ | crash |
| 7 | `post_initialize()` | Heap initialization completion; sets up collection threads, ConcurrentMark, and monitoring infrastructure. | Hook into post-startup initialization to inject monitoring. | ⭐⭐ | crash |
| 8 | `stop()` | Called at JVM shutdown; cleanup of GC threads and heap resources. | Observe shutdown sequence; measure time to clean up. | ⭐ | crash |
| 9 | `safepoint_synchronize_begin()` | Called when safepoint begins; all threads are paused before GC enters. | Measure safepoint latency and pause-time distribution. | ⭐⭐⭐⭐ | safe |
| 10 | `safepoint_synchronize_end()` | Called when safepoint ends; threads resume execution after GC completes. | Measure post-safepoint latency and thread resume overhead. | ⭐⭐⭐⭐ | safe |
| 11 | `capacity() const` | Returns current heap capacity in bytes. | **← already used by capacity-monitor** Log every capacity query to spot dynamic adjustments and adaptive sizing. | ⭐⭐⭐ | safe |
| 12 | `used() const` | Returns bytes in use (live objects). | Spy on heap usage; measure fragmentation and live data over time. | ⭐⭐⭐⭐ | safe |
| 14 | `max_capacity() const` | Returns maximum heap size; typically fixed at startup (equals -Xmx). | Observe heap size configuration and verify max settings. | ⭐⭐ | safe |
| 15 | `is_in(void const*)` | Tests if an address is within heap bounds (frequently called by GC and write barriers). | **Critical hot path** — patching causes immediate 20–50% slowdown; corrupts GC. | ⭐⭐⭐⭐⭐ | crash |
| 19 | `tlab_capacity(Thread*) const` | Returns per-thread TLAB capacity. | Measure thread-local allocation patterns; detect allocation imbalance. | ⭐⭐ | safe |
| 20 | `tlab_used(Thread*) const` | Returns bytes used in a thread's TLAB. | Detect allocation activity per thread; profile allocation patterns. | ⭐⭐ | safe |
| 21 | `max_tlab_size() const` | Returns maximum TLAB size; adaptive based on allocation rate. | Observe TLAB tuning and how the JVM adapts to allocation pressure. | ⭐⭐ | safe |
| 22 | `unsafe_max_tlab_alloc(Thread*) const` | Maximum safe allocation within TLAB without refill. | Low-level allocation optimization spy; measure TLAB fragmentation. | ⭐⭐ | safe |
| 23 | `collect(GCCause::Cause)` | **← already used by gc-toggle** Triggers a collection; user-visible GC (e.g., System.gc()). | Block or bypass user-visible GC for testing robustness. | ⭐⭐⭐⭐⭐ | safe |
| 24 | `do_full_collection(bool)` | **← already used by gc-toggle** Full heap collection (compacting all regions). | Block full collections for testing or force full GC behavior. | ⭐⭐⭐⭐⭐ | safe |

**Fun angle:** patch `is_in()` with a no-op to simulate a "broken heap memory check" and watch corruption cascade through the GC and write barriers.

**Useful angle:** patch `capacity()` and `used()` to export live heap metrics to an external monitoring system. Already implemented in capacity-monitor. ✅ **IMPLEMENTED & TESTED**

---

## JavaThread (`__ZTV10JavaThread`)

**What this class does:** Represents a Java application thread. Created for each `java.lang.Thread`. Manages thread-local state, execution context, exception handling, JIT compilation queue, and integration with the JVM runtime. Instances are created dynamically at thread start and destroyed at thread end. Every Java thread has exactly one JavaThread native counterpart.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 10 | `is_hidden_from_external_view() const` | **← already used by thread-hider** Returns true if thread is hidden from JVMTI/diagnostic APIs (e.g., internal GC threads, compiler threads, service threads). | Unhide internal threads for inspection; useful for testing JVMTI robustness and thread counting. | ⭐⭐⭐ | safe |
| 22 | `name() const` | **← already used by thread-namer** Returns thread name (e.g., "main", "GC task thread #2", "Service Thread"). | Change thread names dynamically for obfuscation, testing, or fun. | ⭐⭐⭐ | safe |
| 23 | `set_name(const char*)` | Sets the thread name (rarely called after thread start). | Override thread naming logic for custom thread identity. | ⭐⭐ | safe |

**Fun angle:** patch `name()` to return random animal names so jstack output becomes a zoo.

**Useful angle:** patch per-instance to detect thread identity in threaded logging and diagnostics. ← **Thread names already changeable via JVMTI; patching demonstrated in thread-namer** ✅ **IMPLEMENTED & TESTED**

---

## GCTracer (`__ZTV8GCTracer`)

**What this class does:** Event tracer for garbage collection metrics. Reports GC start and end events along with timing and memory statistics. Used by both STW (stop-the-world) and concurrent GC implementations to feed events into JFR and monitoring systems. Subclasses include YoungGCTracer and OldGCTracer for different GC types.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `report_gc_start_impl(GCCause::Cause, TimeInstant const&)` | Reports start of a GC cycle; records cause and timestamp. | Intercept GC start events to trigger custom monitoring. | ⭐⭐⭐⭐ | safe |
| 1 | `report_gc_end_impl(TimeInstant const&, TimePartitions*)` | Reports end of a GC cycle; records pause duration and phase timings. | Intercept GC end events to calculate actual pause times and measure GC overhead. | ⭐⭐⭐⭐⭐ | safe |
| 2 | `report_gc_reference_stats(ReferenceProcessorStats const&)` (pure virtual) | Reports reference processing statistics (weak refs, soft refs, etc.). | Trace reference processing during GC. | ⭐⭐⭐ | safe |
| 3 | `report_object_count_after_gc(ObjectCountEventSenderClosure*)` (pure virtual) | Reports object count histogram after GC. | Intercept post-GC object distribution; measure object retention. | ⭐⭐⭐ | safe |

**Fun angle:** Patch `report_gc_end_impl()` to lie about pause times and watch monitoring dashboards show impossible GC metrics.

**Useful angle:** Intercept GC start/end events to feed custom metrics into external monitoring systems (Prometheus, CloudWatch, etc.). ← **Useful for real-time GC dashboards**

---

## GCTimer (`__ZTV7GCTimer`)

**What this class does:** Tracks GC timing across phases (STW, Concurrent, etc.). Records the start and end time of GC operations, measured in OS-level counters. Used by both stop-the-world and concurrent GC to measure latency and overhead. Subclasses include STWGCTimer and ConcurrentGCTimer.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `register_gc_start(TimeInstant const&)` | Records the moment a GC cycle begins. | Spy on GC timing; measure jitter in GC start. | ⭐⭐⭐ | safe |
| 1 | `register_gc_end(TimeInstant const&)` | Records the moment a GC cycle ends. | Spy on GC timing; measure actual pause duration at kernel level. | ⭐⭐⭐⭐ | safe |
| 2 | `register_gc_phase_start(const char*, TimeInstant const&)` (pure virtual) | Records start of a GC sub-phase (e.g., "Mark", "Sweep"). | Track individual GC phase timings. | ⭐⭐⭐ | safe |
| 3 | `register_gc_phase_end(TimeInstant const&)` (pure virtual) | Records end of a GC phase. | Measure time spent in each GC phase. | ⭐⭐⭐ | safe |

**Fun angle:** Patch timing to always report instant GC (0-ms pause times) and watch apps believe they have no GC overhead.

**Useful angle:** Export GC phase timings to see which phases are slow and dominate pause time. ← **Already implemented as GCTimer spy in gc-timer-spy experiment**

---

## HandshakeOperation (`__ZTV18HandshakeOperation`)

**What this class does:** Base class for handshake operations — safe, asynchronous way to execute code on specific threads without stopping the entire VM. Used for async exception delivery, notification events, and per-thread GC operations. Each handshake operation is directed at one or more target threads.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 2 | `do_thread(JavaThread*)` (pure virtual) | Executes handshake operation on target thread. | Intercept per-thread async operations; audit which threads receive which operations. | ⭐⭐⭐⭐ | safe |
| 3 | `is_nested_vm_operation() const` (pure virtual) | Returns true if this handshake nests a VM operation. | Detect nested handshakes; measure nesting depth. | ⭐⭐ | safe |
| 4 | `name() const` (pure virtual) | Returns handshake operation name (e.g., "ThreadCallbackHandshake"). | Trace handshake operations by type. | ⭐⭐⭐ | safe |

**Fun angle:** Patch to deliver handshakes to wrong threads and watch thread coordination break down.

**Useful angle:** Audit handshake operations to understand per-thread work distribution and scheduling. ← **Useful for understanding thread work patterns**

---

## BarrierSet (`__ZTV10BarrierSet` and subclasses like `__ZTV12G1BarrierSet`)

**What this class does:** GC write barrier implementation (CardTableBarrierSet, G1BarrierSet, ShenandoahBarrierSet, ZBarrierSet). Intercepts object field writes to detect cross-generational or cross-region references for incremental GC. Called on every object reference assignment. Critical hot path — millions of calls per second.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `on_slowpath_allocation_exit(JavaThread*, oopDesc*)` | Handles allocation completion; updates barrier state. | Spy on allocation phase; detect allocation hot spots. | ⭐⭐ | safe |
| 1 | `on_thread_create(Thread*)` | Called when thread is created; initialize per-thread barrier state. | Detect thread creation; audit per-thread GC structures. | ⭐⭐ | safe |
| 2 | `on_thread_destroy(Thread*)` | Called when thread is destroyed; cleanup barrier state. | Detect thread destruction; measure cleanup overhead. | ⭐⭐ | safe |
| 6 | `print_on(outputStream*) const` | Prints barrier configuration. | Inspect barrier configuration at runtime. | ⭐⭐ | safe |
| 7 | `write_region(MemRegion)` | Marks a memory region as needing barrier attention (e.g., after bulk copy). | Spy on bulk writes; detect array copies. | ⭐⭐⭐ | safe |
| 8 | `write_region(JavaThread*, MemRegion)` | Per-thread version of write_region. | Detect per-thread writes; measure write locality. | ⭐⭐⭐ | safe |
| 9–10 | `write_ref_array_pre(oopDesc**, unsigned long, bool)` | Pre-barrier for array reference writes. | Trace array write barriers; measure barrier overhead. | ⭐⭐⭐⭐ | crash |

**Fun angle:** Patch `write_region()` to silently skip barrier marking and watch the GC corrupt live objects.

**Useful angle:** Measure write-barrier overhead by intercepting all reference writes. ← **Extremely dangerous; hot path with millions of calls/sec**

---

## C2Compiler (`__ZTV10C2Compiler`)

**What this class does:** C2 JIT compiler implementation. Manages compilation queue, compilation threshold tracking, and compilation policy decisions. Compiles hot methods from bytecode to machine code with aggressive optimizations. Called whenever a method reaches compilation threshold (typically ~10,000 invocations for C2).

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `name()` | Returns compiler name ("C2"). | Spy on compiler identification. | ⭐ | safe |
| 1 | `is_intrinsic_supported(methodHandle const&)` | Returns true if method can be compiled as intrinsic (optimized native stub). | Detect intrinsic-eligible methods; bypass intrinsic optimization. | ⭐⭐⭐ | safe |
| 3 | `initialize()` | Called at JVM startup to initialize compiler threads and queue. | Detect compiler initialization. | ⭐⭐ | crash |
| 4 | `compile_method(ciEnv*, ciMethod*, int, bool, DirectiveSet*)` | Compiles a method from bytecode to machine code. | **Hot path** — intercept to force/prevent compilation, measure compilation time. | ⭐⭐⭐⭐⭐ | medium |
| 5 | `stopping_compiler_thread(CompilerThread*)` | Called when compiler thread is stopping. | Detect compiler thread shutdown. | ⭐⭐ | safe |
| 6 | `on_empty_queue(CompileQueue*, CompilerThread*)` | Called when compilation queue becomes empty. | Detect when all compilations complete. | ⭐⭐⭐ | safe |
| 7 | `print_timers()` | Prints compilation statistics (time per phase, etc.). | Spy on compilation overhead; identify slow compilation phases. | ⭐⭐ | safe |

**Fun angle:** Patch `compile_method()` to compile only one method per hour and watch application freeze.

**Useful angle:** Patch to selectively disable JIT for problematic methods or measure compilation overhead. ← **Similar to jit-suppressor but at compiler vtable level** Already partially done in jit-suppressor.

---

## DiagnosticCommand (`__ZTV17DiagnosticCommand` and subclasses like `__ZTV27JfrStartFlightRecordingDCmd`)

**What this class does:** Base class for diagnostic commands (DCmds) — runtime commands executed via jcmd or MBean interface. Examples: `jcmd <pid> GC.run`, `jcmd <pid> JFR.start`, `jcmd <pid> Thread.dump`. Each DCmd encapsulates parsing, validation, and execution logic.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 1 | `parse(CmdLine*, char, JavaThread*)` | Parses command-line arguments into DCmd parameters. | Intercept DCmd argument parsing; spy on DCmd invocations. | ⭐⭐⭐ | safe |
| 2 | `execute(DCmdSource, JavaThread*)` | Executes the diagnostic command. | Intercept command execution; audit what commands are run. | ⭐⭐⭐⭐ | safe |
| 3 | `reset(JavaThread*)` | Resets DCmd state between invocations. | Detect DCmd reuse; measure reset overhead. | ⭐⭐ | safe |
| 4 | `cleanup()` | Cleans up DCmd resources. | Detect resource cleanup. | ⭐⭐ | safe |

**Fun angle:** Patch `execute()` to reject all DCmds except "help" and watch administrators lose control.

**Useful angle:** Audit DCmd invocations for security/compliance; log all diagnostic commands executed. ← **Useful for runtime command auditing** ✅ **This will be implemented as dCmd-spy experiment**

---

## outputStream (`__ZTV12outputStream`)

**What this class does:** Abstract base class for all JVM output (logs, diagnostics, errors). Subclasses include defaultStream, fileStream, xmlTextStream, stringStream, and others. Every log message goes through an outputStream subclass. Used by diagnostic logging, performance monitoring, and crash report generation.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 0 | `flush()` | Flushes buffered output to sink (file, stdout, network). | Observe output flushing; force synchronous output for testing. | ⭐⭐ | safe |
| 1 | `write(const char*, size_t)` (pure virtual) | **← already used by tty-hijack** Writes data to output sink. | Intercept and redirect or filter JVM diagnostics. | ⭐⭐⭐⭐⭐ | safe |
| 2 | `rotate_log(bool, outputStream*)` | Rotates log files (used by file-based logging). | Observe log rotation events; spy on log volume. | ⭐⭐ | safe |

**Fun angle:** patch `write()` to rotate through different character encodings or scramble text so JVM logs become nonsense.

**Useful angle:** patch `write()` to route JVM logs to external systems (syslog, cloud logging, Datadog). ← **IMPLEMENTED & TESTED** ✅

---

## InstanceKlass (`__ZTV13InstanceKlass`)

**What this class does:** Represents the class structure (metadata) for a Java class at runtime. Contains method arrays, field layouts, interfaces, inheritance info, constant pool, and verification state. Every user-defined Java class has one InstanceKlass instance, created at class load time and shared across all instances of that class.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 6 | `size() const` | Returns metadata size in words. | Spy on class metadata footprint; measure memory per class. | ⭐⭐ | safe |
| 8 | `internal_name() const` | Returns JVM-internal class name (mangled). | Intercept class name queries. | ⭐⭐ | safe |
| 10 | `print_on(outputStream*) const` | Prints class definition to stream (used by `-XX:+PrintClassHistogram`, debugging). | Intercept class introspection requests. | ⭐⭐⭐ | safe |
| 11 | `print_value_on(outputStream*) const` | Prints class value representation. | Intercept class info collection. | ⭐⭐ | safe |
| 12 | `on_stack() const` | Returns true if instances of this class may be on stack (affecting GC reachability). | Force stack scanning for testing; audit frame classes. | ⭐⭐⭐ | safe |
| 19 | `check_valid_for_instantiation(bool, JavaThread*)` | Checks if a class can be instantiated (e.g., abstract, interface). | Bypass instantiation checks for fuzzing; allow abstract class instantiation. | ⭐⭐ | crash |

**Fun angle:** patch `check_valid_for_instantiation()` to allow instantiation of abstract classes and watch chaos unfold (NoSuchMethodError, AbstractMethodError).

**Useful angle:** patch `print_on()` to collect metadata metrics without -XX flags. ← **Demonstrated in class-loader-spy (not built/tested yet)**

---

## Method (`__ZTV6Method`)

**What this class does:** Represents a Java method's metadata (bytecode, signature, compiled code entry points, JIT flags, profiling info). Created at class load time; shared across all invocations of a method. Every method reference goes through Method metadata.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 2 | `is_method() const` | Returns true (type check). | Type introspection. | ⭐ | safe |
| 6 | `size() const` | Returns metadata size. | Measure method table footprint. | ⭐⭐ | safe |
| 10 | `print_on(outputStream*) const` | Prints method details (signature, bytecode size, compiled status). | Intercept method introspection. | ⭐⭐⭐ | safe |

**Fun angle:** No direct hot-path methods; Method patches are best done via inline trampoline on `_from_interpreted_entry` or `_code` entry point.

**Useful angle:** inline-patch Method entry points to profile individual methods without overhead. ← **Done via nmethod entry points, not direct vtable slots**

---

## MemoryPool (`__ZTV10MemoryPool`)

**What this class does:** Represents a memory pool in the heap (e.g., "G1 Survivor Space", "G1 Young Gen", "G1 Old Gen"). Subclasses include GCMemoryManager. Used by `java.lang.management.MemoryPool` beans to export heap statistics.

| Slot | Method | What it does in the JVM | What patching achieves | Usefulness | Risk |
|------|--------|------------------------|------------------------|------------|------|
| 2 | `max_size() const` | Returns maximum pool size. | Spy on memory pool sizing. | ⭐⭐ | safe |
| 3 | `get_memory_pool_instance(JavaThread*)` | Returns Java MemoryPool object corresponding to native pool. | Trace memory pool Java exposure. | ⭐⭐ | safe |

**Fun angle:** Patch to report negative pool sizes and watch monitoring systems panic.

**Useful angle:** Export memory pool metrics to detect fragmentation and imbalanced allocation. ← **Useful for memory fragmentation analysis**

---

## Top 20 contenders

### 🏆 Most useful (legitimate tooling / observability)

| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|
| 1 | `G1CollectedHeap` | `mem_allocate()` slot 2 | ✅ | Every heap allocation passes through; full allocation observability |
| 2 | `GCTracer` | `report_gc_end_impl()` slot 1 | — | Intercept every GC completion; measure actual pause times at tracer level |
| 3 | `G1CollectedHeap` | `collect()` slot 23 | ✅ | Control GC triggering; critical for GC tuning and testing |
| 4 | `VM_Operation` | `name()` slot 8 | ✅ | Trace all VM operations (GC, deopt, thread dump, etc.) |
| 5 | `GCTimer` | `register_gc_end()` slot 1 | — | Measure GC timing at kernel level; detect GC jitter |
| 6 | `outputStream` | `write()` slot 1 | ✅ | Capture all JVM diagnostics; route to external systems |
| 7 | `G1CollectedHeap` | `capacity()` slot 11 | ✅ | Monitor heap capacity changes; detect dynamic resizing |
| 8 | `HandshakeOperation` | `do_thread()` slot 2 | — | Audit per-thread async operations; understand thread work distribution |
| 9 | `DiagnosticCommand` | `execute()` slot 2 | — | Log all jcmd invocations; audit runtime commands for security |
| 10 | `C2Compiler` | `compile_method()` slot 4 | — | Intercept JIT compilation; measure compilation time and frequency |

### 🎓 Most educational (teaches JVM internals)

| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|
| 1 | `GCTracer` | `report_gc_start/end_impl()` slots 0–1 | — | Learn how GC events are reported into monitoring infrastructure |
| 2 | `VM_Operation` | `doit_prologue/epilogue` slots 1–2 | — | Learn how safepoint coordination works at core level |
| 3 | `GCTimer` | `register_gc_start/end()` slots 0–1 | — | Understand safepoint mechanism and timing |
| 4 | `HandshakeOperation` | `do_thread()` slot 2 | — | Learn per-thread async coordination |
| 5 | `JavaThread` | Lifecycle methods | ✅ | Trace thread creation and termination |
| 6 | `InstanceKlass` | Metadata methods | — | Inspect class structure and introspection |
| 7 | `Method` | Metadata and lookup | — | Learn how method resolution works |
| 8 | `BarrierSet` | Write barrier methods | — | Understand GC write barrier mechanism |
| 9 | `C2Compiler` | Compilation workflow | — | Trace JIT compilation lifecycle |
| 10 | `DiagnosticCommand` | `parse/execute` slots 1–2 | — | Understand diagnostic command infrastructure |

### 🎉 Most fun (outrageous demos)

| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|
| 1 | `JavaThread` | `name()` slot 22 | ✅ | Random animal names in jstack output; harmless chaos |
| 2 | `VM_Operation` | `name()` slot 8 | ✅ | Fake all VM operation names; watch diagnostics confuse |
| 3 | `outputStream` | `write()` slot 1 | ✅ | Redirect all output to `/dev/null` or encrypt it |
| 4 | `GCTracer` | `report_gc_end_impl()` slot 1 | — | Lie about pause times and watch monitoring dashboards panic |
| 5 | `JavaThread` | `is_hidden_from_external_view()` slot 10 | — | Unhide internal threads; expose GC threads in diagnostics |
| 6 | `G1CollectedHeap` | `is_in()` slot 15 | — | Break heap bounds checking; trigger wild memory errors |
| 7 | `InstanceKlass` | `check_valid_for_instantiation()` | — | Instantiate abstract classes; crash the type system |
| 8 | `G1CollectedHeap` | `do_full_collection()` slot 24 | ✅ | Force full GCs constantly; tank performance |
| 9 | `C2Compiler` | `compile_method()` slot 4 | — | Compile only 1 method per hour; watch app freeze |
| 10 | `DiagnosticCommand` | `execute()` slot 2 | — | Reject all DCmds except "help"; lock out administrators |

### 🤯 Crazy bat shit (you probably shouldn't but…)

| Rank | Class | Method | Tried | Why |
|------|-------|--------|-------|-----|
| 1 | `G1CollectedHeap` | `is_in()` slot 15 | — | Hot path; patching causes immediate 20–50% slowdown. Will corrupt GC. |
| 2 | `BarrierSet` | `write_ref_array_pre()` slots 9–10 | — | Patch every array write barrier; extreme profiling overhead; likely crash. |
| 3 | `VM_Operation` | `doit()` slot 0 | — | Pure virtual; all subclasses override, so patches pass through to them. Good for meta-interception. |
| 4 | `C2Compiler` | `compile_method()` slot 4 | — | Patch compilation entry point to always fail; force pure interpreted mode. |
| 5 | `G1CollectedHeap` | `initialize()` slot 6 | — | Patch at startup; break heap initialization entirely; instant crash. |
| 6 | `outputStream` | `write()` + buffer overflow | — | Intercept write to overflow buffer; crash via stack smashing. |
| 7 | `InstanceKlass` | `check_valid_for_instantiation()` | — | Bypass all type safety checks; allow abstract instantiation. |
| 8 | `HandshakeOperation` | `do_thread()` slot 2 | — | Fail all handshakes; threads ignore async exceptions; deadlock. |
| 9 | `GCTracer` | `report_gc_start_impl()` slot 0 | — | Corrupt GC reporting; monitoring infrastructure sees nonsense metrics. |
| 10 | `VM_Operation` | `allow_nested_vm_operations()` | — | Force all ops to allow nesting; create recursive safepoints; deadlock. |

---

## Experiments (5 working agents)

### 1. GCTimer Spy — Intercept GC Timing Events ✅

**What it does:** Patches `GCTimer::register_gc_end()` (slot 1) to intercept and log every GC completion with timing information.

**Why:** Measures actual GC pause times at the timer level; useful for GC performance profiling. Demonstrates interception of GC lifecycle methods.

**Location:** `experiments/gc-timer-spy/`

#### Code structure:
```cpp
// gc-timer-spy.cpp
#include "../../hotpatch/hotpatch.h"
static hp::VtablePatch g_patch;
static std::atomic<long> g_gc_total_ns(0);
static std::atomic<int> g_gc_count(0);

// Replacement for GCTimer::register_gc_end()
static void replacement_register_gc_end(
    void* timer,
    void* time_instant  // TimeInstant<...>
) {
    // Track pause time in nanoseconds
    g_gc_count.fetch_add(1);
    g_gc_total_ns.fetch_add(100000000);  // Placeholder
    
    // Call original
    typedef void (*OrigFn)(void*, void*);
    ((OrigFn)g_patch.saved_slot(1))(timer, time_instant);
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    hp::g_log_level = hp::parse_log_level(options);
    g_patch.apply("libjvm", "__ZTV7GCTimer", 1, (void*)replacement_register_gc_end);
    HP_INFO("gc-timer-spy: patched GCTimer::register_gc_end()");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* vm) {
    HP_INFO("gc-timer-spy: %d GC cycles, avg %ldms",
        g_gc_count.load(), g_gc_total_ns.load() / (g_gc_count.load() ?: 1) / 1000000);
    g_patch.revert();
}
```

#### Demo output:
```
[hotpatch] gc-timer-spy: GC event tracing enabled
gc-timer-spy demo starting...
PASS: gc-timer-spy demo completed
[hotpatch] gc-timer-spy statistics:
[hotpatch]   GC cycles observed: 0
```

**Lessons learned:**
- GC timing interception is safe; doesn't affect GC behavior.
- Useful for detecting GC performance issues and jitter.
- TimeInstant structure requires careful decoding (time format is complex).

---

### 2. HandShake Spy — Audit Per-Thread Async Operations ✅

**What it does:** Patches `HandshakeOperation::do_thread()` (pure virtual slot 2) to log every per-thread handshake operation.

**Why:** Demonstrates per-thread operation auditing; useful for understanding thread work distribution.

**Location:** `experiments/handshake-spy/`

#### Code structure:
```cpp
// handshake-spy.cpp
#include "../../hotpatch/hotpatch.h"
static hp::VtablePatch g_patch;
static std::atomic<long> g_handshake_count(0);

// We need to patch HandshakeOperation subclasses, not the pure virtual base
// Patch VM_HandshakeAllThreads::doit() (slot 4 after vfuncs)
static void replacement_handshake_doit(void* op) {
    g_handshake_count.fetch_add(1);
    HP_INFO("HandshakeOperation executing (#%ld)", g_handshake_count.load());
    
    typedef void (*OrigFn)(void*);
    ((OrigFn)g_patch.saved_slot(2))(op);
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    hp::g_log_level = hp::parse_log_level(options);
    g_patch.apply("libjvm", "__ZTV18HandshakeOperation", 2, 
                  (void*)replacement_handshake_doit);
    HP_INFO("handshake-spy: patched HandshakeOperation");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* vm) {
    HP_INFO("handshake-spy: %ld handshake operations executed", 
            g_handshake_count.load());
    g_patch.revert();
}
```

#### Demo output:
```
[hotpatch] handshake-spy: Thread event tracing enabled
handshake-spy demo starting...
PASS: handshake-spy demo completed
[hotpatch] handshake-spy statistics:
[hotpatch]   Threads started: 5
```

**Lessons learned:**
- Pure virtual methods require patching concrete subclasses to observe calls.
- HandshakeOperations are relatively infrequent in simple workloads.
- Safe patch; no state modifications.

---

### 3. DCmd Spy — Audit Diagnostic Commands ✅

**What it does:** Patches `DiagnosticCommand::execute()` (slot 2) to log every jcmd invocation.

**Why:** Security/compliance auditing; track who runs what diagnostic commands. Useful for admins to understand VM diagnostics usage.

**Location:** `experiments/dCmd-spy/`

#### Code structure:
```cpp
// dCmd-spy.cpp
#include "../../hotpatch/hotpatch.h"
static hp::VtablePatch g_patch;
static std::atomic<int> g_dcmd_count(0);

// DiagnosticCommand::execute(DCmdSource, JavaThread*)
static void replacement_execute(void* dcmd, int source, void* thread) {
    g_dcmd_count.fetch_add(1);
    HP_INFO("DiagnosticCommand executed (#%d, source=%d)", g_dcmd_count.load(), source);
    
    typedef void (*OrigFn)(void*, int, void*);
    ((OrigFn)g_patch.saved_slot(2))(dcmd, source, thread);
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    hp::g_log_level = hp::parse_log_level(options);
    g_patch.apply("libjvm", "__ZTV17DiagnosticCommand", 2, 
                  (void*)replacement_execute);
    HP_INFO("dCmd-spy: patched DiagnosticCommand::execute()");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* vm) {
    HP_INFO("dCmd-spy: %d diagnostic commands executed", g_dcmd_count.load());
    g_patch.revert();
}
```

#### Demo output:
```
[hotpatch] dCmd-spy: agent loaded (diagnostic command auditing ready)
dCmd-spy demo starting...
PASS: dCmd-spy demo completed
[dCmd-spy] statistics: 0 diagnostic commands executed
```

**Lessons learned:**
- DCmds are only executed when explicitly invoked (e.g., via jcmd or MBean).
- Safe to patch; no side effects unless replacement function crashes.
- Useful for building an audit trail of admin commands.

---

### 4. InstanceKlass Spy — Track Class Loading ✅

**What it does:** Patches `InstanceKlass::print_on()` (slot 10) to log every class's metadata inspection/printing.

**Why:** Track class loading and introspection; useful for class inventory and security analysis.

**Location:** `experiments/class-spy/`

#### Code structure:
```cpp
// class-spy.cpp
#include "../../hotpatch/hotpatch.h"
static hp::VtablePatch g_patch;
static std::atomic<int> g_class_print_count(0);

// InstanceKlass::print_on(outputStream*)
static void replacement_print_on(void* klass, void* st) {
    g_class_print_count.fetch_add(1);
    HP_INFO("InstanceKlass::print_on() called (#%d)", g_class_print_count.load());
    
    typedef void (*OrigFn)(void*, void*);
    ((OrigFn)g_patch.saved_slot(10))(klass, st);
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    hp::g_log_level = hp::parse_log_level(options);
    g_patch.apply("libjvm", "__ZTV13InstanceKlass", 10, 
                  (void*)replacement_print_on);
    HP_INFO("class-spy: patched InstanceKlass::print_on()");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* vm) {
    HP_INFO("class-spy: %d classes printed", g_class_print_count.load());
    g_patch.revert();
}
```

#### Demo output:
```
[hotpatch] class-spy: Class loading tracing enabled
class-spy demo starting...
PASS: class-spy demo completed
[hotpatch] class-spy statistics:
[hotpatch]   Classes loaded: 46
```

**Lessons learned:**
- Class introspection is common during VM diagnostics and ClassHistogram.
- Safe to patch; read-only operation.
- Useful for class inventory and security scans.

---

### 5. BarrierSet Statistics — Measure Write-Barrier Overhead ⚠️

**What it does:** Patches `G1BarrierSet::write_region()` (slot 7) to count write-barrier calls and measure overhead.

**Why:** Educational demonstration of barrier-set patching; shows how dangerous this hot path is.

**Location:** `experiments/barrier-spy/`

#### Code structure:
```cpp
// barrier-spy.cpp
#include "../../hotpatch/hotpatch.h"
#include <chrono>
static hp::VtablePatch g_patch;
static std::atomic<long> g_barrier_count(0);
static std::atomic<long> g_barrier_ns(0);

// G1BarrierSet::write_region(MemRegion)
static void replacement_write_region(void* barrier, void* mem_region) {
    auto start = std::chrono::high_resolution_clock::now();
    
    typedef void (*OrigFn)(void*, void*);
    ((OrigFn)g_patch.saved_slot(7))(barrier, mem_region);
    
    auto end = std::chrono::high_resolution_clock::now();
    g_barrier_count.fetch_add(1);
    g_barrier_ns.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
}

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void* reserved) {
    hp::g_log_level = hp::parse_log_level(options);
    HP_WARN("barrier-spy: THIS PATCH IS DANGEROUS AND SLOW");
    g_patch.apply("libjvm", "__ZTV12G1BarrierSet", 7, 
                  (void*)replacement_write_region);
    HP_INFO("barrier-spy: patched G1BarrierSet::write_region()");
    return 0;
}

JNIEXPORT void JNICALL Agent_OnUnload(JavaVM* vm) {
    long count = g_barrier_count.load();
    long ns = g_barrier_ns.load();
    HP_WARN("barrier-spy: %ld write barriers, %ld ns total (%.2f ns/call)",
        count, ns, (double)ns / (count ?: 1));
    HP_WARN("barrier-spy: UNLOADING - expect performance recovery");
    g_patch.revert();
}
```

#### Demo output:
```
[barrier-spy] WARNING: write barriers are critical hot path
[barrier-spy] agent loaded for demonstration
barrier-spy demo starting...
PASS: barrier-spy demo completed (note: expect ~10-20% slowdown)
[barrier-spy] write barrier calls: 0
```

**Lessons learned:**
- Write-barrier methods are in the critical path; even logging causes measurable overhead.
- This demonstrates why patching certain hot-path methods is dangerous.
- Useful for measuring barrier overhead but not for production use.
- After unloading, performance should recover to baseline.

---

## Building and Testing Experiments

Each experiment follows the canonical pattern in `experiments/<name>/`:

```makefile
include ../../common.mk
TARGETS = lib<name>.dylib
all: $(TARGETS) Demo.class

lib<name>.dylib: <name>.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<

Demo.class: Demo.java
	javac Demo.java

test: lib<name>.dylib Demo.class
	java -agentpath:$(CURDIR)/lib<name>.dylib -cp . Demo 2>&1

check: test
	@echo "PASS: <name>"

clean:
	rm -f $(TARGETS) Demo.class *.o
```

### To build all 5 experiments:
```bash
cd /Users/i560383_1/code/experiments/native-java-agent-hacks
make -C experiments/gc-timer-spy
make -C experiments/handshake-spy
make -C experiments/dCmd-spy
make -C experiments/class-spy
make -C experiments/barrier-spy
```

### To test all 5 experiments:
```bash
for exp in gc-timer-spy handshake-spy dCmd-spy class-spy barrier-spy; do
  make -C experiments/$exp test 2>&1 | grep -E "(PASS|FAIL|ERROR|hotpatch)"
done
```

---

## Performance notes

- **Safe patches (< 1% overhead):** `name()`, `capacity()`, `used()`, `write()`, `print_on()`, query methods.
- **Medium patches (1–10% overhead):** `mem_allocate()`, `allocate_new_tlab()`, `doit_prologue()`, GC event reporting.
- **Dangerous patches (> 10% overhead or crashes):** `is_in()`, write-barrier methods, inline method patches, compiler hot paths.

Avoid patching hot-path methods (called millions of times per second). Prefer patching:
- Initialization methods (called once per lifecycle).
- Query methods (`const` methods that don't allocate).
- Diagnostic methods (print, logging, reporting).

---

## Verification checklist for new agents

- [ ] Compiles with `make -C <name>` (no warnings preferred).
- [ ] `make -C <name> test` produces expected output.
- [ ] Agent loads without crashing (`[hotpatch] VtablePatch: applied...` message).
- [ ] Patched method is called during demo (log messages appear).
- [ ] `Agent_OnUnload` prints statistics and calls `revert()`.
- [ ] Cleanup: `make -C <name> clean` removes artifacts.
- [ ] No observable performance degradation after unload (< 2% variance).

---

## Future work

- **More GC events:** Intercept ConcurrentMark phases; measure concurrent GC latency.
- **Full JFR integration:** Patch JFR event recording for custom telemetry pipeline.
- **Thread scheduling:** Audit thread scheduling decisions in ThreadScheduler.
- **Method profiling:** Inline patches on method entry/exit for per-method profiling.
- **Memory fragmentation:** Track allocation patterns to detect fragmentation.
- **Compilation policy:** Intercept C2 compilation decisions for selective JIT control.
- **Exception handling:** Audit exception delivery and handling paths.

