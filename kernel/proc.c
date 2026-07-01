#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "proc.h"
#include "defs.h"
#include "fs.h"
#include "file.h"
#include "fcntl.h"
#include "pagecache.h"

struct cpu cpus[NCPU];

struct proc proc[NPROC];

struct proc *initproc;

int nextpid = 1;
struct spinlock pid_lock;

extern void forkret(void);
static void wakeup1(struct proc *chan);
//static void freeproc(struct proc *p);

extern char trampoline[]; // trampoline.S

struct proc_reap;
static void wakeup1(struct proc *chan);
static void freeproc_detach(struct proc *p, struct proc_reap *r);
static void freeproc_finish(struct proc_reap *r);
static void freeproc_release(struct proc *p);
struct proc_reap {
  struct trapframe *trapframe;
  pagetable_t pagetable;
  struct mm *mm;
  uint64 sz;
  int lastmm;
};

// Allocate a page for each process's kernel stack.
// Map it high in memory, followed by an invalid
// guard page.
void
proc_mapstacks(pagetable_t kpgtbl) {
  struct proc *p;
  
  for(p = proc; p < &proc[NPROC]; p++) {
    char *pa = kalloc();
    if(pa == 0)
      panic("kalloc");
    uint64 va = KSTACK((int) (p - proc));
    kvmmap(kpgtbl, va, (uint64)pa, PGSIZE, PTE_R | PTE_W);
  }
}

// initialize the proc table at boot time.
void
procinit(void)
{
  struct proc *p;
  
  initlock(&pid_lock, "nextpid");
  for(p = proc; p < &proc[NPROC]; p++) {
      initlock(&p->lock, "proc");
      p->kstack = KSTACK((int) (p - proc));
  }
}

// Must be called with interrupts disabled,
// to prevent race with process being moved
// to a different CPU.
int
cpuid()
{
  int id = r_tp();
  return id;
}

// Return this CPU's cpu struct.
// Interrupts must be disabled.
struct cpu*
mycpu(void) {
  int id = cpuid();
  struct cpu *c = &cpus[id];
  return c;
}

// Return the current struct proc *, or zero if none.
struct proc*
myproc(void) {
  push_off();
  struct cpu *c = mycpu();
  struct proc *p = c->proc;
  pop_off();
  return p;
}

int
allocpid() {
  int pid;
  
  acquire(&pid_lock);
  pid = nextpid;
  nextpid = nextpid + 1;
  release(&pid_lock);

  return pid;
}

static struct mm*
mmalloc(void)
{
  struct mm *mm;

  if((mm = (struct mm*)kalloc()) == 0)
    return 0;
  memset(mm, 0, PGSIZE);
  initlock(&mm->lock, "mm");
  mm->ref = 1;
  mm->sz = 0;
  return mm;
}

static void
mmget(struct mm *mm)
{
  acquire(&mm->lock);
  mm->ref++;
  release(&mm->lock);
}

static int
mmput(struct mm *mm, uint64 *sz)
{
  int last;

  acquire(&mm->lock);
  mm->ref--;
  last = (mm->ref == 0);
  *sz = mm->sz;
  release(&mm->lock);
  return last;
}

static void
syncmm(struct mm *mm, uint64 sz)
{
  struct proc *q;

  for(q = proc; q < &proc[NPROC]; q++){
    if(q->state != UNUSED && q->mm == mm)
      q->sz = sz;
  }
}


// If found, initialize state required to run in the kernel,
// and return with p->lock held.
// If there are no free procs, or a memory allocation fails, return 0.

static struct proc*
allocproc(void)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state == UNUSED) {
      goto found;
    } else {
      release(&p->lock);
    }
  }
  return 0;

