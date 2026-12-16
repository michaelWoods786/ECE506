/************************************************************
    Course      : CSC/ECE 506 (Fall 2026)
    Source      : mesi.cc
    Purpose     : MESI (M, E, S, I) coherence protocol.
    Note        : This is the WRITE-INVALIDATE BASELINE handed to
                  students. Their task is to extend it to MESIF by
                  adding the Forward (F) state.
*************************************************************/
#include <stdlib.h>
#include <assert.h>
#include <stdio.h>
using namespace std;
#include "main.h"
#include "mesi.h"
#include "cache.h"

/* ============================================================
   BUS-BASED (SNOOPING) MESI
   c2c_supplier() counts holders in {M, O, E} — an S copy cannot supply,
   so memory serves S-only reads.
   ============================================================ */

void MESI::PrRd(ulong addr, int processor_number) {
    reads++;
    current_cycle++;
    cache_line *line = find_line(addr);
    if (line == NULL || line->get_state() == I) {
        read_misses++;
        cache_line *newline = allocate_line(addr);
        bus_reads++;
        int count = sharers_exclude(addr, processor_number);
        if (count) {
            int c2c = c2c_supplier(addr, processor_number);   // M/E holder forwards
            if (c2c) { cache2cache++; }
            else     { memory_transactions++; }               // only S copies -> memory
            I2S++;
            newline->set_state(S);
        } else {
            memory_transactions++;
            I2E++;
            newline->set_state(E);
        }
        sendBusRd(addr, processor_number);
    } else {
        update_LRU(line);
    }
}

void MESI::PrWr(ulong addr, int processor_number) {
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
        if (state == E) {              // silent E->M
            E2M++;
            line->set_state(M);
            update_LRU(line);
        } else if (state == M) {
            update_LRU(line);
        } else if (state == S) {       // S->M needs to invalidate other sharers
            S2M++;
            line->set_state(M);
            bus_upgrades++;
            update_LRU(line);
            sendBusUpgr(addr, processor_number);
        }
    }
}

void MESI::BusRd(ulong addr) {
    cache_state state;
    cache_line *line = find_line(addr);
    if (line != NULL) {
        state = line->get_state();
        if (state == M) {
            M2S++;
            interventions++;
            flushes++;
            line->set_state(S);
        } else if (state == E) {
            E2S++;
            line->set_state(S);
        }
        // S stays S
    }
}

void MESI::BusRdX(ulong addr) {
    cache_state state;
    cache_line *line = find_line(addr);
    if (line != NULL) {
        state = line->get_state();
        if (state == M) {
            M2I++;
            flushes++;
            invalidations++;
            line->set_state(I);
        } else if (state == E || state == S) {
            invalidations++;
            line->set_state(I);
        }
    }
}

void MESI::BusUpgr(ulong addr) {
    cache_state state;
    cache_line *line = find_line(addr);
    if (line != NULL) {
        state = line->get_state();
        if (state == S) {
            invalidations++;
            line->set_state(I);
        }
    }
}

bool MESI::writeback_needed(cache_state state) {
    return (state == M);
}

/* ============================================================
   DIRECTORY-BASED (DSM) interface  —  not part of this assignment.
   Cache declares PrRdDir/PrWrDir pure virtual, so empty stubs are needed
   for the class to be instantiable; the simulator is only run as "smp".
   ============================================================ */
cache_line *MESI::allocate_line_dir(ulong addr) { return NULL; }
void MESI::PrRdDir(ulong addr, int processor_number) { }
void MESI::PrWrDir(ulong addr, int processor_number) { }
void MESI::signalRd(ulong addr, int processor_number) { }
void MESI::signalRdX(ulong addr, int processor_number) { }
void MESI::signalUpgr(ulong addr, int processor_number) { }
void MESI::Int(ulong addr) { }
void MESI::Inv(ulong addr) { }
void MESI::notifyCtrl(ulong addr) { }
