include ../../common.mk

TARGETS = libattach_audit.$(LIB_EXT)

all: $(TARGETS) Demo.class

libattach_audit.$(LIB_EXT): attach_audit.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libattach_audit.$(LIB_EXT) Demo.class
	@java -agentpath:$(CURDIR)/libattach_audit.$(LIB_EXT) -cp . Demo > /tmp/attach_audit_out.txt 2>&1 \
	  || { cat /tmp/attach_audit_out.txt; echo "FAIL: attach-audit (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/attach_audit_out.txt \
	  && grep -q "ATTACH-AUDIT total=5" /tmp/attach_audit_out.txt \
	  && grep -q "threadPrint=3" /tmp/attach_audit_out.txt \
	  && grep -q "internal=2" /tmp/attach_audit_out.txt \
	  && grep -Eq "JFR file size=[1-9][0-9]*" /tmp/attach_audit_out.txt \
	  && grep -q "\[attach-audit\] seq=1 cmd=Thread.print source=AttachAPI(2) phase=before" /tmp/attach_audit_out.txt \
	  && cat /tmp/attach_audit_out.txt \
	  && echo "PASS: attach-audit" \
	  || { cat /tmp/attach_audit_out.txt; echo "FAIL: attach-audit"; exit 1; }

check: test

clean:
	rm -f $(TARGETS) Demo.class /tmp/attach_audit_out.txt /tmp/attach-audit.jfr