found:
  p->pid = allocpid();
  p->tgid = p->pid;
  p->is_thread = 0;
  p->ustack = 0;

  if((p->mm = mmalloc()) == 0){
    p->pid = 0;
    p->state = UNUSED;
    release(&p->lock);
    return 0;
  }

  // Allocate a trapframe page.
  if((p->trapframe = (struct trapframe *)kalloc()) == 0){
    kfree((void*)p->mm);
    p->mm = 0;
    p->pid = 0;
    p->state = UNUSED;
    release(&p->lock);
    return 0;
  }

  // An empty user page table.
  p->pagetable = proc_pagetable(p);
  if(p->pagetable == 0){
    freeproc_release(p);
    return 0;
  }

  // Set up new context to start executing at forkret,
  // which returns to user space.
  memset(&p->context, 0, sizeof(p->context));
  p->context.ra = (uint64)forkret;
  p->context.sp = p->kstack + PGSIZE;

  return p;
}

// free a proc structure and the data hanging from it,
// including user pages.
// p->lock must be held.


static void
freeproc_release(struct proc *p)
{
  struct proc_reap r;

  memset(&r, 0, sizeof(r));
  freeproc_detach(p, &r);
  release(&p->lock);
  freeproc_finish(&r);
}

static void
freeproc_detach(struct proc *p, struct proc_reap *r)
{
  struct mm *mm = p->mm;
  uint64 sz = p->sz;
  int last = 1;

  if(mm)
    last = mmput(mm, &sz);

  r->trapframe = p->trapframe;
  r->pagetable = p->pagetable;
  r->mm = mm;
  r->sz = sz;
  r->lastmm = last;

  p->trapframe = 0;
  p->pagetable = 0;
  p->sz = 0;
  p->mm = 0;
  p->is_thread = 0;
  p->tgid = 0;
  p->ustack = 0;
  p->pid = 0;
  p->parent = 0;
  p->name[0] = 0;
  p->chan = 0;
  p->killed = 0;
  p->xstate = 0;
  p->state = UNUSED;
}

static void
freeproc_finish(struct proc_reap *r)
{
  if(r->trapframe)
    kfree((void*)r->trapframe);
  if(r->pagetable){
    if(r->lastmm)
      proc_freepagetable(r->pagetable, r->sz);
    else
      proc_freethreadpagetable(r->pagetable, r->sz);
  }
  if(r->mm && r->lastmm)
    kfree((void*)r->mm);
}

// Create a user page table for a given process,
// with no user memory, but with trampoline pages.
pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable;

  // An empty page table.
  pagetable = uvmcreate();
  if(pagetable == 0)
    return 0;

  // map the trampoline code (for system call return)
  // at the highest user virtual address.
  // only the supervisor uses it, on the way
  // to/from user space, so not PTE_U.
  if(mappages(pagetable, TRAMPOLINE, PGSIZE,
              (uint64)trampoline, PTE_R | PTE_X) < 0){
    uvmfree(pagetable, 0);
    return 0;
  }

  // map the trapframe just below TRAMPOLINE, for trampoline.S.
  if(mappages(pagetable, TRAPFRAME, PGSIZE,
              (uint64)(p->trapframe), PTE_R | PTE_W) < 0){
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
    uvmfree(pagetable, 0);
    return 0;
  }

  return pagetable;
}

// Free a process's page table, and free the
// physical memory it refers to.

void
proc_freethreadpagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  if(sz > 0)
    uvmunmap_ifpresent(pagetable, 0, PGROUNDUP(sz)/PGSIZE, 0);
  freewalk(pagetable);
}

// a user program that calls exec("/init")
// od -t xC initcode
uchar initcode[] = {
  0x17, 0x05, 0x00, 0x00, 0x13, 0x05, 0x45, 0x02,
  0x97, 0x05, 0x00, 0x00, 0x93, 0x85, 0x35, 0x02,
  0x93, 0x08, 0x70, 0x00, 0x73, 0x00, 0x00, 0x00,
  0x93, 0x08, 0x20, 0x00, 0x73, 0x00, 0x00, 0x00,
  0xef, 0xf0, 0x9f, 0xff, 0x2f, 0x69, 0x6e, 0x69,
  0x74, 0x00, 0x00, 0x24, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00
};

