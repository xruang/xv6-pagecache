#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "fs.h"
#include "sleeplock.h"
#include "file.h"
#include "vfs_port.h"

extern struct proc proc[NPROC];
extern struct spinlock tickslock;
extern uint ticks;

static char*
proc_state_name(enum procstate st)
{
  switch(st){
  case UNUSED:   return "unused";
 // case USED:     return "used";
  case SLEEPING: return "sleeping";
  case RUNNABLE: return "runnable";
  case RUNNING:  return "running";
  case ZOMBIE:   return "zombie";
  default:       return "unknown";
  }
}

static struct proc*
find_proc_locked(int pid)
{
  for(struct proc *p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);
    if(p->state != UNUSED && p->pid == pid)
      return p;
    release(&p->lock);
  }
  return 0;
}

int
procfs_port_pid_exists(int pid)
{
  struct proc *p = find_proc_locked(pid);
  if(p == 0)
    return 0;
  release(&p->lock);
  return 1;
}

int
procfs_port_list_pids(int *pids, int max)
{
  int n = 0;

  for(struct proc *p = proc; p < &proc[NPROC] && n < max; p++){
    acquire(&p->lock);
    if(p->state != UNUSED)
      pids[n++] = p->pid;
    release(&p->lock);
  }
  return n;
}

int
procfs_port_list_fds(int pid, int *fds, int max)
{
  struct proc *p;
  int n = 0;

  p = find_proc_locked(pid);
  if(p == 0)
    return 0;

  for(int i = 0; i < NOFILE && n < max; i++){
    if(p->ofile[i])
      fds[n++] = i;
  }
  release(&p->lock);
  return n;
}

void
procfs_port_show_uptime(struct seqbuf *s)
{
  uint t;

  acquire(&tickslock);
  t = ticks;
  release(&tickslock);

  seq_puts(s, "ticks ");
  seq_putu(s, t);
  seq_putc(s, '\n');
}

void
procfs_port_show_meminfo(struct seqbuf *s)
{
  seq_puts(s, "MemTotal: 0 kB\n");
  seq_puts(s, "MemFree: 0 kB\n");
  seq_puts(s, "Cached: 0 kB\n");
  seq_puts(s, "Dirty: 0 kB\n");
  seq_puts(s, "Writeback: 0 kB\n");
  seq_puts(s, "# Wire this to kalloc/pagecache/writeback counters in your tree.\n");
}

void
procfs_port_show_stat(struct seqbuf *s)
{
  int runnable = 0;
  int running = 0;
  int sleeping = 0;

  for(struct proc *p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);
    if(p->state == RUNNABLE)
      runnable++;
    else if(p->state == RUNNING)
      running++;
    else if(p->state == SLEEPING)
      sleeping++;
    release(&p->lock);
  }

  seq_kv(s, "procs_runnable", runnable, "");
  seq_kv(s, "procs_running", running, "");
  seq_kv(s, "procs_sleeping", sleeping, "");
}

void
procfs_port_show_pagecache(struct seqbuf *s)
{
  seq_puts(s, "nr_pagecache 0\n");
  seq_puts(s, "nr_file_pages 0\n");
  seq_puts(s, "nr_dirty 0\n");
  seq_puts(s, "nr_writeback 0\n");
  seq_puts(s, "hits 0\n");
  seq_puts(s, "misses 0\n");
}

void
procfs_port_show_writeback(struct seqbuf *s)
{
  seq_puts(s, "background_writeback 0\n");
  seq_puts(s, "sync_writeback 0\n");
  seq_puts(s, "pages_written 0\n");
  seq_puts(s, "writeback_errors 0\n");
}

void
procfs_port_show_reclaim(struct seqbuf *s)
{
  seq_puts(s, "pgscan 0\n");
  seq_puts(s, "pgsteal 0\n");
  seq_puts(s, "pgrefault 0\n");
  seq_puts(s, "swapin 0\n");
  seq_puts(s, "swapout 0\n");
}

void
procfs_port_show_pid_status(struct seqbuf *s, int pid)
{
  struct proc *p;

  p = find_proc_locked(pid);
  if(p == 0){
    seq_puts(s, "State: gone\n");
    return;
  }

  seq_puts(s, "Name:\t");
  seq_puts(s, p->name);
  seq_putc(s, '\n');
  seq_puts(s, "Pid:\t");
  seq_puti(s, p->pid);
  seq_putc(s, '\n');
  seq_puts(s, "State:\t");
  seq_puts(s, proc_state_name(p->state));
  seq_putc(s, '\n');
  seq_puts(s, "Size:\t");
  seq_putu(s, p->sz);
  seq_putc(s, '\n');
  seq_puts(s, "Killed:\t");
  seq_puti(s, p->killed);
  seq_putc(s, '\n');
  release(&p->lock);
}

void
procfs_port_show_pid_maps(struct seqbuf *s, int pid)
{
  seq_puts(s, "# Wire this to your VMA array/list.\n");
  seq_puts(s, "# Recommended columns: start end prot flags file_off path\n");
}

void
procfs_port_show_pid_fd(struct seqbuf *s, int pid, int fd)
{
  struct proc *p;
  struct file *f;

  p = find_proc_locked(pid);
  if(p == 0){
    seq_puts(s, "gone\n");
    return;
  }

  if(fd < 0 || fd >= NOFILE || (f = p->ofile[fd]) == 0){
    release(&p->lock);
    seq_puts(s, "closed\n");
    return;
  }

  seq_puts(s, "fd ");
  seq_puti(s, fd);
  seq_puts(s, "\ntype ");
  seq_puti(s, f->type);
  seq_puts(s, "\nreadable ");
  seq_puti(s, f->readable);
  seq_puts(s, "\nwritable ");
  seq_puti(s, f->writable);
  seq_putc(s, '\n');
  release(&p->lock);
}

