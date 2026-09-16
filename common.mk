# common.mk — shared build settings for all native-java-agent-hacks agents.
# Include with:  include ../../common.mk   (from experiments/<name>/)
#            or  include ../common.mk      (from top-level or hotpatch/)
# Override after inclusion as needed.

REPO_ROOT ?= $(realpath $(dir $(lastword $(MAKEFILE_LIST))))

JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')

UNAME_S := $(shell uname -s)
UNAME_M := $(shell uname -m)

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

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 $(PLATFORM_CFLAGS) -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I$(REPO_ROOT)
LDFLAGS  = $(LIB_FLAGS)
