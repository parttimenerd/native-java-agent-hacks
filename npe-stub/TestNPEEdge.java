import java.util.concurrent.atomic.AtomicInteger;

/**
 * TestNPEEdge: edge cases for npe-stub mode 1 (JVMTI Exception event +
 * markWord narrowKlass surgery).
 *
 * Usage: java TestNPEEdge <case>
 *   subclass      throw a NullPointerException subclass — klass bits differ from
 *                 exact-NPE, so the fail-closed guard must refuse the mutation
 *   stress        50k NPEs caught in a loop (C2 compiles the throw site) — every
 *                 single one must surface as IllegalStateException
 *   hash          throw a pre-created NPE after identityHashCode;
 *                 surgery must preserve the hash bits in the markWord
 *   escape        let an NPE escape main — JVM must print IllegalStateException
 *                 and exit 1 (not crash)
 *   rethrow       catch the translated ISE, rethrow it — must stay ISE
 *   threads       8 threads x 2000 NPEs concurrently — all must surface as ISE
 *   sameframe     implicit NPE caught in the SAME frame that throws — documents
 *                 the JVMTI posting-order limit (NPE handler, ISE-typed object)
 *   throwx        explicit `throw` in a same-frame catch — same posting-order limit
 *   monitorunwind throw an object while holding its monitor, caught in a caller —
 *                 on SapMachine 25 the surgery must survive the monitor exit
 *
 * The printed strings are a test contract: `make -C npe-stub check` and
 * tests/test_agents.py grep for them verbatim.
 */
public class TestNPEEdge {

    static class SubNPE extends NullPointerException {
        SubNPE(String msg) { super(msg); }
    }

    public static void main(String[] args) throws Exception {
        String what = args.length > 0 ? args[0] : "subclass";
        switch (what) {
            case "subclass":      runSubclassCase();      break;
            case "stress":        runStressCase();        break;
            case "hash":          runHashCase();          break;
            case "escape":        runEscapeCase();        break;
            case "rethrow":       runRethrowCase();       break;
            case "threads":       runThreadsCase();       break;
            case "sameframe":     runSameFrameCase();     break;
            case "throwx":        runExplicitThrowCase(); break;
            case "monitorunwind": runMonitorUnwindCase(); break;
            default:
                System.out.println("unknown case: " + what);
                System.exit(64);
        }
        System.out.println("edge " + what + " finished");
    }

    // -- throw sites (kept tiny so the stack shape is obvious) ----------------

    /** Implicit NPE: null dereference inside a method with no catch block. */
    static void throwImplicitNpe() {
        String s = null;
        s.length();
    }

    /** Explicit `throw` inside a method with no catch block. */
    static void throwExplicit(RuntimeException e) {
        throw e;
    }

    /** Explicit `throw` while holding the object's monitor; no catch block. */
    static void throwLocked(RuntimeException e) {
        synchronized (e) {
            throw e;
        }
    }

    static void fail(String message) {
        System.out.println("BAD: " + message);
        System.exit(2);
    }

    // -- cases ----------------------------------------------------------------

    /** An NPE subclass has different markWord klass bits than exact-NPE, so
     *  the fail-closed guard must refuse the mutation and the exception must
     *  keep its real type. */
    static void runSubclassCase() {
        try {
            throw new SubNPE("sub");
        } catch (IllegalStateException e) {
            fail("subclass was translated to " + e.getClass().getName());
        } catch (NullPointerException e) {
            System.out.println("OK: subclass kept its type: " + e.getClass().getName());
        }
    }

    /** Translation must work regardless of compilation tier: 50k implicit
     *  NPEs from a hot (JIT-compiled) throw site, caught here in the caller. */
    static void runStressCase() {
        final int n = 50_000;
        int ise = 0, npe = 0, other = 0;
        for (int i = 0; i < n; i++) {
            try {
                throwImplicitNpe();
                other++;
            } catch (IllegalStateException e) {
                ise++;
            } catch (NullPointerException e) {
                npe++;
            } catch (Throwable t) {
                other++;
            }
        }
        System.out.println("stress: ise=" + ise + " npe=" + npe + " other=" + other + " of " + n);
        if (ise != n) System.exit(2);
    }

