include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,suspend-immunity)

TARGET = $(BUILD_DIR)/libsuspend_immunity.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/Demo.class

all: $(TARGET) $(DEMO_CLASS)

$(TARGET): suspend_immunity.cpp $(HOTPATCH_H) slots.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(DEMO_CLASS): Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

test: $(TARGET) $(DEMO_CLASS)
	@echo "=== suspend-immunity: SuspendThreadHandshake::do_thread vtable patch ==="
	java -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) Demo 2>&1

check: $(TARGET) $(DEMO_CLASS)
	@java -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) Demo > $(HP_TMP).out 2>&1; \
	if grep -q "DEMO-PASS" $(HP_TMP).out \
	   && grep -q "dropped SuspendThreadHandshake" $(HP_TMP).out \
	   && grep -q "patch reverted on VMDeath" $(HP_TMP).out; then \
	  rm -f $(HP_TMP).out; echo "PASS: suspend-immunity"; \
	else cat $(HP_TMP).out; rm -f $(HP_TMP).out; echo "FAIL: suspend-immunity"; exit 1; fi

clean:
	rm -rf $(BUILD_DIR)
	rm -f /tmp/hp-suspend-immunity.*
