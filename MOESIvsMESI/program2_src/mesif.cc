#include <stdlib.h>
#include <assert.h>
#include <stdio.h>
using namespace std;
#include "main.h"
#include "mesif.h"
#include "cache.h"

void MESIF::PrRd(ulong addr, int processor_number) {
    reads++;
    current_cycle++;
    cache_line *line = find_line(addr);
    if (line == NULL || line->get_state() == I) {
        read_misses++;
        cache_line *newline = allocate_line(addr);
        bus_reads++;
        int count = sharers_exclude(addr, processor_number);
        if (count) {
            int c2c = c2c_supplier(addr, processor_number);   // M/E/F holder forwards
            if (c2c) { cache2cache++; }
            else     { memory_transactions++; }               // only S copies -> memory
            I2S++;
            newline->set_state(F);                            // newest reader takes F
        } else {
            memory_transactions++;
            I2E++;
            newline->set_state(E);
        }
        sendBusRd(addr, processor_number);                    // old M/E/F holder -> S
    } else {
        update_LRU(line);
    }
}

void MESIF::PrWr(ulong addr, int processor_number) {
    cache_state state;
    current_cycle++;
    writes++;
    cache_line *line = find_line(addr);
    if (line == NULL || line->get_state() == I) {
        write_misses++;
        cache_line *newline = allocate_line(addr);
        int c2c = c2c_supplier(addr, processor_number);
        if (c2c) { cache2cache++; }
        else     { memory_transactions++; }
        bus_readxs++;
        I2M++;
        sendBusRdX(addr, processor_number);
        newline->set_state(M);
    } else {
        state = line->get_state();
        if (state == E) {
            E2M++;
            line->set_state(M);
            update_LRU(line);
        } else if (state == M) {
            update_LRU(line);
        } else if (state == S || state == F) {
            S2M++;
            line->set_state(M);
            bus_upgrades++;
            update_LRU(line);
            sendBusUpgr(addr, processor_number);
        }
    }
}

void MESIF::BusRd(ulong addr) {
    cache_line *line = find_line(addr);
    if (line != NULL) {
        cache_state state = line->get_state();
        if (state == M) {              // Flush, memory updated
            M2S++;
            interventions++;
            flushes++;
            line->set_state(S);
        } else if (state == E) {       // FlushOpt, not a flush
            E2S++;
            line->set_state(S);
        } else if (state == F) {       // FlushOpt, hand F to new reader
            line->set_state(S);
        }
    }
}

void MESIF::BusRdX(ulong addr) {
    cache_line *line = find_line(addr);
    if (line != NULL) {
        cache_state state = line->get_state();
        if (state == M) {
            M2I++;
            flushes++;
            invalidations++;
            line->set_state(I);
        } else if (state == E || state == S || state == F) {
            invalidations++;
            line->set_state(I);
        }
    }
}

void MESIF::BusUpgr(ulong addr) {
    cache_line *line = find_line(addr);
    if (line != NULL) {
        cache_state state = line->get_state();
        if (state == S || state == F) {
            invalidations++;
            line->set_state(I);
        }
    }
}

bool MESIF::writeback_needed(cache_state state) {
    return (state == M);
}

cache_line *MESIF::allocate_line_dir(ulong addr) { return NULL; }
void MESIF::PrRdDir(ulong addr, int processor_number) { }
void MESIF::PrWrDir(ulong addr, int processor_number) { }
void MESIF::signalRd(ulong addr, int processor_number) { }
void MESIF::signalRdX(ulong addr, int processor_number) { }
void MESIF::signalUpgr(ulong addr, int processor_number) { }
void MESIF::Int(ulong addr) { }
void MESIF::Inv(ulong addr) { }
