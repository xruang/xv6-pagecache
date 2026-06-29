#include "kernel/types.h"
#include "user/user.h"
#include "user/uthread.h"

struct uthread_start {
  void (*fn)(void *);
  void *arg;
};

static void
uthread_boot(void *x)
{
  struct uthread_start *st = (struct uthread_start*)x;
  void (*fn)(void *) = st->fn;
  void *arg = st->arg;

  fn(arg);
  texit(0);
}

static void
uthread_touch_stack(uint64 base, uint64 size)
{
  volatile char *p;

  for(uint64 off = 0; off < size; off += UTHREAD_STACK_PAGE){
    p = (volatile char *)(base + off);
    *p = 0;
  }
  p = (volatile char *)(base + size - 1);
  *p = 0;
}

int
uthread_create(uthread_t *t, void (*fn)(void *), void *arg)
{
  char *raw;
  uint64 aligned;
  struct uthread_start *st;
  int tid;

  if(t == 0 || fn == 0)
    return -1;

  raw = malloc(UTHREAD_STACK_SIZE + UTHREAD_STACK_PAGE);
  if(raw == 0)
    return -1;

  aligned = ((uint64)raw + UTHREAD_STACK_PAGE - 1) &
            ~((uint64)UTHREAD_STACK_PAGE - 1);
  uthread_touch_stack(aligned, UTHREAD_STACK_SIZE);

  st = (struct uthread_start*)aligned;
  st->fn = fn;
  st->arg = arg;

  tid = clone(uthread_boot, st, (void*)aligned, UTHREAD_STACK_SIZE);
  if(tid < 0){
    free(raw);
    return -1;
  }

  t->tid = tid;
  t->stack_raw = raw;
  t->stack = (void*)aligned;
  t->joined = 0;
  return 0;
}

int
uthread_join(uthread_t *t, int *status)
{
  int r;

  if(t == 0 || t->tid <= 0 || t->joined)
    return -1;

  r = join(t->tid, status);
  if(r != t->tid)
    return -1;

  free(t->stack_raw);
  t->stack_raw = 0;
  t->stack = 0;
  t->joined = 1;
  return 0;
}

void
uthread_exit(int status)
{
  texit(status);
  exit(status);
}

void
uthread_mutex_init(uthread_mutex_t *m)
{
  m->state = 0;
}

void
uthread_mutex_lock(uthread_mutex_t *m)
{
  if(__sync_bool_compare_and_swap(&m->state, 0, 1))
    return;

  for(;;){
    int old = __sync_lock_test_and_set(&m->state, 2);
    if(old == 0)
      return;
    futex_wait(&m->state, 2);
  }
}

void
uthread_mutex_unlock(uthread_mutex_t *m)
{
  if(__sync_fetch_and_sub(&m->state, 1) != 1){
    m->state = 0;
    __sync_synchronize();
    futex_wake(&m->state, 1);
  }
}

void
uthread_cond_init(uthread_cond_t *c)
{
  c->seq = 0;
}

void
uthread_cond_wait(uthread_cond_t *c, uthread_mutex_t *m)
{
  int seq = c->seq;

  uthread_mutex_unlock(m);
  futex_wait(&c->seq, seq);
  uthread_mutex_lock(m);
}

void
uthread_cond_signal(uthread_cond_t *c)
{
  __sync_fetch_and_add(&c->seq, 1);
  futex_wake(&c->seq, 1);
}

void
uthread_cond_broadcast(uthread_cond_t *c)
{
  __sync_fetch_and_add(&c->seq, 1);
  futex_wake(&c->seq, 0x7fffffff);
}