    /** The surgery replaces only the narrowKlass bits [63:42]: an identity
     *  hash installed before the throw (bits [38:8]) must survive, and the
     *  catcher (in this caller frame) must see the same object, as ISE. */
    static void runHashCase() {
        NullPointerException e = new NullPointerException("hashed");
        int h1 = System.identityHashCode(e);
        try {
            throwExplicit(e);
        } catch (IllegalStateException is) {
            int h2 = System.identityHashCode(is);
            System.out.println("hash: caught=" + is.getClass().getName()
                    + " same_obj=" + ((Object) is == (Object) e)
                    + " h1=" + h1 + " h2=" + h2
                    + (h1 == h2 ? " HASH_PRESERVED" : " HASH_LOST"));
            if (h1 != h2) System.exit(2);
        } catch (Throwable t) {
            fail("caught " + t.getClass().getName() + " same_obj=" + (t == e));
        }
    }

    /** No catch at all: the (translated) exception escapes main. The JVM must
     *  print the usual "Exception in thread main" report and exit 1. */
    static void runEscapeCase() {
        throwImplicitNpe();
        System.out.println("BAD: no exception thrown");
    }

    /** The translated object must be stable: catching the ISE and rethrowing
     *  it must not flip it back or produce a third type. */
    static void runRethrowCase() {
        try {
            try {
                throwImplicitNpe();
            } catch (IllegalStateException first) {
                throw first;
            }
        } catch (IllegalStateException second) {
            System.out.println("OK: rethrow stayed " + second.getClass().getName());
        } catch (Throwable t) {
            fail("rethrow became " + t.getClass().getName());
        }
    }

    /** 8 threads x 2000 concurrent NPEs: per-object header writes from
     *  concurrent Exception callbacks must not destabilise the JVM, and every
     *  throw must still translate. */
    static void runThreadsCase() throws InterruptedException {
        final int threads = 8;
        final int perThread = 2000;
        AtomicInteger wrongType = new AtomicInteger();
        Thread[] ts = new Thread[threads];
        for (int t = 0; t < threads; t++) {
            ts[t] = new Thread(() -> {
                for (int i = 0; i < perThread; i++) {
                    try {
                        throwImplicitNpe();
                        wrongType.incrementAndGet(); // reaching here means no exception
                        return;
                    } catch (IllegalStateException e) {
                        // expected
                    } catch (NullPointerException e) {
                        wrongType.incrementAndGet();
                        return;
                    }
                }
            });
            ts[t].start();
        }
        for (Thread t : ts) t.join();
        if (wrongType.get() != 0) {
            fail(wrongType.get() + " thread(s) saw a non-ISE NPE");
        }
        System.out.println("threads: all " + (threads * perThread) + " NPEs surfaced as ISE");
    }

    /** Documented JVMTI posting-order limit: the null dereference and the
     *  try/catch deliberately live in ONE frame, so the handler is selected
     *  by the original NPE type before the Exception event posts and the NPE
     *  catch block receives an ISE-typed object. No crash — but the quirk
     *  must stay exactly this. */
    static void runSameFrameCase() {
        try {
            String s = null;
            int n = s.length(); // implicit NPE thrown IN THIS FRAME
            System.out.println("n=" + n);
        } catch (IllegalStateException is) {
            System.out.println("sameframe: ISE_HANDLER caught=" + is.getClass().getName());
        } catch (NullPointerException npe) {
            System.out.println("sameframe: NPE_HANDLER caught=" + npe.getClass().getName());
        }
    }

    /** Same posting-order limit via an explicit `throw` statement. */
    static void runExplicitThrowCase() {
        NullPointerException e = new NullPointerException("x");
        try {
            throw e; // explicit throw IN THIS FRAME
        } catch (IllegalStateException is) {
            System.out.println("throwx: ISE_HANDLER caught=" + is.getClass().getName()
                    + " same_obj=" + ((Object) is == (Object) e));
        } catch (NullPointerException npe) {
            System.out.println("throwx: NPE_HANDLER caught=" + npe.getClass().getName()
                    + " same_obj=" + (npe == e));
        }
    }

    /** Throwing an object while holding its monitor, caught in a caller: on
     *  SapMachine 25 the mutation survives the monitor exit on unwind. (On a
     *  JVM with header-displacing monitor locking, the exit would restore the
     *  original markWord and silently revert the surgery.) */
    static void runMonitorUnwindCase() {
        NullPointerException e = new NullPointerException("locked");
        try {
            throwLocked(e);
        } catch (IllegalStateException is) {
            System.out.println("monitorunwind: ISE caught=" + is.getClass().getName()
                    + " same_obj=" + ((Object) is == (Object) e));
        } catch (NullPointerException npe) {
            System.out.println("monitorunwind: NPE caught=" + npe.getClass().getName()
                    + " same_obj=" + (npe == e) + " SURGERY_REVERTED_BY_MONITOREXIT");
        }
    }
}
