# common.mk — shared build settings for all native-java-agent-hacks agents.
# Include with:  include ../common.mk
# Override after inclusion as needed (e.g., LDFLAGS += -lz for tty-hijack).

REPO_ROOT ?= $(realpath $(dir $(lastword $(MAKEFILE_LIST))))

JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')
JDK_INCLUDE          := $(JAVA_HOME)/include
JDK_INCLUDE_PLATFORM := $(JDK_INCLUDE)/darwin

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -fPIC -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I$(REPO_ROOT)
LDFLAGS  = -shared -undefined dynamic_lookup
