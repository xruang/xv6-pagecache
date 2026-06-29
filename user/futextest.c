#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "user/uthread.h"

static volatile int flag;
static volatile int wake_count;

static void
waiter(void *arg)
{
  while(flag == 0)
    futex_wait(&flag, 0);
  __sync_fetch_and_add(&wake_count, 1);
  uthread_exit(7);
}

int
main(int argc, char **argv)
{
  uthread_t t;
  int status = 0;

  printf("futextest: start\n");

  if(uthread_create(&t, waiter, 0) < 0){
    printf("futextest: create failed\n");
    exit(1);
  }

  sleep(5);
  flag = 1;
  __sync_synchronize();
  if(futex_wake(&flag, 1) != 1){
    printf("futextest: wake failed\n");
    exit(1);
  }

  if(uthread_join(&t, &status) < 0 || status != 7){
    printf("futextest: join/status failed\n");
    exit(1);
  }
  if(wake_count != 1){
    printf("futextest: bad wake_count %d\n", wake_count);
    exit(1);
  }

  printf("futextest: ok\n");
  exit(0);
}
