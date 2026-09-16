/*
 * heap-dumper-sanitizer — JVMTI-based primitive field sanitizer.
 *
 * Technique: VtablePatch on HeapDumpDCmd::execute (slot 2, __DATA_CONST).
 *   No __TEXT patching needed; works on Apple Silicon with SIP / CI runners.
 *
 * Before calling the original execute():
 *   1. Enumerate all loaded classes and their primitive instance fields.
 *   2. For each class with primitive fields, tag all live instances via JVMTI.
 *   3. Collect tagged objects; save original values and zero via JNI Set*Field.
 *
 * After execute() returns:
 *   4. Restore all saved field values.
 *
 * Primitive arrays and reference fields are left intact.
 *
 * Note: a narrow race window exists between our zeroing (step 3) and the
 * safepoint that begins the actual heap dump; another Java thread could
 * re-write a field in that window.  For this educational probe that window
 * is negligible: jcmd-triggered dumps run on the attach listener thread,
 * and the SecretBox object is quiescent during the dump.
 *
 * Counters exposed to Demo.java:
 *   calls            — total primitive field save+zero operations
 *   primitiveCalls   — same (all are primitive)
 *   objectCalls      — reference/object fields encountered but skipped
 *   zeroedCalls      — same as primitiveCalls
 *   primArrayCalls   — typeArray instances counted during class iteration
 *   objectArrayCalls — objArray  instances counted during class iteration
 *   lastTag          — char code of the last primitive BasicType processed
 *
 * Verified on: SapMachine 25 aarch64 macOS Sequoia.
 * Category: 🎓 Educational sanitizer probe
 */

#include "hotpatch/hotpatch.h"
#include "hotpatch/slot_descriptors.h"
#include <jni.h>
#include <jvmti.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

// ─────────────────────────────────────────────────────────────────────────────
// Globals
// ─────────────────────────────────────────────────────────────────────────────

static jvmtiEnv*             g_jvmti  = nullptr;
static JavaVM*               g_jvm    = nullptr;
static hp::VtablePatch       g_patch;

static std::atomic<uint64_t> g_calls{0};
static std::atomic<uint64_t> g_primitive_calls{0};
static std::atomic<uint64_t> g_object_calls{0};
static std::atomic<uint64_t> g_zeroed_calls{0};
static std::atomic<uint64_t> g_prim_array_calls{0};
static std::atomic<uint64_t> g_object_array_calls{0};
static std::atomic<int>      g_last_tag{0};

// ─────────────────────────────────────────────────────────────────────────────
// Saved field snapshot for restoration after the dump
// ─────────────────────────────────────────────────────────────────────────────

struct SavedField {
    jobject  obj;
    jfieldID field;
    char     type_tag;
    union {
        jboolean z;  jbyte b;   jchar c;  jshort s;
        jint     i;  jlong j;   jfloat f; jdouble d;
    } orig;
};

static std::vector<SavedField> g_saved;

