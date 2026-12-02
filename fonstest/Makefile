# fonstest - fontstash line breaking (fonsBreakLines) tests (see fonstest.cpp)
# make [NVGSRC=<nanovgXC src dir>] [BUILDDIR=<dir>] [DEBUG=1] [SANITIZE=address|undefined]
# make test [RUNS=<number of random strings>]: run fixed cases, then RUNS (default 100000) random strings
# - NVGSRC selects the fontstash.h under test; stb_truetype and the default font always come from the working
#  tree nanovgXC

NVGXC := $(abspath ../../nanovgXC)
NVGSRC ?= $(NVGXC)/src
DEBUG ?= 0
ifneq ($(DEBUG), 0)
  OPT = -g -O0
  BUILDTYPE = Debug
else
  OPT = -g -O2
  BUILDTYPE = Release
endif
BUILDDIR ?= $(BUILDTYPE)
RUNS ?= 100000

CXX = g++
LIBS = -lm
ifneq ($(SANITIZE),)
  OPT += -fsanitize=$(SANITIZE) -fno-omit-frame-pointer
  LIBS += -fsanitize=$(SANITIZE)
endif
CXXFLAGS = $(OPT) -std=c++14 -MMD -MP -Wall -Wno-unused-function
CPPFLAGS = -I$(NVGSRC) -isystem $(NVGXC)/example/stb -DFONSTEST_FONT='"$(NVGXC)/example/fonts/Roboto-Regular.ttf"'

TARGET = $(BUILDDIR)/fonstest

all: $(TARGET)

$(TARGET): $(BUILDDIR)/fonstest.o
	$(CXX) -o $@ $^ $(LIBS)

$(BUILDDIR)/fonstest.o: fonstest.cpp | $(BUILDDIR)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c -o $@ $<

$(BUILDDIR):
	mkdir -p $@

test: $(TARGET)
	$(TARGET) "" $(RUNS)

clean:
	rm -rf $(BUILDDIR)

.PHONY: all test clean

-include $(BUILDDIR)/fonstest.d
