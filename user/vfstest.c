#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "user/user.h"

static char buf[512];

static int
streq(char *a, char *b)
{
  while(*a && *b && *a == *b){
    a++;
    b++;
  }
  return *a == 0 && *b == 0;
}

static void
itoa(int x, char *out)
{
  char tmp[16];
  int i = 0;
  int j = 0;

  if(x == 0){
    out[0] = '0';
    out[1] = 0;
    return;
  }

  while(x > 0){
    tmp[i++] = '0' + x % 10;
    x /= 10;
  }
  while(i > 0)
    out[j++] = tmp[--i];
  out[j] = 0;
}

static void
mkpidpath(char *path, int pid, char *tail)
{
  char num[16];
  char *p;

  strcpy(path, "/proc/");
  itoa(pid, num);
  p = path + strlen(path);
  strcpy(p, num);
  p = path + strlen(path);
  strcpy(p, tail);
}

static int
read_some(char *path)
{
  int fd;
  int n;

  fd = open(path, O_RDONLY);
  if(fd < 0){
    printf("vfstest: open %s failed\n", path);
    return -1;
  }

  memset(buf, 0, sizeof(buf));
  n = read(fd, buf, sizeof(buf) - 1);
  close(fd);

  if(n <= 0){
    printf("vfstest: read %s failed n=%d\n", path, n);
    return -1;
  }

  printf("vfstest: %s ok, %d bytes\n", path, n);
  return 0;
}

static void
test_procfs(void)
{
  char path[64];
  int fd;

  if(read_some("/proc/uptime") < 0)
    exit(1);
  if(read_some("/proc/meminfo") < 0)
    exit(1);
  if(read_some("/proc/pagecache") < 0)
    exit(1);

  mkpidpath(path, getpid(), "/status");
  if(read_some(path) < 0)
    exit(1);

  fd = open("/proc/meminfo", O_WRONLY);
  if(fd >= 0){
    if(write(fd, "x", 1) >= 0){
      printf("vfstest: write to /proc/meminfo unexpectedly succeeded\n");
      exit(1);
    }
    close(fd);
  }

  printf("vfstest: procfs ok\n");
}

static void
test_tmpfs_basic(void)
{
  int fd;
  int n;

  unlink("/tmp/vfs_a");

  fd = open("/tmp/vfs_a", O_CREATE | O_RDWR);
  if(fd < 0){
    printf("vfstest: create /tmp/vfs_a failed\n");
    exit(1);
  }
  if(write(fd, "hello", 5) != 5){
    printf("vfstest: write /tmp/vfs_a failed\n");
    exit(1);
  }
  close(fd);

  fd = open("/tmp/vfs_a", O_RDONLY);
  if(fd < 0){
    printf("vfstest: reopen /tmp/vfs_a failed\n");
    exit(1);
  }
  memset(buf, 0, sizeof(buf));
  n = read(fd, buf, sizeof(buf));
  close(fd);

  if(n != 5 || !streq(buf, "hello")){
    printf("vfstest: tmpfs content mismatch n=%d buf=%s\n", n, buf);
    exit(1);
  }

  unlink("/tmp/vfs_a");
  printf("vfstest: tmpfs basic ok\n");
}

static void
test_tmpfs_dir(void)
{
  int fd;

  unlink("/tmp/vfs_d/file");
  unlink("/tmp/vfs_d");

  if(mkdir("/tmp/vfs_d") < 0){
    printf("vfstest: mkdir /tmp/vfs_d failed\n");
    exit(1);
  }

  fd = open("/tmp/vfs_d/file", O_CREATE | O_RDWR);
  if(fd < 0){
    printf("vfstest: create /tmp/vfs_d/file failed\n");
    exit(1);
  }
  write(fd, "dir", 3);
  close(fd);

  if(read_some("/tmp/vfs_d/file") < 0)
    exit(1);

  unlink("/tmp/vfs_d/file");
  unlink("/tmp/vfs_d");
  printf("vfstest: tmpfs dir ok\n");
}

static void
test_tmpfs_unlink_open(void)
{
  int fd;
  int rd;
  int n;

  unlink("/tmp/vfs_live");

  fd = open("/tmp/vfs_live", O_CREATE | O_RDWR);
  if(fd < 0){
    printf("vfstest: create live failed\n");
    exit(1);
  }
  if(write(fd, "abc", 3) != 3){
    printf("vfstest: write live failed\n");
    exit(1);
  }

  rd = open("/tmp/vfs_live", O_RDONLY);
  if(rd < 0){
    printf("vfstest: second open live failed\n");
    exit(1);
  }

  if(unlink("/tmp/vfs_live") < 0){
    printf("vfstest: unlink live failed\n");
    exit(1);
  }

  memset(buf, 0, sizeof(buf));
  n = read(rd, buf, sizeof(buf));
  if(n != 3 || !streq(buf, "abc")){
    printf("vfstest: unlink-open content mismatch n=%d buf=%s\n", n, buf);
    exit(1);
  }

  close(rd);
  close(fd);
  printf("vfstest: tmpfs unlink-open ok\n");
}

int
main(void)
{
  test_procfs();
  test_tmpfs_basic();
  test_tmpfs_dir();
  test_tmpfs_unlink_open();
  printf("vfstest: all ok\n");
  exit(0);
}