void
proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  uvmfree(pagetable, sz);
}

// Free a thread's private page-table root without freeing shared user pages.}

// Set up first user process.
void
userinit(void)
{
  struct proc *p;

  p = allocproc();
  initproc = p;
  
  // allocate one user page and copy init's instructions
  // and data into it.
  uvminit(p->pagetable, initcode, sizeof(initcode));
  p->sz = PGSIZE;
  p->mm->sz = PGSIZE;
  // prepare for the very first "return" from kernel to user.
  p->trapframe->epc = 0;      // user program counter
  p->trapframe->sp = PGSIZE;  // user stack pointer

  safestrcpy(p->name, "initcode", sizeof(p->name));
  p->cwd = namei("/");

  p->state = RUNNABLE;

  release(&p->lock);
}

// Grow or shrink user memory by n bytes.
// Return 0 on success, -1 on failure.
int
growproc(int n)
{
  uint64 oldsz, newsz, start;
  struct proc *q;
  struct proc *mapped[NPROC];
  int nmapped = 0;
  struct proc *p = myproc();

  acquire(&p->mm->lock);
  oldsz = p->mm->sz;
  if(n > 0){
    if((newsz = uvmalloc(p->pagetable, oldsz, oldsz + n)) == 0) {
      release(&p->mm->lock);
      return -1;
    }

    for(q = proc; q < &proc[NPROC]; q++){
      if(q != p && q->state != UNUSED && q->mm == p->mm){
        if(uvmshare_range(p->pagetable, q->pagetable, oldsz, newsz) < 0){
          start = PGROUNDUP(oldsz);
          for(int i = 0; i < nmapped; i++)
            if(PGROUNDUP(newsz) > start)
              uvmunmap_ifpresent(mapped[i]->pagetable, start,
                                  (PGROUNDUP(newsz) - start) / PGSIZE, 0);
          uvmdealloc(p->pagetable, newsz, oldsz);
          release(&p->mm->lock);
          return -1;
        }
        mapped[nmapped++] = q;
      }
    }
  } else if(n < 0){
    long nn = n;
    uint64 dec = (uint64)(-nn);
    if(oldsz < dec)
      newsz = 0;
    else
      newsz = oldsz - dec;
    start = PGROUNDUP(newsz);
    if(PGROUNDUP(oldsz) > start){
      for(q = proc; q < &proc[NPROC]; q++){
        if(q != p && q->state != UNUSED && q->mm == p->mm)
          uvmunmap_ifpresent(q->pagetable, start,
                             (PGROUNDUP(oldsz) - start) / PGSIZE, 0);
      }
    }
    newsz = uvmdealloc(p->pagetable, oldsz, newsz);
  } else {
    newsz = oldsz;
  }
  p->mm->sz = newsz;
  syncmm(p->mm, newsz);
  release(&p->mm->lock);
  return 0;
}

static struct vma*
vma_find(struct proc *p, uint64 va)
{
  for(int i = 0; i < NVMA; i++){
    struct vma *v = &p->vmas[i];
    if(v->valid && va >= v->addr && va < v->addr + v->length)
      return v;
  }
  return 0;
}

