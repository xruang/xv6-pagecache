#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "user/user.h"

static void
fail(char *s)
{
  printf("pcachetest: %s\n", s);
  exit(1);
}

int
main(void)
{
  int fd;
  char buf[16];

  unlink("pctest");

  fd = open("pctest", O_CREATE | O_RDWR);
  if(fd < 0)
    fail("open failed");

  if(write(fd, "hello", 5) != 5)
    fail("initial write failed");

  char *p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if((uint64)p == (uint64)-1)
    fail("mmap failed");

  if(p[0] != 'h' || p[1] != 'e' || p[4] != 'o')
    fail("mmap did not see write data");

  p[0] = 'H';
  p[1] = 'I';

  close(fd);

  fd = open("pctest", O_RDWR);
  if(fd < 0)
    fail("reopen failed");

  memset(buf, 0, sizeof(buf));
  if(read(fd, buf, 5) != 5)
    fail("read failed");

  if(buf[0] != 'H' || buf[1] != 'I' || buf[4] != 'o')
    fail("read did not see mmap update");

  if(munmap(p, 4096) < 0)
    fail("munmap failed");

  close(fd);

  fd = open("pctest", O_RDWR);
  if(fd < 0)
    fail("final reopen failed");

  memset(buf, 0, sizeof(buf));
  if(read(fd, buf, 5) != 5)
    fail("final read failed");

  if(buf[0] != 'H' || buf[1] != 'I' || buf[4] != 'o')
    fail("disk writeback wrong");

  close(fd);
  printf("pcachetest: ok\n");
  exit(0);
}
