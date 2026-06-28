#ifndef XV6_VFS_PORT_H
#define XV6_VFS_PORT_H

#include "types.h"

struct seqbuf {
  char *buf;
  int cap;
  int len;
};

static inline void
seq_init(struct seqbuf *s, char *buf, int cap)
{
  s->buf = buf;
  s->cap = cap;
  s->len = 0;
  if(cap > 0)
    s->buf[0] = 0;
}

static inline void
seq_putc(struct seqbuf *s, char c)
{
  if(s->len + 1 >= s->cap)
    return;
  s->buf[s->len++] = c;
  s->buf[s->len] = 0;
}

static inline void
seq_puts(struct seqbuf *s, const char *p)
{
  while(*p)
    seq_putc(s, *p++);
}

static inline void
seq_putu(struct seqbuf *s, uint64 x)
{
  char tmp[32];
  int i = 0;

  if(x == 0){
    seq_putc(s, '0');
    return;
  }

  while(x > 0 && i < sizeof(tmp)){
    tmp[i++] = '0' + x % 10;
    x /= 10;
  }
  while(i > 0)
    seq_putc(s, tmp[--i]);
}

static inline void
seq_puti(struct seqbuf *s, int x)
{
  if(x < 0){
    seq_putc(s, '-');
    seq_putu(s, (uint64)-x);
  } else {
    seq_putu(s, (uint64)x);
  }
}

static inline void
seq_kv(struct seqbuf *s, const char *key, uint64 value, const char *unit)
{
  seq_puts(s, key);
  seq_puts(s, ": ");
  seq_putu(s, value);
  if(unit && unit[0]){
    seq_putc(s, ' ');
    seq_puts(s, unit);
  }
  seq_putc(s, '\n');
}

int  procfs_port_pid_exists(int pid);
int  procfs_port_list_pids(int *pids, int max);
int  procfs_port_list_fds(int pid, int *fds, int max);

void procfs_port_show_uptime(struct seqbuf *s);
void procfs_port_show_meminfo(struct seqbuf *s);
void procfs_port_show_stat(struct seqbuf *s);
void procfs_port_show_pagecache(struct seqbuf *s);
void procfs_port_show_writeback(struct seqbuf *s);
void procfs_port_show_reclaim(struct seqbuf *s);
void procfs_port_show_pid_status(struct seqbuf *s, int pid);
void procfs_port_show_pid_maps(struct seqbuf *s, int pid);
void procfs_port_show_pid_fd(struct seqbuf *s, int pid, int fd);

#endif


