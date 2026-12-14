/**
 * Java API of the jit-suppressor agent. Load the agent with
 * {@code -agentpath:/path/to/libjit_suppressor.so}; it binds these natives when
 * this class is prepared. Without the agent every call throws
 * {@link UnsatisfiedLinkError}.
 *
 * <p>Class names are internal names with '/' separators, e.g.
 * {@code "com/example/Foo"} or {@code "com/example/Outer$Inner"}. Classes that
 * are not loaded yet are suppressed as soon as they are loaded.
 */
public class JitSuppressor {

    /** Keep every method of the class out of the JIT (C1 and C2). */
    public static native void suppress(String classInternalName);

    /** Keep every overload of {@code methodName} in the class out of the JIT. */
    public static native void suppress(String classInternalName, String methodName);

    /** Undo all suppress() calls for the class; its methods may be compiled again. */
    public static native void allow(String classInternalName);

    /** True if suppress(classInternalName) is in effect (method-level suppressions are not reported). */
    public static native boolean isSuppressed(String classInternalName);
}
