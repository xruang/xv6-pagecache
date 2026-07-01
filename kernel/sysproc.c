#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "date.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "proc.h"
#include "pcachestat.h"
#include "pagecache.h"

uint64
sys_exit(void)
{
  int n;
  if(argint(0, &n) < 0)
    return -1;
  exit(n);
  return 0;  // not reached
}

uint64
sys_getpid(void)
{
  return myproc()->pid;
}

uint64
sys_fork(void)
{
  return fork();
}

uint64
sys_wait(void)
{
  uint64 p;
  if(argaddr(0, &p) < 0)
    return -1;
  return wait(p);
}

uint64
sys_sbrk(void)
{
  uint64 addr;
  int n;

  if(argint(0, &n) < 0)
    return -1;
  addr = myproc()->sz;
  if(growproc(n) < 0)
    return -1;
  return addr;
}
uint64
sys_clone(void)
{
  uint64 start, arg, stack;
  int stack_size;

  if(argaddr(0, &start) < 0)
    return -1;
  if(argaddr(1, &arg) < 0)
    return -1;
  if(argaddr(2, &stack) < 0)
    return -1;
  if(argint(3, &stack_size) < 0)
    return -1;

  return clone(start, arg, stack, stack_size);
}

uint64
sys_join(void)
{
  int tid;
  uint64 status;

  if(argint(0, &tid) < 0)
    return -1;
  if(argaddr(1, &status) < 0)
    return -1;
  return join(tid, status);
}

uint64
sys_texit(void)
{
  int status;

  if(argint(0, &status) < 0)
    return -1;
  texit(status);
  return 0;
}

uint64
sys_gettid(void)
{
  return gettid();
}

uint64
sys_futex_wait(void)
{
  uint64 uaddr;
  int val;

  if(argaddr(0, &uaddr) < 0)
    return -1;
  if(argint(1, &val) < 0)
    return -1;
  return futex_wait(uaddr, val);
}

uint64
sys_futex_wake(void)
{
  uint64 uaddr;
  int n;

  if(argaddr(0, &uaddr) < 0)
    return -1;
  if(argint(1, &n) < 0)
    return -1;
  return futex_wake(uaddr, n);
}

uint64
sys_futex_requeue(void)
{
  uint64 uaddr1, uaddr2;
  int nwake, nrequeue;

  if(argaddr(0, &uaddr1) < 0)
    return -1;
  if(argint(1, &nwake) < 0)
    return -1;
  if(argaddr(2, &uaddr2) < 0)
    return -1;
  if(argint(3, &nrequeue) < 0)
    return -1;
  return futex_requeue(uaddr1, nwake, uaddr2, nrequeue);
}

uint64
sys_sleep(void)
{
  int n;
  uint ticks0;

  if(argint(0, &n) < 0)
    return -1;
  acquire(&tickslock);
  ticks0 = ticks;
  while(ticks - ticks0 < n){
    if(myproc()->killed){
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);
  }
  release(&tickslock);
  return 0;
}

uint64
sys_kill(void)
{
  int pid;

  if(argint(0, &pid) < 0)
    return -1;
  return kill(pid);
}

// return how many clock tick interrupts have occurred
// since start.
uint64
sys_uptime(void)
{
  uint xticks;

  acquire(&tickslock);
  xticks = ticks;
  release(&tickslock);
  return xticks;
}

uint64
sys_pcachestat(void)
{
  uint64 addr;
  struct pcachestat st;

  argaddr(0, &addr);

  pcache_stat(&st);

  if(copyout(myproc()->pagetable, addr, (char *)&st, sizeof(st)) < 0)
    return -1;

  return 0;
}

uint64
sys_pcachereset(void)
{
  pcache_reset();
  return 0;
}
