#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"

#define NFUTEX_BUCKET 31

struct futex_waiter {
  struct futex_waiter *next;
  struct mm *mm;
  uint64 uaddr;
  int queued;
};

struct futex_bucket {
  struct spinlock lock;
  struct futex_waiter *head;
};

static struct futex_bucket buckets[NFUTEX_BUCKET];

void
futexinit(void)
{
  for(int i = 0; i < NFUTEX_BUCKET; i++)
    initlock(&buckets[i].lock, "futex");
}

static int
keyeq(struct futex_waiter *w, struct mm *mm, uint64 uaddr)
{
  return w->mm == mm && w->uaddr == uaddr;
}

static uint
futexhash(struct mm *mm, uint64 uaddr)
{
  return ((((uint64)mm) >> 3) ^ (uaddr >> 2)) % NFUTEX_BUCKET;
}

static void
enqueue(struct futex_bucket *b, struct futex_waiter *w)
{
  w->next = b->head;
  w->queued = 1;
  b->head = w;
}

static void
remove_locked(struct futex_bucket *b, struct futex_waiter *w)
{
  struct futex_waiter **pp;

  for(pp = &b->head; *pp; pp = &(*pp)->next){
    if(*pp == w){
      *pp = w->next;
      w->next = 0;
      w->queued = 0;
      return;
    }
  }
}

int
futex_wait(uint64 uaddr, int val)
{
  int cur, killed;
  struct proc *p = myproc();
  struct futex_waiter w;
  struct futex_bucket *b;

  if((uaddr & 3) != 0)
    return -1;
  if(copyin(p->pagetable, (char *)&cur, uaddr, sizeof(cur)) < 0)
    return -1;

  memset(&w, 0, sizeof(w));
  w.mm = p->mm;
  w.uaddr = uaddr;
  b = &buckets[futexhash(w.mm, w.uaddr)];

  acquire(&b->lock);
  if(copyin(p->pagetable, (char *)&cur, uaddr, sizeof(cur)) < 0){
    release(&b->lock);
    return -1;
  }
  if(cur != val){
    release(&b->lock);
    return -1;
  }

  enqueue(b, &w);
  while(w.queued && !p->killed)
    sleep(&w, &b->lock);

  if(w.queued)
    remove_locked(b, &w);
  killed = p->killed;
  release(&b->lock);

  return killed ? -1 : 0;
}

int
futex_wake(uint64 uaddr, int n)
{
  int woken = 0;
  struct proc *p = myproc();
  struct mm *mm = p->mm;
  struct futex_bucket *b;
  struct futex_waiter **pp, *w;

  if((uaddr & 3) != 0 || n < 0)
    return -1;
  if(n == 0)
    return 0;

  b = &buckets[futexhash(mm, uaddr)];
  acquire(&b->lock);
  pp = &b->head;
  while(*pp && woken < n){
    w = *pp;
    if(keyeq(w, mm, uaddr)){
      *pp = w->next;
      w->next = 0;
      w->queued = 0;
      woken++;
      wakeup(w);
    } else {
      pp = &w->next;
    }
  }
  release(&b->lock);

  return woken;
}

static void
lock_two(struct futex_bucket *a, struct futex_bucket *b)
{
  if(a == b){
    acquire(&a->lock);
  } else if(a < b){
    acquire(&a->lock);
    acquire(&b->lock);
  } else {
    acquire(&b->lock);
    acquire(&a->lock);
  }
}

static void
unlock_two(struct futex_bucket *a, struct futex_bucket *b)
{
  if(a == b){
    release(&a->lock);
  } else if(a < b){
    release(&b->lock);
    release(&a->lock);
  } else {
    release(&a->lock);
    release(&b->lock);
  }
}

int
futex_requeue(uint64 uaddr1, int nwake, uint64 uaddr2, int nrequeue)
{
  int woken = 0, moved = 0;
  struct proc *p = myproc();
  struct mm *mm = p->mm;
  struct futex_bucket *b1, *b2;
  struct futex_waiter **pp, *w;

  if((uaddr1 & 3) != 0 || (uaddr2 & 3) != 0 || nwake < 0 || nrequeue < 0)
    return -1;
  if(uaddr1 == uaddr2)
    return futex_wake(uaddr1, nwake);

  b1 = &buckets[futexhash(mm, uaddr1)];
  b2 = &buckets[futexhash(mm, uaddr2)];

  lock_two(b1, b2);

  pp = &b1->head;
  while(*pp && woken < nwake){
    w = *pp;
    if(keyeq(w, mm, uaddr1)){
      *pp = w->next;
      w->next = 0;
      w->queued = 0;
      woken++;
      wakeup(w);
    } else {
      pp = &w->next;
    }
  }

  pp = &b1->head;
  while(*pp && moved < nrequeue){
    w = *pp;
    if(keyeq(w, mm, uaddr1)){
      *pp = w->next;
      w->mm = mm;
      w->uaddr = uaddr2;
      w->next = b2->head;
      w->queued = 1;
      b2->head = w;
      moved++;
    } else {
      pp = &w->next;
    }
  }

  unlock_two(b1, b2);
  return woken + moved;
}
