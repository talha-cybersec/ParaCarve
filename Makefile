# ParaCarve build
#   make          build all versions available so far (sequential + OpenMP)
#   make test     correctness test on a small generated image
#   make clean

CC       ?= gcc
CFLAGS   ?= -O2 -g -std=c11 -Wall -Wextra -Wpedantic
CPPFLAGS += -D_GNU_SOURCE -Isrc/common
LDLIBS   += -lm

COMMON_SRC := $(wildcard src/common/*.c)
COMMON_HDR := $(wildcard src/common/*.h)

BINS := build/paracarve-seq build/paracarve-omp

all: $(BINS)

build/paracarve-seq: $(COMMON_SRC) $(COMMON_HDR) src/seq/main.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(COMMON_SRC) src/seq/main.c $(LDLIBS)

build/paracarve-omp: $(COMMON_SRC) $(COMMON_HDR) src/omp/main.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -fopenmp -o $@ $(COMMON_SRC) src/omp/main.c $(LDLIBS)

test: all
	./tests/run_tests.sh

clean:
	rm -rf build

.PHONY: all test clean
