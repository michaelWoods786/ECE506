#ifndef MESIF_H
#define MESIF_H
#include "cache.h"

class MESIF : public Cache {
 public:
        MESIF(int s, int a, int b, int p, int pn):
                Cache(s, a, b, p, pn) {};
        ~MESIF() {};
        void PrRd(ulong addr, int processor_number);
        void PrWr(ulong addr, int processor_number);
        void BusRd(ulong addr);
        void BusRdX(ulong addr);
        void BusUpgr(ulong addr);
        bool writeback_needed(cache_state state);
        void PrRdDir(ulong addr, int processor_number);
        void PrWrDir(ulong addr, int processor_number);
        void signalRd(ulong addr, int processor_number);
        void signalRdX(ulong addr, int processor_number);
        void signalUpgr(ulong addr, int processor_number);
        void Int(ulong addr);
        void Inv(ulong addr);
        cache_line *allocate_line_dir(ulong addr);
};
#endif
