# class-init-tracer

Conservative class lifecycle observer for future class-initialization research.

## What it does

- listens for JVMTI `ClassLoad` and `ClassPrepare`
- counts observed classes
- records the first/last prepare timestamps
- exposes a compact Java-visible summary via `RegisterNatives`

## What it does **not** do

- it does **not** intercept `<clinit>` bytecode
- it does **not** time real class initializer execution bodies
- it does **not** patch bytecode or use debugger APIs

This is intentionally an observation-only MVP that stays within repo rules while
documenting the current boundary.

Verified on: SapMachine 25 aarch64 macOS Sequoia.