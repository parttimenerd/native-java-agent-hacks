# class-loader-spy

JVMTI agent that observes class loading activity by intercepting
`InstanceKlass::print_on()`.

## Technique

Patches `InstanceKlass::print_on()` via per-instance vtable patching. The
replacement logs the class name and loader before calling through to the
original.

## Status

Early prototype — the patch is not yet applied by default. The agent
demonstrates the per-instance vtable approach for Klass objects.

## Notes

- Verified on: SapMachine 25 aarch64 macOS Sequoia.
