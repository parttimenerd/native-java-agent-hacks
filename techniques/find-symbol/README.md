# find-symbol

Standalone C++ demo of runtime symbol discovery — the technique behind
`hp::find_symbol` in this repository.

## What it demonstrates

Locates a named symbol in a loaded shared library at runtime by walking the
platform's image list and scanning the library's symbol table directly.  The
discovered address is cross-checked against `dlsym()` and then called without any
link-time dependency on the symbol. The demo also checks that a missing symbol
and a missing library both yield `nullptr`.

This is how agents in this repo find private JVM symbols such as
`Universe::_collectedHeap` and `TemplateInterpreter::_active_table` that are not
declared in any public header.

```
  Process image list
  ┌────────────────────────────────────────────────┐
  │  libsystem_c.dylib (macOS) / libc.so.6 (Linux) │
  │  LC_SYMTAB / DT_GNU_HASH + DT_SYMTAB           │
  │  ... sprintf → 0x7fff20012345 ...              │
  └────────────────────────────────────────────────┘
              │
              ▼
  void* addr = find_symbol("libsystem_c", "sprintf");
  sprintf_fn fn = (sprintf_fn)addr;
  fn(buf, "%d + %d = %d", 3, 4, 7) → "3 + 4 = 7"
```

## Platform notes

**macOS** — `_dyld_image_count()` / `_dyld_get_image_header()` iterate loaded
Mach-O images.  `LC_SYMTAB` holds the symbol table (`nlist_64` entries).
The runtime address is `n_value + ASLR slide`.  Mach-O convention prepends `_`
to C symbol names; the scanner strips it automatically.

**Linux** — `dl_iterate_phdr()` walks loaded ELF objects.  `PT_DYNAMIC` leads
to `DT_SYMTAB` (the dynamic symbol table) and `DT_GNU_HASH` (the bucket-and-chain
index used to bound the scan).  The runtime address is `st_value + load bias`.

## Build & run

```sh
make run      # builds build/demo and runs it
make check    # prints PASS: find-symbol
```

## Verified on

macOS aarch64 (Sequoia), Linux x86_64 (Ubuntu 22.04)