int
vma_pagefault(struct proc *p, uint64 va, uint64 scause)
{
  struct vma *v = vma_find(p, va);
  if(v == 0)
    return -1;

  if(scause == 12 && (v->prot & PROT_EXEC) == 0)
    return -1;
  if(scause == 13 && (v->prot & PROT_READ) == 0)
    return -1;
  if(scause == 15 && (v->prot & PROT_WRITE) == 0)
    return -1;

  uint64 a = PGROUNDDOWN(va);
  if(a < v->addr || a >= v->addr + v->length)
    return -1;

  uint64 fileoff = v->offset + (a - v->addr);
  uint64 index = fileoff / PGSIZE;

  struct pcache_page *pg = pcache_get(v->file->ip, index);
  if(pg == 0)
    return -1;

  int perm = PTE_U;
  if(v->prot & PROT_READ)
    perm |= PTE_R;
  if(v->prot & PROT_WRITE)
    perm |= PTE_W;
  if(v->prot & PROT_EXEC)
    perm |= PTE_X;
  if(perm & PTE_W)
    perm |= PTE_R;

  if(v->flags & MAP_PRIVATE){
    char *mem = kalloc();
    if(mem == 0){
      pcache_unlock(pg);
      pcache_put(pg);
      return -1;
    }

    memmove(mem, pcache_kva(pg), PGSIZE);

    pcache_unlock(pg);
    pcache_put(pg);

    if(mappages(p->pagetable, a, PGSIZE, (uint64)mem, perm) != 0){
      kfree(mem);
      return -1;
    }

    return 0;
  }

  if(v->flags & MAP_SHARED){
    uint64 pa = pcache_pa(pg);

    if(mappages(p->pagetable, a, PGSIZE, pa, perm) != 0){
      pcache_unlock(pg);
      pcache_put(pg);
      return -1;
    }

    pcache_map(pg);

    pcache_unlock(pg);
    pcache_put(pg);
    return 0;
  }

  pcache_unlock(pg);
  pcache_put(pg);
  return -1;
}

static int
vma_unmap_pages(struct proc *p, struct vma *v,
                uint64 start, uint64 length, int force)
{
  uint64 end = start + length;
  int error = 0;

  for(uint64 a = start; a < end; a += PGSIZE){
    pte_t *pte = walk(p->pagetable, a, 0);
    if(pte == 0 || (*pte & PTE_V) == 0)
      continue;

    uint64 fileoff = v->offset + (a - v->addr);
    uint64 index = fileoff / PGSIZE;

    if(v->flags & MAP_SHARED){
      int dirty = (v->prot & PROT_WRITE) != 0;
      int writeback = dirty;

      if(pcache_unmap(v->file->ip, index, dirty, writeback) < 0){
        error = -1;
        if(!force)
          return -1;
      }

      // The physical page belongs to page cache, so do not kfree it here.
      uvmunmap(p->pagetable, a, 1, 0);
    } else {
      // MAP_PRIVATE page was allocated by kalloc() in vma_pagefault().
      uvmunmap(p->pagetable, a, 1, 1);
    }
  }

  return error;
}

int
vma_unmap(struct proc *p, uint64 addr, uint64 length)
{
  if(length == 0 || addr % PGSIZE != 0)
    return -1;

  length = PGROUNDUP(length);
  if(addr + length < addr)
    return -1;

  struct vma *v = vma_find(p, addr);
  if(v == 0)
    return -1;

  uint64 oldend = v->addr + v->length;
  uint64 end = addr + length;
  if(end > oldend)
    return -1;

  // The lab guarantees no request punches a hole in the middle. Reject it
  // explicitly so that VMA metadata cannot become inconsistent.
  if(addr != v->addr && end != oldend)
    return -1;

  if(vma_unmap_pages(p, v, addr, length, 0) < 0)
    return -1;

  if(addr == v->addr && end == oldend){
    struct file *f = v->file;
    memset(v, 0, sizeof(*v));
    fileclose(f);
  } else if(addr == v->addr){
    uint64 delta = end - v->addr;
    v->addr = end;
    v->length -= delta;
    v->offset += delta;
  } else {
    // Removing a suffix.
    v->length = addr - v->addr;
  }

  return 0;
}

void
vma_unmap_all(struct proc *p)
{
  for(int i = 0; i < NVMA; i++){
    struct vma *v = &p->vmas[i];
    if(!v->valid)
      continue;

    // exit/exec must release all pages even if a disk write fails.
    vma_unmap_pages(p, v, v->addr, v->length, 1);
    struct file *f = v->file;
    memset(v, 0, sizeof(*v));
    fileclose(f);
  }
}


