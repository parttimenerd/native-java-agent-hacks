JAR     = target/math-live-1.0-jar-with-dependencies.jar
DYLIB   = agent/libmath_live.dylib

.PHONY: all run run-xint test check clean

all: $(JAR) $(DYLIB)

$(JAR): pom.xml src/main/java/MathCalc.java
	mvn package -q

$(DYLIB): agent/math_live_agent.cpp $(HOTPATCH_H)
	$(MAKE) -C agent

# Normal run: interpreter-only patches work in the REPL;
# JIT-compiled call sites bypass the stubs.
run: all
	java -agentpath:$(CURDIR)/$(DYLIB) -jar $(JAR)

# Interpreter-only run: -Xint disables the JIT entirely so the
# Method* stubs intercept every call site in the whole JVM.
# ~10-50x slower but patches are universally effective.
run-xint: all
	java -Xint -agentpath:$(CURDIR)/$(DYLIB) -jar $(JAR)

# Playwright browser tests — requires `make run` in another terminal first.
test: all
	cd $(CURDIR) && npm ci && npx playwright test

# Self-contained check: REPL smoke without the agent, then a headless
# interception proof (HTTP control API overrides Math.random with a fixed
# value and the REPL must print "= 0.420000"). No browser or second terminal
# needed. Math.random is used because JLine itself calls Math.min/max/abs for
# terminal geometry — a "return 0" patch would break the REPL's rendering mid-
# test.
check: all
	python3 $(CURDIR)/check_headless.py $(CURDIR)/$(JAR) $(CURDIR)/$(DYLIB)

clean:
	mvn -q clean
	$(MAKE) -C agent clean