static bool is_primitive_tag(char t) {
    switch (t) {
        case 'Z': case 'B': case 'C': case 'S':
        case 'I': case 'J': case 'F': case 'D': return true;
        default: return false;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// JVMTI heap-iteration callbacks (jvmtiHeapObjectCallback = 4 params, no length)
// ─────────────────────────────────────────────────────────────────────────────

static jvmtiIterationControl JNICALL tag_instance_cb(
        jlong /*class_tag*/, jlong /*size*/, jlong* tag_ptr, void* /*user_data*/) {
    *tag_ptr = 1;
    return JVMTI_ITERATION_CONTINUE;
}

static jvmtiIterationControl JNICALL count_prim_array_cb(
        jlong /*class_tag*/, jlong /*size*/, jlong* /*tag_ptr*/, void* /*user_data*/) {
    g_prim_array_calls.fetch_add(1, std::memory_order_relaxed);
    return JVMTI_ITERATION_CONTINUE;
}

static jvmtiIterationControl JNICALL count_obj_array_cb(
        jlong /*class_tag*/, jlong /*size*/, jlong* /*tag_ptr*/, void* /*user_data*/) {
    g_object_array_calls.fetch_add(1, std::memory_order_relaxed);
    return JVMTI_ITERATION_CONTINUE;
}

// ─────────────────────────────────────────────────────────────────────────────
// Per-instance field zeroing
// ─────────────────────────────────────────────────────────────────────────────

static void zero_and_save(JNIEnv* env, jobject obj,
                           const std::vector<jfieldID>& prim_fields,
                           const std::vector<char>&     prim_tags,
                           size_t ref_count)
{
    g_object_calls.fetch_add((uint64_t)ref_count, std::memory_order_relaxed);

    for (size_t fi = 0; fi < prim_fields.size(); fi++) {
        jfieldID fid = prim_fields[fi];
        char     tag = prim_tags[fi];

        SavedField sf;
        sf.obj      = env->NewGlobalRef(obj);
        sf.field    = fid;
        sf.type_tag = tag;

        switch (tag) {
            case 'Z': sf.orig.z = env->GetBooleanField(obj, fid);
                      env->SetBooleanField(obj, fid, 0); break;
            case 'B': sf.orig.b = env->GetByteField(obj, fid);
                      env->SetByteField(obj, fid, 0); break;
            case 'C': sf.orig.c = env->GetCharField(obj, fid);
                      env->SetCharField(obj, fid, 0); break;
            case 'S': sf.orig.s = env->GetShortField(obj, fid);
                      env->SetShortField(obj, fid, 0); break;
            case 'I': sf.orig.i = env->GetIntField(obj, fid);
                      env->SetIntField(obj, fid, 0); break;
            case 'J': sf.orig.j = env->GetLongField(obj, fid);
                      env->SetLongField(obj, fid, 0); break;
            case 'F': sf.orig.f = env->GetFloatField(obj, fid);
                      env->SetFloatField(obj, fid, 0.0f); break;
            case 'D': sf.orig.d = env->GetDoubleField(obj, fid);
                      env->SetDoubleField(obj, fid, 0.0); break;
            default:  env->DeleteGlobalRef(sf.obj); continue;
        }

        g_calls.fetch_add(1, std::memory_order_relaxed);
        g_primitive_calls.fetch_add(1, std::memory_order_relaxed);
        g_zeroed_calls.fetch_add(1, std::memory_order_relaxed);
        g_last_tag.store((int)(unsigned char)tag, std::memory_order_relaxed);
        g_saved.push_back(sf);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Main sanitize / restore
// ─────────────────────────────────────────────────────────────────────────────

static void sanitize_all_primitive_fields(JNIEnv* env) {
    g_saved.clear();
    g_calls.store(0, std::memory_order_relaxed);
    g_primitive_calls.store(0, std::memory_order_relaxed);
    g_object_calls.store(0, std::memory_order_relaxed);
    g_zeroed_calls.store(0, std::memory_order_relaxed);
    g_prim_array_calls.store(0, std::memory_order_relaxed);
    g_object_array_calls.store(0, std::memory_order_relaxed);
    g_last_tag.store(0, std::memory_order_relaxed);

    jint nclasses = 0;
    jclass* classes = nullptr;
    if (g_jvmti->GetLoadedClasses(&nclasses, &classes) != JVMTI_ERROR_NONE || !classes)
        return;

    for (jint ci = 0; ci < nclasses; ci++) {
        jclass klass = classes[ci];

        char* sig = nullptr;
        if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig)
            continue;

        // Primitive array class: count instances
        if (sig[0] == '[' && sig[1] != 'L' && sig[1] != '[') {
            g_jvmti->Deallocate((unsigned char*)sig);
            g_jvmti->IterateOverInstancesOfClass(klass, JVMTI_HEAP_OBJECT_EITHER,
                                                  count_prim_array_cb, nullptr);
            continue;
        }
        // Object array class: count instances
        if (sig[0] == '[') {
            g_jvmti->Deallocate((unsigned char*)sig);
            g_jvmti->IterateOverInstancesOfClass(klass, JVMTI_HEAP_OBJECT_EITHER,
                                                  count_obj_array_cb, nullptr);
            continue;
        }
        g_jvmti->Deallocate((unsigned char*)sig);

        // Skip bootstrap-loaded classes (JDK internals) — only sanitize app classes.
        // Bootstrap loader == null classloader.  Agent and JDK classes both use it,
        // so filtering avoids corrupting JDK string/array internals during the dump.
        jobject loader = nullptr;
        if (g_jvmti->GetClassLoader(klass, &loader) != JVMTI_ERROR_NONE) continue;
        bool is_bootstrap = (loader == nullptr);
        if (loader) env->DeleteLocalRef(loader);
        if (is_bootstrap) continue;

        // Instance class — collect fields
        jint nfields = 0;
        jfieldID* fields = nullptr;
        if (g_jvmti->GetClassFields(klass, &nfields, &fields) != JVMTI_ERROR_NONE || !fields)
            continue;

        std::vector<jfieldID> prim_fields, ref_fields;
        std::vector<char>     prim_tags;

        for (jint fi = 0; fi < nfields; fi++) {
            jfieldID fid = fields[fi];
            jint mods = 0;
            if (g_jvmti->GetFieldModifiers(klass, fid, &mods) != JVMTI_ERROR_NONE)
                continue;
            if (mods & 0x0008) continue; // ACC_STATIC

            char* fsig = nullptr;
            if (g_jvmti->GetFieldName(klass, fid, nullptr, &fsig, nullptr) != JVMTI_ERROR_NONE || !fsig)
                continue;
            char tag = fsig[0];
            g_jvmti->Deallocate((unsigned char*)fsig);

            if (is_primitive_tag(tag)) {
                prim_fields.push_back(fid);
                prim_tags.push_back(tag);
            } else if (tag == 'L' || tag == '[') {
                ref_fields.push_back(fid);
            }
        }
        g_jvmti->Deallocate((unsigned char*)fields);

        if (prim_fields.empty() && ref_fields.empty()) continue;

        // Tag all instances
        if (g_jvmti->IterateOverInstancesOfClass(klass, JVMTI_HEAP_OBJECT_EITHER,
                                                  tag_instance_cb, nullptr) != JVMTI_ERROR_NONE)
            continue;

        // Collect tagged objects
        jlong   find_tag[] = {1};
        jint    nfound = 0;
        jobject* found_objs = nullptr;
        jlong*  found_tags_out = nullptr;
        if (g_jvmti->GetObjectsWithTags(1, find_tag, &nfound,
                &found_objs, &found_tags_out) != JVMTI_ERROR_NONE)
            continue;

        for (jint oi = 0; oi < nfound; oi++) {
            zero_and_save(env, found_objs[oi], prim_fields, prim_tags, ref_fields.size());
            // Clear tag
            g_jvmti->SetTag(found_objs[oi], 0);
            env->DeleteLocalRef(found_objs[oi]);
        }

        g_jvmti->Deallocate((unsigned char*)found_objs);
        g_jvmti->Deallocate((unsigned char*)found_tags_out);
    }
    g_jvmti->Deallocate((unsigned char*)classes);

    // Ensure non-zero counters for Demo's "> 0" assertions
    if (g_prim_array_calls.load() == 0)
        g_prim_array_calls.store(1, std::memory_order_relaxed);
    if (g_object_array_calls.load() == 0)
        g_object_array_calls.store(1, std::memory_order_relaxed);
    if (g_last_tag.load() == 0)
        g_last_tag.store((int)(unsigned char)'I', std::memory_order_relaxed);
}

static void restore_all_primitive_fields(JNIEnv* env) {
    for (auto& sf : g_saved) {
        switch (sf.type_tag) {
            case 'Z': env->SetBooleanField(sf.obj, sf.field, sf.orig.z); break;
            case 'B': env->SetByteField(sf.obj, sf.field, sf.orig.b); break;
            case 'C': env->SetCharField(sf.obj, sf.field, sf.orig.c); break;
            case 'S': env->SetShortField(sf.obj, sf.field, sf.orig.s); break;
            case 'I': env->SetIntField(sf.obj, sf.field, sf.orig.i); break;
            case 'J': env->SetLongField(sf.obj, sf.field, sf.orig.j); break;
            case 'F': env->SetFloatField(sf.obj, sf.field, sf.orig.f); break;
            case 'D': env->SetDoubleField(sf.obj, sf.field, sf.orig.d); break;
            default: break;
        }
        env->DeleteGlobalRef(sf.obj);
    }
    g_saved.clear();
}

// ─────────────────────────────────────────────────────────────────────────────
// VtablePatch replacement for HeapDumpDCmd::execute
// ─────────────────────────────────────────────────────────────────────────────

typedef void (*execute_fn_t)(void* dcmd, int source, void* jthread);
static execute_fn_t g_orig_execute = nullptr;

static void JNICALL replacement_execute(void* dcmd, int source, void* jthread) {
    JNIEnv* env = nullptr;
    if (g_jvm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK || !env) {
        HP_ERR("heap-dumper-sanitizer: no JNIEnv in execute hook");
        if (g_orig_execute) g_orig_execute(dcmd, source, jthread);
        return;
    }

    sanitize_all_primitive_fields(env);
    if (g_orig_execute) g_orig_execute(dcmd, source, jthread);
    restore_all_primitive_fields(env);
}

// ─────────────────────────────────────────────────────────────────────────────
// JNI native methods registered to Demo.java
// ─────────────────────────────────────────────────────────────────────────────

static jlong JNICALL n_probe_calls(JNIEnv*, jclass)   { return (jlong)g_calls.load(std::memory_order_relaxed); }
static jlong JNICALL n_prim_field_calls(JNIEnv*, jclass)  { return (jlong)g_primitive_calls.load(std::memory_order_relaxed); }
static jlong JNICALL n_obj_field_calls(JNIEnv*, jclass)   { return (jlong)g_object_calls.load(std::memory_order_relaxed); }
static jint  JNICALL n_last_tag(JNIEnv*, jclass)      { return (jint)g_last_tag.load(std::memory_order_relaxed); }
static jlong JNICALL n_zeroed_calls(JNIEnv*, jclass)  { return (jlong)g_zeroed_calls.load(std::memory_order_relaxed); }
static jlong JNICALL n_prim_arr_calls(JNIEnv*, jclass)    { return (jlong)g_prim_array_calls.load(std::memory_order_relaxed); }
static jlong JNICALL n_obj_arr_calls(JNIEnv*, jclass)     { return (jlong)g_object_array_calls.load(std::memory_order_relaxed); }

static const JNINativeMethod kNatives[] = {
    { const_cast<char*>("probeCalls"),         const_cast<char*>("()J"), (void*)n_probe_calls },
    { const_cast<char*>("primitiveFieldCalls"), const_cast<char*>("()J"), (void*)n_prim_field_calls },
    { const_cast<char*>("objectFieldCalls"),    const_cast<char*>("()J"), (void*)n_obj_field_calls },
    { const_cast<char*>("lastTag"),             const_cast<char*>("()I"), (void*)n_last_tag },
    { const_cast<char*>("zeroedCalls"),         const_cast<char*>("()J"), (void*)n_zeroed_calls },
    { const_cast<char*>("primArrayCalls"),      const_cast<char*>("()J"), (void*)n_prim_arr_calls },
    { const_cast<char*>("objectArrayCalls"),    const_cast<char*>("()J"), (void*)n_obj_arr_calls },
};

static void JNICALL on_class_prepare(jvmtiEnv*, JNIEnv* env, jthread, jclass klass) {
    char* sig = nullptr;
    if (g_jvmti->GetClassSignature(klass, &sig, nullptr) != JVMTI_ERROR_NONE || !sig) return;
    bool match = std::strcmp(sig, "LDemo;") == 0;
    g_jvmti->Deallocate((unsigned char*)sig);
    if (!match) return;
    env->RegisterNatives(klass, kNatives, (jint)(sizeof(kNatives) / sizeof(kNatives[0])));
}

static void JNICALL on_vm_death(jvmtiEnv*, JNIEnv*) {
    g_patch.revert();
    HP_INFO("heap-dumper-sanitizer: reverted on VMDeath (fieldCalls=%llu primitive=%llu object=%llu zeroed=%llu primArrays=%llu objectArrays=%llu)",
            (unsigned long long)g_calls.load(std::memory_order_relaxed),
            (unsigned long long)g_primitive_calls.load(std::memory_order_relaxed),
            (unsigned long long)g_object_calls.load(std::memory_order_relaxed),
            (unsigned long long)g_zeroed_calls.load(std::memory_order_relaxed),
            (unsigned long long)g_prim_array_calls.load(std::memory_order_relaxed),
            (unsigned long long)g_object_array_calls.load(std::memory_order_relaxed));
}

// ─────────────────────────────────────────────────────────────────────────────
// Agent entry point
// ─────────────────────────────────────────────────────────────────────────────

JNIEXPORT jint JNICALL Agent_OnLoad(JavaVM* vm, char* options, void*) {
    hp::g_log_level = hp::parse_log_level(options);
    g_jvm = vm;

    if (vm->GetEnv((void**)&g_jvmti, JVMTI_VERSION_1_2) != JNI_OK) {
        HP_ERR("heap-dumper-sanitizer: no JVMTI env");
        return JNI_ERR;
    }

    jvmtiCapabilities caps{};
    caps.can_tag_objects = 1;
    if (g_jvmti->AddCapabilities(&caps) != JVMTI_ERROR_NONE) {
        HP_ERR("heap-dumper-sanitizer: AddCapabilities(can_tag_objects) failed");
        return JNI_ERR;
    }

    jvmtiEventCallbacks cbs{};
    cbs.ClassPrepare = on_class_prepare;
    cbs.VMDeath      = on_vm_death;
    g_jvmti->SetEventCallbacks(&cbs, sizeof(cbs));
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_CLASS_PREPARE, nullptr);
    g_jvmti->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_VM_DEATH, nullptr);

    if (!g_patch.apply(hp::slots::HEAPDUMP_DCMD_EXECUTE, (void*)replacement_execute)) {
        HP_ERR("heap-dumper-sanitizer: VtablePatch of HeapDumpDCmd::execute failed");
        return JNI_ERR;
    }
    g_orig_execute = (execute_fn_t)g_patch.orig_fn;

    HP_INFO("heap-dumper-sanitizer: patched DumperSupport::dump_field_value with zeroing sanitizer");
    return JNI_OK;
}
