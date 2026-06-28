#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "kernel/pcachestat.h"
#include "user/user.h"

#define PGSIZE 4096
#define NFILES 5
#define NPAGES_PER_FILE 32

char buf[PGSIZE];
char *names[NFILES] = {
  "ev0", "ev1", "ev2", "ev3", "ev4"
};

static void
fillbuf(int seed)
{
  for(int i = 0; i < PGSIZE; i++)
    buf[i] = 'a' + (seed % 26);
}

int
main(void)
{
  struct pcachestat st;

  for(int i = 0; i < NFILES; i++)
    unlink(names[i]);

  pcachereset();

  // Total pages = 5 * 32 = 160 pages.
  // If NPCACHE = 128, this must trigger CLOCK reclaim.
  for(int f = 0; f < NFILES; f++){
    int fd = open(names[f], O_CREATE | O_RDWR);
    if(fd < 0){
      printf("pcacheevicttest: open failed\n");
      exit(1);
    }

    for(int p = 0; p < NPAGES_PER_FILE; p++){
      fillbuf(f * 100 + p);
      if(write(fd, buf, PGSIZE) != PGSIZE){
        printf("pcacheevicttest: write failed f=%d p=%d\n", f, p);
        exit(1);
      }
    }

    close(fd);
  }

  for(int i = 0; i < 300; i++)
    getpid();

  pcachestat(&st);

  printf("evict_scan  %d\n", (int)st.evict_scan);
  printf("evict_clean %d\n", (int)st.evict_clean);
  printf("evict_dirty %d\n", (int)st.evict_dirty);
  printf("writeback   %d\n", (int)st.writeback_pages);

  if(st.evict_scan == 0){
    printf("pcacheevicttest: expected evict_scan > 0\n");
    exit(1);
  }

  if(st.evict_clean + st.evict_dirty == 0){
    printf("pcacheevicttest: expected some eviction\n");
    exit(1);
  }

  printf("pcacheevicttest: ok\n");
  exit(0);
}
