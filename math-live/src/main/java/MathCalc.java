import org.jline.reader.*;
import org.jline.reader.impl.DefaultParser;
import org.jline.reader.impl.completer.StringsCompleter;
import org.jline.terminal.Terminal;
import org.jline.terminal.TerminalBuilder;

/**
 * MathCalc — JLine REPL that calls real Java Math functions.
 * Load alongside the math_live agent to intercept those calls:
 *
 *   java -agentpath:/path/to/libmath_live.dylib \
 *        -jar math-live-1.0-jar-with-dependencies.jar
 *
 * The agent starts an HTTP server on http://localhost:7654 — open that
 * in a browser to see and toggle the patches live.
 */
public class MathCalc {

    // ─── Expression evaluator ────────────────────────────────────────────────

    static double eval(String expr) throws Exception {
        return new Parser(expr.trim()).parseExpr();
    }

    static class Parser {
        private final String s;
        private int pos = 0;

        Parser(String s) { this.s = s; }

        double parseExpr() throws Exception {
            double v = parseTerm();
            while (pos < s.length() && (peek() == '+' || peek() == '-')) {
                char op = s.charAt(pos++);
                double r = parseTerm();
                v = op == '+' ? v + r : v - r;
            }
            return v;
        }

        double parseTerm() throws Exception {
            double v = parseUnary();
            while (pos < s.length() && (peek() == '*' || peek() == '/')) {
                char op = s.charAt(pos++);
                double r = parseUnary();
                v = op == '*' ? v * r : v / r;
            }
            return v;
        }

        double parseUnary() throws Exception {
            skipWs();
            if (pos < s.length() && peek() == '-') { pos++; return -parsePrimary(); }
            return parsePrimary();
        }

        double parsePrimary() throws Exception {
            skipWs();
            if (peek() == '(') {
                pos++;
                double v = parseExpr();
                skipWs();
                if (peek() == ')') pos++;
                return v;
            }
            int start = pos;
            while (pos < s.length() && Character.isLetterOrDigit(peek())) pos++;
            if (pos < s.length() && peek() == '(') {
                String name = s.substring(start, pos++);
                return callFn(name);
            }
            pos = start;
            return parseNum();
        }

        double callFn(String name) throws Exception {
            skipWs();
            if (peek() == ')') { pos++; return callNoArg(name); }
            double a = parseExpr();
            skipWs();
            if (peek() == ',') {
                pos++;
                double b = parseExpr();
                skipWs();
                if (peek() == ')') pos++;
                return callTwo(name, a, b);
            }
            if (peek() == ')') pos++;
            return callOne(name, a);
        }

        double callNoArg(String name) throws Exception {
            return switch (name.toLowerCase()) {
                case "random" -> Math.random();
                case "pi"     -> Math.PI;
                case "e"      -> Math.E;
                default       -> throw new Exception("Unknown: " + name + "()");
            };
        }

        double callOne(String name, double a) throws Exception {
            return switch (name.toLowerCase()) {
                case "abs"   -> Math.abs((int) a);
                case "sqrt"  -> Math.sqrt(a);
                case "sin"   -> Math.sin(a);
                case "cos"   -> Math.cos(a);
                case "tan"   -> Math.tan(a);
                case "floor" -> Math.floor(a);
                case "ceil"  -> Math.ceil(a);
                case "round" -> (double) Math.round(a);
                case "log"   -> Math.log(a);
                case "log10" -> Math.log10(a);
                case "exp"   -> Math.exp(a);
                default      -> throw new Exception("Unknown: " + name + "(x)");
            };
        }

        double callTwo(String name, double a, double b) throws Exception {
            return switch (name.toLowerCase()) {
                case "min"   -> Math.min((int) a, (int) b);
                case "max"   -> Math.max((int) a, (int) b);
                case "pow"   -> Math.pow(a, b);
                case "hypot" -> Math.hypot(a, b);
                default      -> throw new Exception("Unknown: " + name + "(a,b)");
            };
        }

        double parseNum() throws Exception {
            skipWs();
            int start = pos;
            if (peek() == '-') pos++;
            while (pos < s.length() && (Character.isDigit(peek()) || peek() == '.')) pos++;
            if (pos == start) throw new Exception("Expected number at: " + s.substring(pos));
            return Double.parseDouble(s.substring(start, pos));
        }

        char peek() { return pos < s.length() ? s.charAt(pos) : 0; }
        void skipWs() { while (pos < s.length() && s.charAt(pos) == ' ') pos++; }
    }

    // ─── REPL ─────────────────────────────────────────────────────────────────

    static final String HELP = """
            Math functions (intercepted by agent when loaded):
              random()         min(a,b)   max(a,b)   abs(x)    floor(x)
              ceil(x)          sqrt(x)    sin(x)     cos(x)    tan(x)
              log(x)           pow(a,b)   hypot(a,b) round(x)  exp(x)
            Constants:  pi  e
            Arithmetic: + - * /  and parentheses
            Commands:   help  exit
            Browser UI: http://localhost:7654  (when agent is loaded)
            """;

    public static void main(String[] args) throws Exception {
        Terminal terminal = TerminalBuilder.builder().build();
        LineReader reader = LineReaderBuilder.builder()
            .terminal(terminal)
            .completer(new StringsCompleter(
                "random()", "min(", "max(", "abs(", "floor(", "ceil(",
                "sqrt(", "sin(", "cos(", "tan(", "log(", "pow(", "hypot(",
                "pi", "e", "help", "exit"))
            .parser(new DefaultParser())
            .build();

        System.out.println("math-live calculator  —  type 'help' for usage");
        System.out.println("Load with -agentpath:libmath_live.dylib to enable live patching.");

        while (true) {
            String line;
            try {
                line = reader.readLine("> ");
            } catch (UserInterruptException | EndOfFileException e) {
                break;
            }
            if (line == null) break;
            line = line.trim();
            if (line.isEmpty()) continue;
            if (line.equals("exit") || line.equals("quit")) break;
            if (line.equals("help")) { System.out.print(HELP); continue; }
            try {
                double result = eval(line);
                if (result == Math.floor(result) && !Double.isInfinite(result) && Math.abs(result) < 1e15)
                    System.out.println("= " + (long) result);
                else
                    System.out.printf("= %.6f%n", result);
            } catch (Exception e) {
                System.out.println("Error: " + e.getMessage());
            }
        }
        System.out.println("bye");
    }
}
