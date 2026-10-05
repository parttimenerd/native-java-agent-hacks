"""Source-hygiene gates (AGENTS.md rules 9 & 10) and their self-tests."""
import os
import re
from pathlib import Path

from conftest import REPO

# -- source hygiene: rule 9 -- no raw symbol literals at call sites ------------

# Mangled Itanium names and the private C/JNI names the agents look up.
SYMBOL_LITERAL_RE = re.compile(r'"(_{1,2}Z[A-Za-z0-9_$]+|'
                               r'_JVM_GC|JVM_GC|_tty|'
                               r'jmm_[A-Za-z0-9_$]+|_gHotSpot[A-Za-z0-9_$]+)"')

# Allowed: raw literals only inside an HP_MANGLE/HP_CSYM declaration (the
# literal may sit on a continuation line). Everything else -- call sites,
# candidate tables, comments are fine -- must reference the named constant.


def strip_trailing_comment(line):
    """Cut a // or /* comment that starts outside a string literal."""
    in_str = False
    esc = False
    for i, ch in enumerate(line):
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
        elif ch == '"':
            in_str = True
        elif ch == "/" and line[i + 1:i + 2] in ("/", "*"):
            return line[:i]
    return line


# Directories never scanned by the hygiene gates: VCS metadata and build
# outputs (including build*/ variants such as build-jdk24 and build-local).
HYGIENE_SKIP_PARTS = {".git", "target", "node_modules"}


def hygiene_sources(root):
    """Yield (relpath, abspath) for every scanable C/C++ file under `root`."""
    for d, dirs, files in os.walk(root):
        dirs[:] = [x for x in dirs
                   if x not in HYGIENE_SKIP_PARTS and not x.startswith("build")]
        for f in sorted(files):
            if f.endswith((".cpp", ".h")):
                p = os.path.join(d, f)
                yield os.path.relpath(p, root), p


def _is_test_or_bench(rel):
    # hotpatch/tests and hotpatch_bench define their own fixture classes and
    # may reference their mangled names / raw glue directly.
    return rel.startswith("hotpatch/tests/") or rel == "hotpatch/hotpatch_bench.cpp"


def raw_symbol_offenders(root):
    """Rule 9 violations: raw symbol literals outside HP_MANGLE/HP_CSYM."""
    offenders = []
    for rel, p in hygiene_sources(root):
        if _is_test_or_bench(rel):
            continue
        in_sym_macro = False
        for line_no, line in enumerate(
                open(p, encoding="utf-8", errors="replace"), 1):
            stripped = line.strip()
            if "HP_MANGLE(" in line or "HP_CSYM(" in line:
                in_sym_macro = True
            if in_sym_macro:
                if '");' in line:
                    in_sym_macro = False
                continue
            if stripped.startswith(("//", "/*", "*")):
                continue
            code = strip_trailing_comment(line)
            for m in SYMBOL_LITERAL_RE.finditer(code):
                # Bare "__ZTV"/"_ZTV" are vtable-mangling prefix fragments
                # (make_vtable_sym builder), not resolvable symbols.
                if m.group(1) in ("__ZTV", "_ZTV"):
                    continue
                offenders.append(f"{rel}:{line_no}: {stripped}")
    return offenders


def test_no_raw_symbol_literals_outside_hp_declaration_macros():
    """AGENTS.md rule 9: symbol strings are declared once via HP_MANGLE /
    HP_CSYM with a demangled comment; call sites pass the named constant."""
    offenders = raw_symbol_offenders(REPO)
    assert not offenders, \
        "raw symbol literals at call sites -- declare via HP_MANGLE/HP_CSYM:\n" \
        + "\n".join(offenders)


# -- source hygiene: checked JVMTI glue via the hotpatch helpers ----------------

# Agent sources must route event/callback registration through the checked
# helpers in hotpatch/hotpatch_jni.h (hp::setup_events / hp::enable_events /
# hp::set_event_callbacks / hp::add_capabilities) instead of calling the raw
# JVMTI functions and dropping their return values -- an unchecked failure
# turns the agent into a silent no-op.
#
# Exemptions: hotpatch/hotpatch_jni.h defines the wrappers, hotpatch tests and
# the bench are not agents, and npe-stub/npe_hijack.cpp's mode-1 section
# intentionally logs the raw JVMTI error codes for its mode decisions.
EVENT_GLUE_ALLOWLIST = {
    "hotpatch/hotpatch_jni.h",
    "npe-stub/npe_hijack.cpp",
}

EVENT_GLUE_RE = re.compile(r"->(SetEventCallbacks|SetEventNotificationMode)\(")
# Calls to the JVMTI functions (a->b()) -- field accesses like "...->VMDeath"
# are scoped out by looking behind/beside the arrow, so only real calls with
# an identifier before the arrow count.


