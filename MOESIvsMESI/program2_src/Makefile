CC = g++ -std=c++0x
OPT = -O3 -g
WARN = -Wall
#ERR = -Werror

CFLAGS = $(OPT) $(WARN) $(ERR) $(INC) $(LIB)

SIM_SRC = main.cc cache.cc io_function.cc msi.cc mosi.cc moesi.cc mi.cc MSI_up.cc firefly.cc mesi.cc writethrough.cc directory.cc fbv.cc ssci.cc dragon.cc mesif.cc
SIM_OBJ = main.o cache.o io_function.o msi.o mosi.o moesi.o mi.o MSI_up.o firefly.o mesi.o writethrough.o directory.o fbv.o ssci.o dragon.o mesif.o

# Trace profiler (plain C, separate from the simulator)
PROF_CC = gcc
PROF_CFLAGS = -O2 -Wall

all: simulate_cache block_profile
	@echo "Compilation Done ---> nothing else to make :) "

simulate_cache: $(SIM_OBJ)
	$(CC) -o simulate_cache $(CFLAGS) $(SIM_OBJ) -lm
	@echo "---------------------------------------------------------------"
	@echo "-----------FA2017-506 BUS BASED CACHE SIMULATOR     -----------"
	@echo "---------------------------------------------------------------"

block_profile: block_profile.c
	$(PROF_CC) $(PROF_CFLAGS) -o block_profile block_profile.c

.cc.o:
	$(CC) $(CFLAGS)  -c $*.cc

clean:
	rm -f *.o simulate_cache block_profile
