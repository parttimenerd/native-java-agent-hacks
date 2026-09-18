include ../../common.mk

TARGETS = libjfr_gz_writer.$(LIB_EXT)

all: $(TARGETS) Demo.class

libjfr_gz_writer.$(LIB_EXT): jfr_gz_writer.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -lz -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libjfr_gz_writer.$(LIB_EXT) Demo.class
	@rm -f /tmp/jfr-gz-writer-test.jfr /tmp/jfr-gz-writer-test.jfr.gz
	@java -agentpath:$(CURDIR)/libjfr_gz_writer.$(LIB_EXT) \
	  -XX:StartFlightRecording=filename=/tmp/jfr-gz-writer-test.jfr,duration=3s \
	  -cp . Demo > /tmp/jfr_gz_writer_out.txt 2>&1 \
	  || { cat /tmp/jfr_gz_writer_out.txt; echo "FAIL: jfr-gz-writer (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" /tmp/jfr_gz_writer_out.txt \
	  && cat /tmp/jfr_gz_writer_out.txt \
	  && echo "PASS: jfr-gz-writer" \
	  || { cat /tmp/jfr_gz_writer_out.txt; echo "FAIL: jfr-gz-writer"; exit 1; }

check: test

clean:
	rm -f $(TARGETS) Demo.class /tmp/jfr_gz_writer_out.txt \
	  /tmp/jfr-gz-writer-test.jfr /tmp/jfr-gz-writer-test.jfr.gz
