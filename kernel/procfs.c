#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "fs.h"
#include "stat.h"
#include "vfs.h"
#include "vfs_port.h"

#define PROCFS_DYN_NODES 64
#define PROCFS_INO_ROOT  1
#define PROCFS_INO_BASE  100

enum procfs_kind {
  P_ROOT,
  P_UPTIME,
  P_MEMINFO,
  P_STAT,
  P_PAGECACHE,
  P_WRITEBACK,
  P_RECLAIM,
  P_PID_DIR,
  P_PID_STATUS,
  P_PID_MAPS,
  P_PID_FD_DIR,
  P_PID_FD_FILE,
};

struct procfs_node {
  int used;
  int dynamic;
  int kind;
  int pid;
  int fd;
  struct vnode vn;
};

static int  procfs_lookup(struct vnode *dir, char *name, struct vnode **out);
static int  procfs_read(struct vnode *vn, int user_dst, uint64 dst, uint off, uint n);
static int  procfs_write(struct vnode *vn, int user_src, uint64 src, uint off, uint n);
static int  procfs_stat(struct vnode *vn, struct stat *st);
static void procfs_release(struct vnode *vn);

static const struct vnode_ops procfs_ops = {
  .lookup = procfs_lookup,
  .create = 0,
  .unlink = 0,
  .read = procfs_read,
  .write = procfs_write,
  .truncate = 0,
  .stat = procfs_stat,
  .release = procfs_release,
};

static struct procfs_node root_node;
static struct procfs_node uptime_node;
static struct procfs_node meminfo_node;
static struct procfs_node stat_node;
static struct procfs_node pagecache_node;
static struct procfs_node writeback_node;
static struct procfs_node reclaim_node;

static struct {
  struct spinlock lock;
  struct procfs_node nodes[PROCFS_DYN_NODES];
} pdyn;

static int
procfs_atoi(char *s, int *out)
{
  int x = 0;

  if(*s == 0)
    return -1;
  while(*s){
    if(*s < '0' || *s > '9')
      return -1;
    x = x * 10 + (*s - '0');
    s++;
  }
  *out = x;
  return 0;
}

static struct vnode*
procfs_static_file(char *name)
{
  if(strncmp(name, "uptime", DIRSIZ) == 0)
    return &uptime_node.vn;
  if(strncmp(name, "meminfo", DIRSIZ) == 0)
    return &meminfo_node.vn;
  if(strncmp(name, "stat", DIRSIZ) == 0)
    return &stat_node.vn;
  if(strncmp(name, "pagecache", DIRSIZ) == 0)
    return &pagecache_node.vn;
  if(strncmp(name, "writeback", DIRSIZ) == 0)
    return &writeback_node.vn;
  if(strncmp(name, "reclaim", DIRSIZ) == 0)
    return &reclaim_node.vn;
  return 0;
}

static struct vnode*
procfs_alloc_dyn(int kind, int pid, int fd, short type, uint ino, char *name)
{
  acquire(&pdyn.lock);
  for(int i = 0; i < PROCFS_DYN_NODES; i++){
    struct procfs_node *n = &pdyn.nodes[i];
    if(n->used == 0){
      n->used = 1;
      n->dynamic = 1;
      n->kind = kind;
      n->pid = pid;
      n->fd = fd;
      vfs_node_init(&n->vn, type, ino, name, &procfs_ops, n, VNODE_DYNAMIC);
      vfs_ref(&n->vn);
      release(&pdyn.lock);
      return &n->vn;
    }
  }
  release(&pdyn.lock);
  return 0;
}

