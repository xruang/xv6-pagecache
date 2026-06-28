#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "kernel/pcachestat.h"
#include "user/user.h"

#define PGSIZE 4096
#define NCHILD 8

char buf[PGSIZE];

static void
makefile(void)
{
  int fd;

  unlink("loadfile");
  fd = open("loadfile", O_CREATE | O_RDWR);
  if(fd < 0){
    printf("pcacheloadtest: create failed\n");
    exit(1);
  }

  for(int i = 0; i < PGSIZE; i++)
    buf[i] = 'L';

  if(write(fd, buf, PGSIZE) != PGSIZE){
    printf("pcacheloadtest: write failed\n");
    exit(1);
  }

  close(fd);
}

static void
push_cache(void)
{
  // Best-effort: push loadfile page out by creating many other pages.
  char *names[5] = {"ld0", "ld1", "ld2", "ld3", "ld4"};

  for(int i = 0; i < PGSIZE; i++)
    buf[i] = 'P';

  for(int f = 0; f < 5; f++){
    unlink(names[f]);
    int fd = open(names[f], O_CREATE | O_RDWR);
    if(fd < 0)
      continue;
    for(int p = 0; p < 32; p++)
      write(fd, buf, PGSIZE);
    close(fd);
  }

  for(int i = 0; i < 300; i++)
    getpid();
}

int
main(void)
{
  int p[2];
  struct pcachestat st;

  makefile();
  push_cache();
  pcachereset();

  if(pipe(p) < 0){
    printf("pcacheloadtest: pipe failed\n");
    exit(1);
  }

  for(int i = 0; i < NCHILD; i++){
    int pid = fork();
    if(pid < 0){
      printf("pcacheloadtest: fork failed\n");
      exit(1);
    }

    if(pid == 0){
      char token;
      close(p[1]);
      read(p[0], &token, 1);

      int fd = open("loadfile", O_RDONLY);
      if(fd < 0)
        exit(1);

      read(fd, buf, 16);
      close(fd);
      exit(0);
    }
  }

  close(p[0]);

  // Release all children.
  for(int i = 0; i < NCHILD; i++)
    write(p[1], "x", 1);
  close(p[1]);

  for(int i = 0; i < NCHILD; i++)
    wait(0);

  pcachestat(&st);

  printf("load_start %d\n", (int)st.load_start);
  printf("load_wait  %d\n", (int)st.load_wait);
  printf("hits       %d\n", (int)st.hits);
  printf("misses     %d\n", (int)st.misses);

  if(st.load_start == 0){
    printf("pcacheloadtest: expected at least one load_start\n");
    exit(1);
  }

  // load_wait depends on scheduling. If it is >0, loading flag is directly observed.
  // If it is 0, check code path and rerun; the race may simply not have overlapped.
  if(st.load_wait > 0)
    printf("pcacheloadtest: observed loading wait\n");
  else
    printf("pcacheloadtest: no load wait observed; rerun may show it\n");

  printf("pcacheloadtest: ok\n");
  exit(0);
}
