include ../common.mk

JAR   = target/math-live-1.0-jar-with-dependencies.jar
AGENT = agent/build/libmath_live.$(LIB_EXT)

.PHONY: all run run-xint test check clean

all: $(JAR) $(AGENT)

$(JAR): pom.xml src/main/java/MathCalc.java
	mvn package -q

$(AGENT): $(wildcard agent/*.cpp agent/*.h) $(HOTPATCH_H)
	$(MAKE) -C agent JAVA_HOME=$(JAVA_HOME)

# Normal run: interpreter-only patches work in the REPL;
# JIT-compiled call sites bypass the stubs.
run: all
	java -agentpath:$(CURDIR)/$(AGENT) -jar $(JAR)

# Interpreter-only run: -Xint disables the JIT entirely so the
# Method* stubs intercept every call site in the whole JVM.
# ~10-50x slower but patches are universally effective.
run-xint: all
	java -Xint -agentpath:$(CURDIR)/$(AGENT) -jar $(JAR)

# Playwright browser tests — requires `make run` in another terminal first.
test: all
	cd $(CURDIR) && npm ci && npx playwright test

# Self-contained check: REPL smoke without the agent, then a headless
# interception proof (HTTP control API overrides Math.random with a fixed
# value and the REPL must print "= 0.420000"). No browser or second terminal
# needed; the agent listens on a free port so parallel runs do not collide. Math.random is used because JLine itself calls Math.min/max/abs for
# terminal geometry — a "return 0" patch would break the REPL's rendering mid-
# test.
check: all
	python3 $(CURDIR)/check_headless.py $(CURDIR)/$(JAR) $(CURDIR)/$(AGENT)

clean:
	mvn -q clean
	$(MAKE) -C agent clean
