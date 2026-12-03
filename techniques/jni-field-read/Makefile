include ../../common.mk

HP_TMP := $(call HP_TMP_ROOT,jni-field-read)

TARGETS = libjni_field_read.$(LIB_EXT)

all: $(TARGETS) Demo.class

libjni_field_read.$(LIB_EXT): jni_field_read.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: $(TARGETS) Demo.class
	@echo "=== jni-field-read: JNI GetFieldID/GetLongField bridge demo ==="
	java -agentpath:$(CURDIR)/libjni_field_read.$(LIB_EXT) -cp . Demo 2>&1

check: $(TARGETS) Demo.class
	@java -agentpath:$(CURDIR)/libjni_field_read.$(LIB_EXT) -cp . Demo > $(HP_TMP).out 2>&1; RC=$$?; \
	[ $$RC -eq 0 ] || { cat $(HP_TMP).out; echo "FAIL: jni-field-read (demo exit)"; exit 1; }; \
	grep -q "DEMO-PASS" $(HP_TMP).out \
	  && grep -q "PASS" $(HP_TMP).out \
	  && echo "PASS: jni-field-read" \
	  || { cat $(HP_TMP).out; echo "FAIL: jni-field-read"; exit 1; }

clean:
	rm -f $(TARGETS) Demo.class /tmp/hp-jni-field-read.*