static int
procfs_lookup(struct vnode *dir, char *name, struct vnode **out)
{
  struct procfs_node *n = dir->data;
  struct vnode *vn;
  int pid, fd;

  *out = 0;

  if(strncmp(name, ".", DIRSIZ) == 0){
    vfs_ref(dir);
    *out = dir;
    return 0;
  }

  if(n->kind == P_ROOT){
    vn = procfs_static_file(name);
    if(vn){
      vfs_ref(vn);
      *out = vn;
      return 0;
    }

    if(procfs_atoi(name, &pid) == 0 && procfs_port_pid_exists(pid)){
      vn = procfs_alloc_dyn(P_PID_DIR, pid, -1, T_DIR,
                            PROCFS_INO_BASE + pid * 16, name);
      if(vn == 0)
        return -1;
      *out = vn;
      return 0;
    }
    return -1;
  }

  if(n->kind == P_PID_DIR){
    if(strncmp(name, "status", DIRSIZ) == 0){
      vn = procfs_alloc_dyn(P_PID_STATUS, n->pid, -1, T_FILE,
                            PROCFS_INO_BASE + n->pid * 16 + 1, "status");
      if(vn == 0) return -1;
      *out = vn;
      return 0;
    }
    if(strncmp(name, "maps", DIRSIZ) == 0){
      vn = procfs_alloc_dyn(P_PID_MAPS, n->pid, -1, T_FILE,
                            PROCFS_INO_BASE + n->pid * 16 + 2, "maps");
      if(vn == 0) return -1;
      *out = vn;
      return 0;
    }
    if(strncmp(name, "fd", DIRSIZ) == 0){
      vn = procfs_alloc_dyn(P_PID_FD_DIR, n->pid, -1, T_DIR,
                            PROCFS_INO_BASE + n->pid * 16 + 3, "fd");
      if(vn == 0) return -1;
      *out = vn;
      return 0;
    }
    return -1;
  }

  if(n->kind == P_PID_FD_DIR){
    if(procfs_atoi(name, &fd) == 0){
      int fds[NOFILE];
      int nfds = procfs_port_list_fds(n->pid, fds, NOFILE);
      for(int i = 0; i < nfds; i++){
        if(fds[i] == fd){
          vn = procfs_alloc_dyn(P_PID_FD_FILE, n->pid, fd, T_FILE,
                                PROCFS_INO_BASE + n->pid * 16 + 4 + fd, name);
          if(vn == 0) return -1;
          *out = vn;
          return 0;
        }
      }
    }
    return -1;
  }

  return -1;
}

static int
procfs_read_root(char *buf, int cap)
{
  int len = 0;
  int pids[NPROC];
  int npid;
  char name[DIRSIZ];

  vfs_dirbuf_add(buf, cap, &len, PROCFS_INO_ROOT, ".");
  vfs_dirbuf_add(buf, cap, &len, PROCFS_INO_ROOT, "..");
  vfs_dirbuf_add(buf, cap, &len, uptime_node.vn.ino, "uptime");
  vfs_dirbuf_add(buf, cap, &len, meminfo_node.vn.ino, "meminfo");
  vfs_dirbuf_add(buf, cap, &len, stat_node.vn.ino, "stat");
  vfs_dirbuf_add(buf, cap, &len, pagecache_node.vn.ino, "pagecache");
  vfs_dirbuf_add(buf, cap, &len, writeback_node.vn.ino, "writeback");
  vfs_dirbuf_add(buf, cap, &len, reclaim_node.vn.ino, "reclaim");

  npid = procfs_port_list_pids(pids, NPROC);
  for(int i = 0; i < npid; i++){
    memset(name, 0, sizeof(name));
    struct seqbuf s;
    seq_init(&s, name, sizeof(name));
    seq_puti(&s, pids[i]);
    vfs_dirbuf_add(buf, cap, &len, PROCFS_INO_BASE + pids[i] * 16, name);
  }
  return len;
}

static int
procfs_read_pid_dir(struct procfs_node *n, char *buf, int cap)
{
  int len = 0;

  vfs_dirbuf_add(buf, cap, &len, PROCFS_INO_BASE + n->pid * 16, ".");
  vfs_dirbuf_add(buf, cap, &len, PROCFS_INO_ROOT, "..");
  vfs_dirbuf_add(buf, cap, &len, PROCFS_INO_BASE + n->pid * 16 + 1, "status");
  vfs_dirbuf_add(buf, cap, &len, PROCFS_INO_BASE + n->pid * 16 + 2, "maps");
  vfs_dirbuf_add(buf, cap, &len, PROCFS_INO_BASE + n->pid * 16 + 3, "fd");
  return len;
}

