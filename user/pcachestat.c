#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/pcachestat.h"
#include "user/user.h"

static void
printstat(struct pcachestat *st)
{
  printf("hits            %d\n", (int)st->hits);
  printf("misses          %d\n", (int)st->misses);
  printf("load_start      %d\n", (int)st->load_start);
  printf("load_wait       %d\n", (int)st->load_wait);
  printf("mark_dirty      %d\n", (int)st->mark_dirty);
  printf("dirty_pages     %d\n", (int)st->dirty_pages);
  printf("writeback_pages %d\n", (int)st->writeback_pages);
  printf("flush_runs      %d\n", (int)st->flush_runs);
  printf("evict_scan      %d\n", (int)st->evict_scan);
  printf("evict_clean     %d\n", (int)st->evict_clean);
  printf("evict_dirty     %d\n", (int)st->evict_dirty);

  for(int i = 0; i < PCACHE_STAT_BUCKETS; i++){
    if(st->bucket_lookup[i] || st->bucket_hit[i] || st->bucket_miss[i]){
      printf("bucket %d lookup %d hit %d miss %d\n",
             i,
             (int)st->bucket_lookup[i],
             (int)st->bucket_hit[i],
             (int)st->bucket_miss[i]);
    }
  }
}

int
main(int argc, char **argv)
{
  struct pcachestat st;

  if(argc > 1 && argv[1][0] == '-' && argv[1][1] == 'r'){
    pcachereset();
    printf("pcachestat: reset\n");
    exit(0);
  }

  if(pcachestat(&st) < 0){
    printf("pcachestat: syscall failed\n");
    exit(1);
  }

  printstat(&st);
  exit(0);
}
