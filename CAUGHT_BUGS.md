# CAUGHT_BUGS

## 2026-09-21 — hotpatch `InstanceVtablePatch` lifecycle/state bugs

### Bug 1: `is_active()` reported prepared patches as active
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::is_active()`
- Symptom: after `prepare()`, `is_active()` returned true even though no object vptr swap had happened yet.
- Root cause: active state was inferred from non-null internal pointers populated during preparation rather than actual installation state.
- Fix: added explicit installation tracking and changed `is_active()` to reflect installed state only.
- Regression coverage: lifecycle tests in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_vtable.cpp` now distinguish prepared vs applied vs reverted state.

### Bug 2: staged `commit()` with no patched slots was not a true no-op
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::commit()`
- Symptom: `prepare(); commit();` without any `patch_slot()` could still transition patch state in a misleading way.
- Root cause: `commit()` did not require evidence of any staged modification.
- Fix: introduced/used `dirty_` so `commit()` only installs when at least one slot has actually been modified.
- Regression coverage: `InstanceVtablePatch commit without any patched slots is a no-op` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_vtable.cpp`.

### Bug 3: revert/apply cycle exposed inconsistent active-state model
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::{apply,revert,is_active}`
- Symptom: an attempted `is_active()` fix based on `orig_vtable` broke valid revert→apply behavior because `revert()` clears `orig_vtable`.
- Root cause: pointer fields were overloaded to represent both saved state and installation state.
- Fix: added explicit `installed_` tracking set by `commit()`/`apply()` and cleared by `revert()`.
- Validation: `make -C /Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch test` passed after the fix.

### Bug 4: `saved_slot()` became unusable after `revert()`
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::{revert,saved_slot}`
- Symptom: after a valid prepare→patch→commit→revert cycle, `saved_slot()` returned `nullptr` instead of the original saved function pointer.
- Root cause: `revert()` cleared `orig_vtable` and `nslots_` even though the object intentionally preserved other staged metadata for later `apply()`.
- Fix: `revert()` now clears only installation-state fields and preserves saved vtable metadata (`orig_vtable`, `nslots_`).
- Regression coverage: `InstanceVtablePatch saved_slot remains available after revert for staged metadata` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_vtable.cpp`.

### Bug 5: repeated `prepare()` silently replaced staged state and leaked the old vtable copy
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::prepare()`
- Symptom: calling `prepare()` twice on the same patch object succeeded and allocated a new fake vtable copy each time.
- Root cause: `prepare()` had no guard against already-prepared state and overwrote `fake_vtable` without freeing or rejecting the previous allocation.
- Fix: `prepare()` now rejects repeated preparation while a staged vtable copy already exists.
- Regression coverage: `InstanceVtablePatch prepare twice does not replace staged vtable copy` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_vtable.cpp`.

### Bug 6: `dirty_` stayed true even after restoring a staged slot back to its original value
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::patch_slot()`
- Symptom: patching a slot to a replacement and then patching it back to the original pointer before `commit()` still caused `commit()` to install the fake vtable.
- Root cause: `dirty_` tracked whether a slot changed from its immediately previous staged value, not whether the staged vtable differed from the original saved vtable.
- Fix: `patch_slot()` now recomputes `dirty_` by comparing the staged fake vtable against the original vtable snapshot.
- Regression coverage: `InstanceVtablePatch patching back to original before commit stays a no-op` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_vtable.cpp`.

## 2026-09-21 — hotpatch `VtablePatch` registry lifecycle bug

### Bug 7: `VtablePatch::apply()` restored the slot but left registry inventory inactive
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::VtablePatch::{apply,revert}` and patch registry helpers
- Symptom: after a valid `revert()` → `apply()` cycle, the vtable slot was patched again and `is_active()` returned true, but `log_patch_inventory()` and any registry consumer still saw the patch record as inactive.
- Root cause: `revert()` deactivated the registry entry by slot key, but `apply()` never reactivated that existing record.
- Fix: added `registry_reactivate_by_slot()` and invoked it from `VtablePatch::apply()` after successfully restoring the replacement pointer.
- Regression coverage: `VtablePatch apply after revert reactivates registry entry` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_robustness.cpp`.

## 2026-09-21 — hotpatch registry reactivation follow-up bugs

### Bug 8: `InstanceVtablePatch::apply()` restored the fake vtable but left registry inventory inactive
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InstanceVtablePatch::{apply,revert}` and patch registry helpers
- Symptom: after a valid `revert()` → `apply()` cycle, the object vptr pointed back at the fake vtable and `is_active()` returned true, but registry-backed inventory still reported the patch record as inactive.
- Root cause: `revert()` deactivated the registry entry keyed by `vptr_loc_saved_`, but `apply()` restored the object state without reactivating that existing registry record.
- Fix: reused `registry_reactivate_by_slot()` from the vtable fix and invoked it from `InstanceVtablePatch::apply()` immediately after restoring the saved vptr location.
- Regression coverage: `InstanceVtablePatch apply after revert reactivates registry entry` in `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/tests/test_robustness.cpp`.

### Bug 9: `InlinePatch::apply()` restored the trampoline but left registry inventory inactive
- File: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/hotpatch.h`
- Area: `hp::InlinePatch::{apply,revert}` and patch registry helpers
- Symptom: after `revert()` → `apply()`, the inline trampoline and bounce stub were rebuilt successfully, but `log_patch_inventory()` and other registry consumers would still consider that patch inactive.
- Root cause: `InlinePatch::revert()` deactivated the registry entry by `fn_saved_`, while `InlinePatch::apply()` restored patch state without reactivating the existing registry record.
- Fix: invoked `registry_reactivate_by_slot(fn_saved_)` from `InlinePatch::apply()` after rebuilding the trampoline/bounce state.
- Validation: `/Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch/build/hotpatch_standalone_tests --success` and `make -C /Users/i560383_1/code/experiments/native-java-agent-hacks/hotpatch test` both passed after the fix.