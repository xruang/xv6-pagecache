#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "user/uthread.h"

#define NTHREAD 8
#define NLOOP   2000

static uthread_mutex_t lock = UTHREAD_MUTEX_INITIALIZER;
static uthread_cond_t cond = UTHREAD_COND_INITIALIZER;
static int counter;
static int done;

static void
worker(void *arg)
{
  int id = (int)(uint64)arg;

  for(int i = 0; i < NLOOP; i++){
    uthread_mutex_lock(&lock);
    counter++;
    uthread_mutex_unlock(&lock);
  }

  uthread_mutex_lock(&lock);
  done++;
  uthread_cond_signal(&cond);
  uthread_mutex_unlock(&lock);

  uthread_exit(100 + id);
}

int
main(int argc, char **argv)
{
  uthread_t th[NTHREAD];
  int status;

  printf("threadtest: start\n");

  for(int i = 0; i < NTHREAD; i++){
    if(uthread_create(&th[i], worker, (void*)(uint64)i) < 0){
      printf("threadtest: create failed at %d\n", i);
      exit(1);
    }
  }

  uthread_mutex_lock(&lock);
  while(done != NTHREAD)
    uthread_cond_wait(&cond, &lock);
  uthread_mutex_unlock(&lock);

  for(int i = 0; i < NTHREAD; i++){
    status = -1;
    if(uthread_join(&th[i], &status) < 0){
      printf("threadtest: join failed at %d\n", i);
      exit(1);
    }
    if(status != 100 + i){
      printf("threadtest: bad status %d for %d\n", status, i);
      exit(1);
    }
  }

  if(counter != NTHREAD * NLOOP){
    printf("threadtest: bad counter %d\n", counter);
    exit(1);
  }

  printf("threadtest: ok\n");
  exit(0);
}
