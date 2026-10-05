import jdk.jfr.Category;
import jdk.jfr.Description;
import jdk.jfr.Event;
import jdk.jfr.Label;
import jdk.jfr.Name;
import jdk.jfr.StackTrace;

/**
 * JFR event emitted by libtty_hijack_jfr.dylib for each write to the JVM tty stream.
 * Visible in JDK Mission Control and {@code jfr print} under Java Virtual Machine / Diagnostics.
 */
@Name("me.bechberger.TtyLog")
@Label("JVM TTY Write")
@Category({"Java Virtual Machine", "Diagnostics"})
@Description("A write to the JVM internal tty/diagnostic output stream")
@StackTrace(false)
public class TtyLogEvent extends Event {

    @Label("Level")
    @Description("Log level parsed from -Xlog prefix (info/warning/error/debug/trace), or empty if not present")
    public String level;

    @Label("Area")
    @Description("Log area/tags parsed from -Xlog prefix (e.g. gc, jit, class), or empty if not present")
    public String area;

    @Label("Message")
    @Description("The text written to the JVM tty stream (raw write, may include unparsed prefix)")
    public String message;

    /** Called by the native agent drain loop from a safe Java thread. */
    public static void emit(String level, String area, String message) {
        TtyLogEvent e = new TtyLogEvent();
        if (e.isEnabled()) {
            e.level   = level;
            e.area    = area;
            e.message = message;
            e.commit();
        }
    }
}
