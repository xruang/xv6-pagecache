#ifndef XV6_PCACHESTAT_H
#define XV6_PCACHESTAT_H

#define PCACHE_STAT_BUCKETS 17

struct pcachestat {
  uint64 hits;
  uint64 misses;

  uint64 load_start;
  uint64 load_wait;

  uint64 mark_dirty;
  uint64 dirty_pages;
  uint64 writeback_pages;
  uint64 flush_runs;

  uint64 evict_scan;
  uint64 evict_clean;
  uint64 evict_dirty;

  uint64 bucket_lookup[PCACHE_STAT_BUCKETS];
  uint64 bucket_hit[PCACHE_STAT_BUCKETS];
  uint64 bucket_miss[PCACHE_STAT_BUCKETS];
};

#endif
