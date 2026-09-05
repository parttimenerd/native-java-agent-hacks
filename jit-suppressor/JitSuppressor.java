public class JitSuppressor {
    static {
        // natives registered by JVMTI agent via ClassPrepare
    }

    /** Suppress all methods in a class. classInternalName uses '/' separators. */
    public static native void suppress(String classInternalName);

    /** Suppress a specific method in a class. */
    public static native void suppress(String classInternalName, String methodName);

    /** Re-enable JIT for a class (removes class-level suppression). */
    public static native void allow(String classInternalName);

    /** Query whether a class is suppressed. */
    public static native boolean isSuppressed(String classInternalName);
}
