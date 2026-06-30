#ifndef XV6_VMSTAT_H
#define XV6_VMSTAT_H

struct vmstat {
  uint64 faults;
  uint64 swapins;
  uint64 swapouts;
  uint64 reclaimed;
  uint64 reclaim_scans;
  uint64 working_set_pages;
};

#endif
