#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "kernel/pcachestat.h"
#include "user/user.h"

#define PGSIZE 4096
#define NFILES 12

char buf[PGSIZE];
char *names[NFILES] = {
  "bk0", "bk1", "bk2", "bk3",
  "bk4", "bk5", "bk6", "bk7",
  "bk8", "bk9", "bk10", "bk11"
};

int
main(void)
{
  struct pcachestat st;
  int nonzero = 0;

  for(int i = 0; i < PGSIZE; i++)
    buf[i] = 'x';

  for(int i = 0; i < NFILES; i++)
    unlink(names[i]);

  pcachereset();

  for(int i = 0; i < NFILES; i++){
    int fd = open(names[i], O_CREATE | O_RDWR);
    if(fd < 0){
      printf("pcachebucktest: open failed\n");
      exit(1);
    }
    write(fd, buf, PGSIZE);
    close(fd);
  }

  for(int i = 0; i < NFILES; i++){
    int fd = open(names[i], O_RDONLY);
    if(fd < 0){
      printf("pcachebucktest: reopen failed\n");
      exit(1);
    }
    read(fd, buf, PGSIZE);
    close(fd);
  }

  pcachestat(&st);

  for(int i = 0; i < PCACHE_STAT_BUCKETS; i++){
    if(st.bucket_lookup[i]){
      nonzero++;
      printf("bucket %d lookup %d hit %d miss %d\n",
             i,
             (int)st.bucket_lookup[i],
             (int)st.bucket_hit[i],
             (int)st.bucket_miss[i]);
    }
  }

  if(nonzero < 2){
    printf("pcachebucktest: expected multiple active buckets\n");
    exit(1);
  }

  printf("pcachebucktest: ok, active buckets %d\n", nonzero);
  exit(0);
}