static int
procfs_read_fd_dir(struct procfs_node *n, char *buf, int cap)
{
  int len = 0;
  int fds[NOFILE];
  int nfds = procfs_port_list_fds(n->pid, fds, NOFILE);
  char name[DIRSIZ];

  vfs_dirbuf_add(buf, cap, &len, PROCFS_INO_BASE + n->pid * 16 + 3, ".");
  vfs_dirbuf_add(buf, cap, &len, PROCFS_INO_BASE + n->pid * 16, "..");

  for(int i = 0; i < nfds; i++){
    memset(name, 0, sizeof(name));
    struct seqbuf s;
    seq_init(&s, name, sizeof(name));
    seq_puti(&s, fds[i]);
    vfs_dirbuf_add(buf, cap, &len, PROCFS_INO_BASE + n->pid * 16 + 4 + fds[i], name);
  }
  return len;
}

static int
procfs_show_file(struct procfs_node *n, char *buf, int cap)
{
  struct seqbuf s;

  seq_init(&s, buf, cap);
  switch(n->kind){
  case P_UPTIME:
    procfs_port_show_uptime(&s);
    break;
  case P_MEMINFO:
    procfs_port_show_meminfo(&s);
    break;
  case P_STAT:
    procfs_port_show_stat(&s);
    break;
  case P_PAGECACHE:
    procfs_port_show_pagecache(&s);
    break;
  case P_WRITEBACK:
    procfs_port_show_writeback(&s);
    break;
  case P_RECLAIM:
    procfs_port_show_reclaim(&s);
    break;
  case P_PID_STATUS:
    procfs_port_show_pid_status(&s, n->pid);
    break;
  case P_PID_MAPS:
    procfs_port_show_pid_maps(&s, n->pid);
    break;
  case P_PID_FD_FILE:
    procfs_port_show_pid_fd(&s, n->pid, n->fd);
    break;
  default:
    break;
  }
  return s.len;
}

static int
procfs_read(struct vnode *vn, int user_dst, uint64 dst, uint off, uint n)
{
  struct procfs_node *pn = vn->data;
  char *buf;
  int len, r;

  buf = kalloc();
  if(buf == 0)
    return -1;
  memset(buf, 0, PGSIZE);

  if(vn->type == T_DIR){
    if(pn->kind == P_ROOT)
      len = procfs_read_root(buf, PGSIZE);
    else if(pn->kind == P_PID_DIR)
      len = procfs_read_pid_dir(pn, buf, PGSIZE);
    else if(pn->kind == P_PID_FD_DIR)
      len = procfs_read_fd_dir(pn, buf, PGSIZE);
    else
      len = 0;
  } else {
    len = procfs_show_file(pn, buf, PGSIZE);
  }

  r = vfs_copyout_buf(user_dst, dst, off, n, buf, len);
  kfree(buf);
  return r;
}

static int
procfs_write(struct vnode *vn, int user_src, uint64 src, uint off, uint n)
{
  return -1;
}

static int
procfs_stat(struct vnode *vn, struct stat *st)
{
  memset(st, 0, sizeof(*st));
  st->dev = 0;
  st->ino = vn->ino;
  st->type = vn->type;
  st->nlink = 1;
  st->size = vn->size;
  return 0;
}

static void
procfs_release(struct vnode *vn)
{
  struct procfs_node *n = vn->data;

  if(n == 0 || n->dynamic == 0)
    return;

  acquire(&pdyn.lock);
  n->used = 0;
  release(&pdyn.lock);
}

static void
procfs_static_node(struct procfs_node *n, int kind, short type, uint ino, char *name)
{
  memset(n, 0, sizeof(*n));
  n->used = 1;
  n->dynamic = 0;
  n->kind = kind;
  vfs_node_init(&n->vn, type, ino, name, &procfs_ops, n, VNODE_STATIC);
}

void
procfsinit(void)
{
  initlock(&pdyn.lock, "procfsdyn");

  procfs_static_node(&root_node, P_ROOT, T_DIR, PROCFS_INO_ROOT, "proc");
  procfs_static_node(&uptime_node, P_UPTIME, T_FILE, 2, "uptime");
  procfs_static_node(&meminfo_node, P_MEMINFO, T_FILE, 3, "meminfo");
  procfs_static_node(&stat_node, P_STAT, T_FILE, 4, "stat");
  procfs_static_node(&pagecache_node, P_PAGECACHE, T_FILE, 5, "pagecache");
  procfs_static_node(&writeback_node, P_WRITEBACK, T_FILE, 6, "writeback");
  procfs_static_node(&reclaim_node, P_RECLAIM, T_FILE, 7, "reclaim");

  vfs_mount("/proc", "procfs", &root_node.vn);
}