// Create a new process, copying the parent.
// Sets up child kernel stack to return as if from fork() system call.
int
fork(void)
{
  int i, pid;
  struct proc *np;
  struct proc *p = myproc();

  // Allocate process.
  if((np = allocproc()) == 0){
    return -1;
  }

  // Copy user memory from parent to child.
  if(uvmcopy(p->pagetable, np->pagetable, p->sz) < 0){
    freeproc_release(np);
    return -1;
  }
  np->sz = p->sz;
  np->mm->sz = p->sz;
  np->is_thread = 0;
  np->tgid = np->pid;
  np->parent = p;

  // copy saved user registers.
  *(np->trapframe) = *(p->trapframe);

  // Cause fork to return 0 in the child.
  np->trapframe->a0 = 0;

  // increment reference counts on open file descriptors.
  for(i = 0; i < NOFILE; i++)
    if(p->ofile[i])
      np->ofile[i] = filedup(p->ofile[i]);
  
// Copy mmap metadata. Mapped physical pages live above p->sz, so uvmcopy()
  // does not copy them. Parent and child fault in their own pages lazily.
  for(i = 0; i < NVMA; i++){
    if(p->vmas[i].valid){
      np->vmas[i] = p->vmas[i];
      np->vmas[i].file = filedup(p->vmas[i].file);
    }
  } 

  np->cwd = idup(p->cwd);

  safestrcpy(np->name, p->name, sizeof(p->name));

  pid = np->pid;

  np->state = RUNNABLE;

  release(&np->lock);

  return pid;
}

static int
valid_user_range(uint64 va, uint64 len)
{

  if(len == 0 || va >= MAXVA || va + len < va || va + len > MAXVA)
    return 0;
  return 1;
}
// Create a kernel-scheduled user thread in the current address space.
// The child starts at start(arg) on the caller-supplied user stack.
int
clone(uint64 start, uint64 arg, uint64 stack, int stack_size)
{
  int i, pid;
  uint64 sp, sz, dummy;
  pagetable_t oldpt;
  struct mm *oldmm;
  struct proc *np;
  struct proc *p = myproc();

printf("clone: enter start=%p stack=%p size=%d sz=%p\n",
       start, stack, stack_size, myproc()->sz);

 if(start >= MAXVA){
  printf("clone fail 1: bad start\n");
  return -1;
}
if(stack_size < PGSIZE || (stack % 16) != 0){
  printf("clone fail 2: bad stack align/size\n");
  return -1;
}
if(!valid_user_range(stack, stack_size)){
  printf("clone fail 3: bad stack range\n");
  return -1;
}
if((np = allocproc()) == 0){
  printf("clone fail 4: allocproc\n");
  return -1;
}

  oldpt = np->pagetable;
  oldmm = np->mm;
  np->pagetable = 0;
  np->mm = 0;
  proc_freepagetable(oldpt, 0);
  kfree((void*)oldmm);

  mmget(p->mm);
  np->mm = p->mm;

  acquire(&p->mm->lock);
  sz = p->mm->sz;
  if((np->pagetable = proc_pagetable(np)) == 0){
    release(&p->mm->lock);
    if(mmput(np->mm, &dummy))
      kfree((void*)np->mm);
    np->mm = 0;
    freeproc_release(np);
    return -1;
  }
  if(uvmshare(p->pagetable, np->pagetable, sz) < 0){
    proc_freepagetable(np->pagetable, 0);
    np->pagetable = 0;
    release(&p->mm->lock);
    if(mmput(np->mm, &dummy))
      kfree((void*)np->mm);
    np->mm = 0;
    freeproc_release(np);
    return -1;
  }
  np->sz = sz;
  release(&p->mm->lock);

  np->parent = p;
  np->is_thread = 1;
  np->tgid = p->tgid;
  np->ustack = stack;

  *(np->trapframe) = *(p->trapframe);
  sp = stack + stack_size;
  sp -= sp % 16;
  np->trapframe->epc = start;
  np->trapframe->sp = sp;
  np->trapframe->a0 = arg;
  np->trapframe->ra = 0;

  for(i = 0; i < NOFILE; i++)
    if(p->ofile[i])
      np->ofile[i] = filedup(p->ofile[i]);
  np->cwd = idup(p->cwd);

  safestrcpy(np->name, p->name, sizeof(p->name));

  pid = np->pid;
  np->state = RUNNABLE;
  release(&np->lock);

  return pid;
}

