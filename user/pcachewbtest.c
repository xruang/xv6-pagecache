#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "kernel/pcachestat.h"
#include "user/user.h"

#define PGSIZE 4096
#define NPAGES 48

char buf[PGSIZE];

static void
fillbuf(int p)
{
  for(int i = 0; i < PGSIZE; i++)
    buf[i] = 'A' + (p % 26);
}

static void
show(char *tag, struct pcachestat *st)
{
  printf("%s: dirty %d flush %d writeback %d mark_dirty %d\n",
         tag,
         (int)st->dirty_pages,
         (int)st->flush_runs,
         (int)st->writeback_pages,
         (int)st->mark_dirty);
}

int
main(void)
{
  struct pcachestat a, b;
  int fd;

  unlink("wbfile");
  pcachereset();

  fd = open("wbfile", O_CREATE | O_RDWR);
  if(fd < 0){
    printf("pcachewbtest: open failed\n");
    exit(1);
  }

  for(int i = 0; i < NPAGES; i++){
    fillbuf(i);
    if(write(fd, buf, PGSIZE) != PGSIZE){
      printf("pcachewbtest: write failed at page %d\n", i);
      exit(1);
    }
  }

  pcachestat(&a);
  show("after write", &a);

  // Trigger opportunistic background flush at syscall boundaries.
  for(int i = 0; i < 300; i++)
    getpid();

  pcachestat(&b);
  show("after syscalls", &b);

  if(b.flush_runs <= a.flush_runs){
    printf("pcachewbtest: expected flush_runs to increase\n");
    exit(1);
  }

  if(b.writeback_pages <= a.writeback_pages){
    printf("pcachewbtest: expected writeback_pages to increase\n");
    exit(1);
  }

  close(fd);
  printf("pcachewbtest: ok\n");
  exit(0);
}

