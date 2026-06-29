#ifndef XV6_UTHREAD_H
#define XV6_UTHREAD_H

#define UTHREAD_STACK_SIZE 8192
#define UTHREAD_STACK_PAGE 4096
#define UTHREAD_MUTEX_INITIALIZER { 0 }
#define UTHREAD_COND_INITIALIZER  { 0 }

typedef struct uthread {
  int tid;
  void *stack_raw;
  void *stack;
  int joined;
} uthread_t;

typedef struct uthread_mutex {
  volatile int state;
} uthread_mutex_t;

typedef struct uthread_cond {
  volatile int seq;
} uthread_cond_t;

int  uthread_create(uthread_t *t, void (*fn)(void *), void *arg);
int  uthread_join(uthread_t *t, int *status);
void uthread_exit(int status) __attribute__((noreturn));

void uthread_mutex_init(uthread_mutex_t *m);
void uthread_mutex_lock(uthread_mutex_t *m);
void uthread_mutex_unlock(uthread_mutex_t *m);

void uthread_cond_init(uthread_cond_t *c);
void uthread_cond_wait(uthread_cond_t *c, uthread_mutex_t *m);
void uthread_cond_signal(uthread_cond_t *c);
void uthread_cond_broadcast(uthread_cond_t *c);

#endif