def event_glue_offenders(root):
    """Rule 10 violations: raw SetEventCallbacks/SetEventNotificationMode calls."""
    offenders = []
    for rel, p in hygiene_sources(root):
        if _is_test_or_bench(rel) or rel in EVENT_GLUE_ALLOWLIST:
            continue
        for line_no, line in enumerate(
                open(p, encoding="utf-8", errors="replace"), 1):
            stripped = strip_trailing_comment(line).strip()
            if stripped.startswith(("//", "/*", "*")):
                continue
            for m in EVENT_GLUE_RE.finditer(stripped):
                before = stripped[:m.start()].rstrip()
                if not re.search(r"[A-Za-z0-9_>)\]]$", before):
                    continue  # arrow into a macro/template, not a call
                offenders.append(f"{rel}:{line_no}: {stripped}")
    return offenders


def test_event_glue_goes_through_checked_helpers():
    offenders = event_glue_offenders(REPO)
    assert not offenders, \
        "raw JVMTI event glue -- use hp::setup_events / hp::enable_events:\n" \
        + "\n".join(offenders)


# -- global safety net: no agent runtime may leave a JVM crash log behind -------

def test_no_hs_err_logs_in_repo():
    """A crashed JVM drops hs_err_pid*.log in its cwd. Caught crashes must
    never reach a commit -- treat any stray crash log in the tree as a test
    failure. (npe-stub mode 2 is a deliberate local crash demo and is never
    run by tests.)"""
    bad = [
        str(p.relative_to(REPO))
        for p in Path(REPO).rglob("hs_err_pid*.log")
        if ".git" not in p.relative_to(REPO).parts
    ]
    assert not bad, ("hs_err crash logs present -- an agent killed a JVM:\n"
                     + "\n".join(bad))


# -- hygiene-gate self-tests (synthetic trees) ----------------------------------


def _write_source(root, rel, text):
    p = Path(root) / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text, encoding="utf-8")


def test_strip_trailing_comment_cases():
    # // and /* cut only outside string literals; escaped quotes do not end strings.
    assert strip_trailing_comment("int x = 1; // note") == "int x = 1; "
    assert strip_trailing_comment("int x = 1; /* note */ y") == "int x = 1; "
    assert strip_trailing_comment('const char* s = "a//b";') == 'const char* s = "a//b";'
    assert strip_trailing_comment(r'const char* s = "q\" // tail";') \
        == r'const char* s = "q\" // tail";'


def test_symbol_gate_flags_raw_call_site_literal(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  'auto* p = find_symbol(SYM_LIBJVM, "__ZN8Universe14_collectedHeapE");\n')
    bad = raw_symbol_offenders(str(tmp_path))
    assert len(bad) == 1 and bad[0].startswith("demo/demo.cpp:1:")


def test_symbol_gate_accepts_named_constant_and_comment(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  'HP_MANGLE(SYM_COLLECTED_HEAP, "__ZN8Universe14_collectedHeapE");\n'
                  '/// e.g. "__ZTVTester" shows up in doc comments only\n'
                  'auto* p = find_symbol(SYM_LIBJVM, SYM_COLLECTED_HEAP);  // "__ZTVX" too\n')
    assert raw_symbol_offenders(str(tmp_path)) == []


def test_symbol_gate_multiline_macro_continuation(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  'HP_MANGLE(SYM_TTY,\n'
                  '          "_tty");  ///< comment on the continuation line\n'
                  'void* p = SYM_TTY;\n')
    assert raw_symbol_offenders(str(tmp_path)) == []


def test_symbol_gate_allows_ztv_prefix_fragments(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  'snprintf(buf, sizeof buf, "__ZTV%s", cls);\n')
    assert raw_symbol_offenders(str(tmp_path)) == []


def test_event_glue_gate_flags_raw_calls(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  'jvmti->SetEventCallbacks(&cbs, (jint)sizeof(cbs));\n'
                  'jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH,\n'
                  '                                nullptr);\n')
    bad = event_glue_offenders(str(tmp_path))
    assert len(bad) == 2


def test_event_glue_gate_ignores_comments_field_access_and_helpers(tmp_path):
    _write_source(tmp_path, "demo/demo.cpp",
                  '// jvmti->SetEventCallbacks(&cbs, n); appears in the header doc\n'
                  'cbs.VMDeath = nullptr;\n'
                  'hp::setup_events(jvmti, "agent", cbs, {JVMTI_EVENT_VM_DEATH});\n')
    assert event_glue_offenders(str(tmp_path)) == []


def test_event_glue_gate_respects_allowlist_and_skips_build_dirs(tmp_path):
    _write_source(tmp_path, "npe-stub/npe_hijack.cpp", 'jvmti->SetEventCallbacks(&cbs, 0);\n')
    _write_source(tmp_path, "hotpatch/hotpatch_jni.h",
                  'jvmtiError err = jvmti->SetEventCallbacks(&cbs, n);\n'
                  'jvmti->SetEventNotificationMode(JVMTI_ENABLE, e, nullptr);\n')
    _write_source(tmp_path, "agent/build/generated.cpp", 'jvmti->SetEventCallbacks(&cbs, 0);\n')
    assert event_glue_offenders(str(tmp_path)) == []
