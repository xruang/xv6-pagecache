#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/vmstat.h"
#include "user/user.h"

#define PGSIZE 4096
#define NPAGES 256
#define HOTPAGES 16

int
main(void)
{
  char *base;
  struct vmstat st;
  int i, r;

  base = sbrk(NPAGES * PGSIZE);
  if(base == (char *)-1){
    printf("wstest: sbrk failed\n");
    exit(1);
  }

  for(i = 0; i < NPAGES; i++)
    base[i * PGSIZE] = (char)i;

  if(vmstat(&st) < 0){
    printf("wstest: vmstat failed\n");
    exit(1);
  }

  for(r = 0; r < 200; r++){
    for(i = 0; i < HOTPAGES; i++)
      base[i * PGSIZE]++;
  }

  if(vmstat(&st) < 0){
    printf("wstest: vmstat failed\n");
    exit(1);
  }

  printf("wstest: faults=%d swapins=%d swapouts=%d reclaimed=%d scans=%d ws=%d\n",
         (int)st.faults,
         (int)st.swapins,
         (int)st.swapouts,
         (int)st.reclaimed,
         (int)st.reclaim_scans,
         (int)st.working_set_pages);

  printf("wstest: ok\n");
  exit(0);
}
