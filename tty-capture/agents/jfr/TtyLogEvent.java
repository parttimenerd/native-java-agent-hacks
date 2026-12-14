import jdk.jfr.Category;
import jdk.jfr.Description;
import jdk.jfr.Event;
import jdk.jfr.Label;
import jdk.jfr.Name;
import jdk.jfr.StackTrace;

/**
 * JFR event emitted by the tty_jfr agent (libtty_jfr) for each write to the JVM tty
 * stream and, with the agent's capture_ul option, for each -Xlog line written to
 * stdout/stderr. The agent defines this class itself from bytes embedded at build time;
 * it does not need to be on the application class path.
 *
 * Read back with: jfr print --events me.bechberger.TtyLog recording.jfr
 * (JDK Mission Control: Java Virtual Machine / Diagnostics / JVM TTY Write).
 */
@Name("me.bechberger.TtyLog")
@Label("JVM TTY Write")
@Category({"Java Virtual Machine", "Diagnostics"})
@Description("A write to the JVM internal tty/diagnostic output stream")
@StackTrace(false)
public class TtyLogEvent extends Event {

    @Label("Level")
    @Description("Unified Logging level (trace/debug/info/warning/error); empty for tty writes")
    public String level;

    @Label("Area")
    @Description("Unified Logging tag set, e.g. gc or gc,heap; empty for tty writes")
    public String area;

    @Label("Message")
    @Description("The written text without trailing newline (truncated to 511 bytes)")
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
