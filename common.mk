# common.mk — shared build settings for all native-java-agent-hacks agents.
# Include with:  include ../../common.mk   (from experiments/<name>/)
#            or  include ../common.mk      (from top-level or hotpatch/)
# Override after inclusion as needed.

REPO_ROOT ?= $(realpath $(dir $(lastword $(MAKEFILE_LIST))))

# Shared-prerequisite sentinel for agent build rules — every agent dylib rule
# should list $(HOTPATCH_H) so shared-header edits trigger fleet rebuilds.
# Tracks ALL hotpatch headers (hotpatch.h, hotpatch_jni.h, …), not just
# hotpatch.h — a hotpatch_jni.h-only edit previously left dylibs stale.
HOTPATCH_H := $(wildcard $(REPO_ROOT)/hotpatch/*.h)

JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')

# Cross-JDK compatibility: compile Java demo/test classes to a broadly
# supported class-file version so the same .class files run on JDK 21+.
# Override with JAVAC_FLAGS= (empty) or JAVAC_FLAGS=--release 25 as needed.
JAVAC_FLAGS ?= --release 21

UNAME_S := $(shell uname -s)

ifeq ($(UNAME_S),Darwin)
    LIB_EXT          = dylib
    LIB_FLAGS        = -dynamiclib -undefined dynamic_lookup
    PLATFORM_CFLAGS  =
    JDK_INCLUDE_PLATFORM := $(JAVA_HOME)/include/darwin
else
    LIB_EXT          = so
    LIB_FLAGS        = -shared -fPIC
    PLATFORM_CFLAGS  = -fPIC
    JDK_INCLUDE_PLATFORM := $(JAVA_HOME)/include/linux
endif

JDK_INCLUDE := $(JAVA_HOME)/include

# AGENTS.md mandates clang++. `CXX ?=` would never apply because make predefines
# CXX=c++, so only override the built-in default (an explicit CXX= still wins).
ifeq ($(origin CXX),default)
    CXX = clang++
endif
CXXFLAGS = -std=c++17 -O1 $(PLATFORM_CFLAGS) -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I$(REPO_ROOT)
LDFLAGS  = $(LIB_FLAGS)

# HP_TMP_ROOT(<agent>) — mint a scratch-file path prefix unique to this make
# invocation. pytest runs `make test` concurrently in the gate
# sweep; agents that assert on captured demo output via FIXED /tmp file names
# interleave into one another's files and flake.  `mktemp -u` only mints a
# name (no file is created), so referencing the prefix in non-test goals is
# harmless.  Simple-expand it once per agent Makefile:
#     HP_TMP := $(call HP_TMP_ROOT,suspend-immunity)
# then write test logs/dumps to "$(HP_TMP).out" etc.
HP_TMP_ROOT = $(shell mktemp -u /tmp/hp-$(1).XXXXXXXX)