int
join(int tid, uint64 status_addr)
{
  struct proc *np;
  int havekids, pid, status;
  struct proc *p = myproc();
  struct proc_reap reap;
  
  acquire(&p->lock);

  for(;;){
    havekids = 0;
    for(np = proc; np < &proc[NPROC]; np++){
      if(np->parent == p && np->is_thread && np->mm == p->mm &&
         (tid <= 0 || np->pid == tid)){
        acquire(&np->lock);
        havekids = 1;
        if(np->state == ZOMBIE){
          memset(&reap, 0, sizeof(reap));
          pid = np->pid;
          status = np->xstate;

          if(status_addr != 0 &&
             copyout(p->pagetable, status_addr, (char *)&status,
                     sizeof(status)) < 0){
            release(&np->lock);
            release(&p->lock);
            return -1;
          }

          freeproc_detach(np, &reap);
          release(&np->lock);
          release(&p->lock);
          freeproc_finish(&reap);
          return pid;
        }
        release(&np->lock);
      }
    }

    if(!havekids || p->killed){
      release(&p->lock);
      return -1;
    }

    sleep(p, &p->lock);
  }
}

int
gettid(void)
{
  return myproc()->pid;
}

// Pass p's abandoned children to init.
// Caller must hold p->lock.
void
reparent(struct proc *p)
{
  struct proc *pp;

  for(pp = proc; pp < &proc[NPROC]; pp++){
    // this code uses pp->parent without holding pp->lock.
    // acquiring the lock first could cause a deadlock
    // if pp or a child of pp were also in exit()
    // and about to try to lock p.
    if(pp->parent == p){
      // pp->parent can't change between the check and the acquire()
      // because only the parent changes it, and we're the parent.
      acquire(&pp->lock);
      pp->parent = initproc;
      // we should wake up init here, but that would require
      // initproc->lock, which would be a deadlock, since we hold
      // the lock on one of init's children (pp). this is why
      // exit() always wakes init (before acquiring any locks).
      release(&pp->lock);
    }
  }
}

// Exit the current process.  Does not return.
// An exited process remains in the zombie state
// until its parent calls wait().

static void
threadgroup_kill_others(struct proc *p)
{
  struct proc *q;

  for(q = proc; q < &proc[NPROC]; q++){
    if(q == p)
      continue;
    acquire(&q->lock);
    if(q->state != UNUSED && q->state != ZOMBIE && q->mm == p->mm){
      q->killed = 1;
      if(q->state == SLEEPING)
        q->state = RUNNABLE;
    }
    release(&q->lock);
  }
}

static void
exit_current(int status)
{
  struct proc *p = myproc();

  if(p == initproc)
    panic("init exiting");

  // Close all open files.
  for(int fd = 0; fd < NOFILE; fd++){
    if(p->ofile[fd]){
      struct file *f = p->ofile[fd];
      fileclose(f);
      p->ofile[fd] = 0;
    }
  }

  begin_op();
  iput(p->cwd);
  end_op();
  p->cwd = 0;

  acquire(&initproc->lock);
  wakeup1(initproc);
  release(&initproc->lock);

  acquire(&p->lock);
  struct proc *original_parent = p->parent;
  release(&p->lock);

  acquire(&original_parent->lock);

  acquire(&p->lock);

  // Give any children to init.
  reparent(p);

  // Parent might be sleeping in wait().
  wakeup1(original_parent);

  p->xstate = status;
  p->state = ZOMBIE;

  release(&original_parent->lock);

  // Jump into the scheduler, never to return.
  sched();
  panic("zombie exit");
}

