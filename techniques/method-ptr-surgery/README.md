# method-ptr-surgery

Standalone C++ demo of entry-function pointer surgery — the technique behind
`Method*` `_from_interpreted_entry` / `_i2i_entry` patching in this repository.

## What it demonstrates

A `Method` struct stores an entry-function pointer (`entry_fn`) through which
every caller dispatches. Atomically swapping that pointer redirects all future
calls through a hook without modifying any call site or vtable; the saved
original pointer lets the hook chain to the original and lets the demo revert.

```
struct Method {
    std::atomic<entry_fn_t> entry_fn;   // ← swap this pointer
    int invoke(int arg) { return entry_fn.load()(arg); }
};

Before surgery: entry_fn ──► original_impl(arg)                 → arg * 2
After surgery:  entry_fn ──► hook_entry(arg) → original_impl(arg)
After revert:   entry_fn ──► original_impl(arg)
```

This directly mirrors how the JVM dispatches Java method calls: a `Method*`
object contains `_from_interpreted_entry` and `_i2i_entry` pointers; swapping
them redirects all interpreter dispatches through a stub.

## Build & run

```sh
make run      # builds build/demo and runs it
make check    # prints PASS: method-ptr-surgery
```

## Verified on

macOS aarch64 (Sequoia), Linux x86_64 (Ubuntu 22.04)
