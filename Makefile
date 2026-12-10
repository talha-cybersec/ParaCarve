# ParaCarve build
#   make          build all versions: sequential, OpenMP, MPI, hybrid MPI+OpenMP
#                 (MPI versions are skipped with a note if mpicc is not installed)
#   make test     correctness test on a small generated image
#   make clean

CC       ?= gcc
CFLAGS   ?= -O2 -g -std=c11 -Wall -Wextra -Wpedantic
CPPFLAGS += -D_GNU_SOURCE -Isrc/common
LDLIBS   += -lm

COMMON_SRC := $(wildcard src/common/*.c)
COMMON_HDR := $(wildcard src/common/*.h)

MPICC    ?= mpicc
HAVE_MPI := $(shell command -v $(MPICC) >/dev/null 2>&1 && echo yes)

BINS := build/paracarve-seq build/paracarve-omp
ifeq ($(HAVE_MPI),yes)
BINS += build/paracarve-mpi build/paracarve-hybrid
endif

all: $(BINS)
ifneq ($(HAVE_MPI),yes)
	@echo "note: mpicc not found - MPI versions skipped (sudo apt install libopenmpi-dev openmpi-bin)"
endif

build/paracarve-seq: $(COMMON_SRC) $(COMMON_HDR) src/seq/main.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(COMMON_SRC) src/seq/main.c $(LDLIBS)

build/paracarve-omp: $(COMMON_SRC) $(COMMON_HDR) src/omp/main.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -fopenmp -o $@ $(COMMON_SRC) src/omp/main.c $(LDLIBS)

build/paracarve-mpi: $(COMMON_SRC) $(COMMON_HDR) src/mpi/main.c
	@mkdir -p build
	$(MPICC) $(CPPFLAGS) $(CFLAGS) -pthread -o $@ $(COMMON_SRC) src/mpi/main.c $(LDLIBS)

build/paracarve-hybrid: $(COMMON_SRC) $(COMMON_HDR) src/mpi/main.c
	@mkdir -p build
	$(MPICC) $(CPPFLAGS) $(CFLAGS) -pthread -fopenmp -o $@ $(COMMON_SRC) src/mpi/main.c $(LDLIBS)

test: all
	./tests/run_tests.sh

clean:
	rm -rf build

.PHONY: all test clean