void
texit(int status)
{
  exit_current(status);
}

void
exit(int status)
{
  threadgroup_kill_others(myproc());
  exit_current(status);
}

// Wait for a child process to exit and return its pid.
// Return -1 if this process has no children.

int
wait(uint64 addr)
{
  struct proc *np;
  int havekids, pid;
  struct proc *p = myproc();
  struct proc_reap reap;

  // hold p->lock for the whole time to avoid lost
  // wakeups from a child's exit().
  acquire(&p->lock);

  for(;;){
    // Scan through table looking for exited children.
    havekids = 0;
    for(np = proc; np < &proc[NPROC]; np++){
      // this code uses np->parent without holding np->lock.
      // acquiring the lock first would cause a deadlock,
      // since np might be an ancestor, and we already hold p->lock.
      if(np->parent == p && !(np->is_thread && np->mm == p->mm)){
        // np->parent can't change between the check and the acquire()
        // because only the parent changes it, and we're the parent.
        acquire(&np->lock);
        havekids = 1;
        if(np->state == ZOMBIE){
           memset(&reap, 0, sizeof(reap));
          // Found one.
          pid = np->pid;
          if(addr != 0 && copyout(p->pagetable, addr, (char *)&np->xstate,
                                  sizeof(np->xstate)) < 0) {
            release(&np->lock);
            release(&p->lock);
            return -1;
          }
          freeproc_detach(np, &reap);
          release(&np->lock);
          release(&p->lock);
          freeproc_finish(&reap);
          return pid;
        }
        release(&np->lock);
      }
    }

    // No point waiting if we don't have any children.
    if(!havekids || p->killed){
      release(&p->lock);
      return -1;
    }

    // Wait for a child to exit.
    sleep(p, &p->lock);  //DOC: wait-sleep
  }
}

  // Give any children to init.
 

// Each CPU calls scheduler() after setting itself up.
// Scheduler never returns.  It loops, doing:
//  - choose a process to run.
//  - swtch to start running that process.
//  - eventually that process transfers control
//    via swtch back to the scheduler.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();
  
  c->proc = 0;
  for(;;){
    // Avoid deadlock by ensuring that devices can interrupt.
    intr_on();
    
    int nproc = 0;
    for(p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock);
      if(p->state != UNUSED) {
        nproc++;
      }
      if(p->state == RUNNABLE) {
        // Switch to chosen process.  It is the process's job
        // to release its lock and then reacquire it
        // before jumping back to us.
        p->state = RUNNING;
        c->proc = p;
        swtch(&c->context, &p->context);

        // Process is done running for now.
        // It should have changed its p->state before coming back.
        c->proc = 0;
      }
      release(&p->lock);
    }
    if(nproc <= 2) {   // only init and sh exist
      intr_on();
      asm volatile("wfi");
    }
  }
}

// Switch to scheduler.  Must hold only p->lock
// and have changed proc->state. Saves and restores
// intena because intena is a property of this
// kernel thread, not this CPU. It should
// be proc->intena and proc->noff, but that would
// break in the few places where a lock is held but
// there's no process.
void
sched(void)
{
  int intena;
  struct proc *p = myproc();

if(mycpu()->noff != 1){
  printf("sched locks: pid=%d name=%s state=%d chan=%p noff=%d\n",
         p->pid, p->name, p->state, p->chan, mycpu()->noff);
  panic("sched locks");
}


  if(!holding(&p->lock))
    panic("sched p->lock");
  if(mycpu()->noff != 1)
    panic("sched locks");
  if(p->state == RUNNING)
    panic("sched running");
  if(intr_get())
    panic("sched interruptible");


  intena = mycpu()->intena;
  swtch(&p->context, &mycpu()->context);
  mycpu()->intena = intena;
}

