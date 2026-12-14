# jni-field-read — JVMTI agent that reads Thread.eetop and writes Thread.name
# through JNI field accessors; Demo.java verifies the write from Java.
include ../../common.mk

BUILD_DIR  = build
TARGET     = $(BUILD_DIR)/libjni_field_read.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/Demo.class
HP_TMP    := $(call HP_TMP_ROOT,jni-field-read)

.PHONY: all test check clean

all: $(TARGET) $(DEMO_CLASS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TARGET): jni_field_read.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(DEMO_CLASS): Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

# Demo.java exits non-zero unless the agent's Thread.name write is visible.
test: $(TARGET) $(DEMO_CLASS)
	@echo "=== jni-field-read: JNI field read (Thread.eetop) + write (Thread.name) demo ==="
	java -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) Demo 2>&1

# Additionally asserts the agent's eetop check and the VMDeath restore.
check: $(TARGET) $(DEMO_CLASS)
	@java -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) Demo > $(HP_TMP).out 2>&1; RC=$$?; \
	[ $$RC -eq 0 ] || { cat $(HP_TMP).out; echo "FAIL: jni-field-read (demo exit $$RC)"; exit 1; }; \
	grep -q "eetop is non-null and 8-byte aligned: PASS" $(HP_TMP).out \
	  && grep -q "DEMO-PASS" $(HP_TMP).out \
	  && grep -q "VMDeath: restored Thread.name to 'main'" $(HP_TMP).out \
	  || { cat $(HP_TMP).out; echo "FAIL: jni-field-read"; exit 1; }; \
	rm -f $(HP_TMP).out; echo "PASS: jni-field-read"

clean:
	rm -rf $(BUILD_DIR)
	rm -f /tmp/hp-jni-field-read.*
