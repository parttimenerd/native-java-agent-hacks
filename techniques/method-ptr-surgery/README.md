# method-ptr-surgery

Standalone C++ demo of entry-function pointer surgery — the technique behind
`Method*` `_from_interpreted_entry` / `_i2i_entry` patching in this repository.

## What it demonstrates

A struct stores a function pointer (`entry_fn`) that is called by callers
indirectly through the struct. Atomically swapping that pointer redirects all
future calls through a hook without modifying any call site or vtable.

```
Struct layout:
  struct Worker {
      entry_fn fn;    // ← swap this pointer
      int value;
  };

Before surgery: fn ──► original_work(worker)
After surgery:  fn ──► hook_work(worker) → original_work(worker)
After revert:   fn ──► original_work(worker)
```

This directly mirrors how the JVM dispatches Java method calls: a `Method*`
object contains `_from_interpreted_entry` and `_i2i_entry` pointers; swapping
them redirects all interpreter dispatches through a stub.

## Build & run

```sh
make check    # compiles and prints PASS: method-ptr-surgery
```

## Verified on

macOS aarch64 (Sequoia), Linux x86_64 (Ubuntu 22.04)