// Give up the CPU for one scheduling round.
void
yield(void)
{
  struct proc *p = myproc();
  acquire(&p->lock);
  p->state = RUNNABLE;
  sched();
  release(&p->lock);
}

// A fork child's very first scheduling by scheduler()
// will swtch to forkret.
void
forkret(void)
{
  static int first = 1;

  // Still holding p->lock from scheduler.
  release(&myproc()->lock);

  if (first) {
    // File system initialization must be run in the context of a
    // regular process (e.g., because it calls sleep), and thus cannot
    // be run from main().
    first = 0;
    fsinit(ROOTDEV);
  }

  usertrapret();
}

// Atomically release lock and sleep on chan.
// Reacquires lock when awakened.
void
sleep(void *chan, struct spinlock *lk)
{
  struct proc *p = myproc();
  
  // Must acquire p->lock in order to
  // change p->state and then call sched.
  // Once we hold p->lock, we can be
  // guaranteed that we won't miss any wakeup
  // (wakeup locks p->lock),
  // so it's okay to release lk.
  if(lk != &p->lock){  //DOC: sleeplock0
    acquire(&p->lock);  //DOC: sleeplock1
    release(lk);
  }

  // Go to sleep.
  p->chan = chan;
  p->state = SLEEPING;

  sched();

  // Tidy up.
  p->chan = 0;

  // Reacquire original lock.
  if(lk != &p->lock){
    release(&p->lock);
    acquire(lk);
  }
}

// Wake up all processes sleeping on chan.
// Must be called without any p->lock.
void
wakeup(void *chan)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state == SLEEPING && p->chan == chan) {
      p->state = RUNNABLE;
    }
    release(&p->lock);
  }
}

// Wake up p if it is sleeping in wait(); used by exit().
// Caller must hold p->lock.
static void
wakeup1(struct proc *p)
{
  if(!holding(&p->lock))
    panic("wakeup1");
  if(p->chan == p && p->state == SLEEPING) {
    p->state = RUNNABLE;
  }
}

// Kill the process with the given pid.
// The victim won't exit until it tries to return
// to user space (see usertrap() in trap.c).
int
kill(int pid)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);
    if(p->pid == pid){
      p->killed = 1;
      if(p->state == SLEEPING){
        // Wake process from sleep().
        p->state = RUNNABLE;
      }
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

// Copy to either a user address, or kernel address,
// depending on usr_dst.
// Returns 0 on success, -1 on error.
int
either_copyout(int user_dst, uint64 dst, void *src, uint64 len)
{
  struct proc *p = myproc();
  if(user_dst){
    return copyout(p->pagetable, dst, src, len);
  } else {
    memmove((char *)dst, src, len);
    return 0;
  }
}

// Copy from either a user address, or kernel address,
// depending on usr_src.
// Returns 0 on success, -1 on error.
int
either_copyin(void *dst, int user_src, uint64 src, uint64 len)
{
  struct proc *p = myproc();
  if(user_src){
    return copyin(p->pagetable, dst, src, len);
  } else {
    memmove(dst, (char*)src, len);
    return 0;
  }
}

// Print a process listing to console.  For debugging.
// Runs when user types ^P on console.
// No lock to avoid wedging a stuck machine further.
void
procdump(void)
{
  static char *states[] = {
  [UNUSED]    "unused",
  [SLEEPING]  "sleep ",
  [RUNNABLE]  "runble",
  [RUNNING]   "run   ",
  [ZOMBIE]    "zombie"
  };
  struct proc *p;
  char *state;

  printf("\n");
  for(p = proc; p < &proc[NPROC]; p++){
    if(p->state == UNUSED)
      continue;
    if(p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";
    printf("%d %s %s", p->pid, state, p->name);
    printf("\n");
  }
}
