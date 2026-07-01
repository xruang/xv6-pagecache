//
// Support functions for system calls that involve file descriptors.
//

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "fs.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "file.h"
#include "stat.h"
#include "proc.h"
#include "pagecache.h"

struct devsw devsw[NDEV];
struct {
  struct spinlock lock;
  struct file file[NFILE];
  struct sleeplock offlock[NFILE];
} ftable;

static struct sleeplock*
fileofflock(struct file *f)
{
  int i = f - ftable.file;
  if(i < 0 || i >= NFILE)
    panic("fileofflock");
  return &ftable.offlock[i];
}


void
fileinit(void)
{
  initlock(&ftable.lock, "ftable");
  for(int i = 0; i < NFILE; i++)
    initsleeplock(&ftable.offlock[i], "fileoff");
}


// Allocate a file structure.
struct file*
filealloc(void)
{
  struct file *f;

  acquire(&ftable.lock);
  for(f = ftable.file; f < ftable.file + NFILE; f++){
    if(f->ref == 0){
      f->ref = 1;
      release(&ftable.lock);
      return f;
    }
  }
  release(&ftable.lock);
  return 0;
}


// Increment ref count for file f.
struct file*
filedup(struct file *f)
{
  acquire(&ftable.lock);
  if(f->ref < 1)
    panic("filedup");
  f->ref++;
  release(&ftable.lock);
  return f;
}

// Close file f.  (Decrement ref count, close when reaches 0.)
void
fileclose(struct file *f)
{
  struct file ff;

  acquire(&ftable.lock);
  if(f->ref < 1)
    panic("fileclose");
  if(--f->ref > 0){
    release(&ftable.lock);
    return;
  }
  ff = *f;
  f->ref = 0;
  f->type = FD_NONE;
  release(&ftable.lock);

  if(ff.type == FD_PIPE){
    pipeclose(ff.pipe, ff.writable);
  } else if(ff.type == FD_INODE || ff.type == FD_DEVICE){
    if(ff.type == FD_INODE){
      int type;
      int nlink;

      ilock(ff.ip);
      type = ff.ip->type;
      nlink = ff.ip->nlink;
      iunlock(ff.ip);

      if(type == T_FILE){
        pcache_flush_inode(ff.ip);
        if(nlink == 0)
          pcache_discard_inode(ff.ip);
      }
    }

    begin_op();
    iput(ff.ip);
    end_op();
  }
}

// Get metadata about file f.
// addr is a user virtual address, pointing to a struct stat.
int
filestat(struct file *f, uint64 addr)
{
  struct proc *p = myproc();
  struct stat st;
  
  if(f->type == FD_INODE || f->type == FD_DEVICE){
    ilock(f->ip);
    stati(f->ip, &st);
    iunlock(f->ip);
    if(copyout(p->pagetable, addr, (char *)&st, sizeof(st)) < 0)
      return -1;
    return 0;
  }
  return -1;
}

// Read from file f.
// addr is a user virtual address.
int
fileread(struct file *f, uint64 addr, int n)
{
  int r = 0;

  if(f->readable == 0)
    return -1;

  if(f->type == FD_PIPE){
    r = piperead(f->pipe, addr, n);
  } else if(f->type == FD_DEVICE){
    if(f->major < 0 || f->major >= NDEV || !devsw[f->major].read)
      return -1;
    r = devsw[f->major].read(1, addr, n);
  } else if(f->type == FD_INODE){
    int type;

    ilock(f->ip);
    type = f->ip->type;
    iunlock(f->ip);

    if(type == T_FILE){
      acquiresleep(fileofflock(f));
      r = pcache_read(f->ip, 1, addr, f->off, n);
      if(r > 0)
        f->off += r;
      releasesleep(fileofflock(f));
    } else {
      ilock(f->ip);
      r = readi(f->ip, 1, addr, f->off, n);
      if(r > 0)
        f->off += r;
      iunlock(f->ip);
    }
  } else {
    panic("fileread");
  }

  return r;
}


int
filewrite(struct file *f, uint64 addr, int n)
{
  int r, ret = 0;

  if(f->writable == 0)
    return -1;

  if(f->type == FD_PIPE){
    ret = pipewrite(f->pipe, addr, n);
  } else if(f->type == FD_DEVICE){
    if(f->major < 0 || f->major >= NDEV || !devsw[f->major].write)
      return -1;
    ret = devsw[f->major].write(1, addr, n);
  } else if(f->type == FD_INODE){
    int type;

    ilock(f->ip);
    type = f->ip->type;
    iunlock(f->ip);

    if(type == T_FILE){
      int max = ((MAXOPBLOCKS - 1 - 1 - 2) / 2) * BSIZE;
      int i = 0;

      acquiresleep(fileofflock(f));

      while(i < n){
        int n1 = n - i;
        if(n1 > max)
          n1 = max;

        r = pcache_write(f->ip, 1, addr + i, f->off, n1);
        if(r <= 0)
          break;

        f->off += r;
        i += r;

        if(r != n1)
          break;
      }

      releasesleep(fileofflock(f));
      return i == n ? n : -1;
    }

    int max = ((MAXOPBLOCKS - 1 - 1 - 2) / 2) * BSIZE;
    int i = 0;

    while(i < n){
      int n1 = n - i;
      if(n1 > max)
        n1 = max;

      begin_op();
      ilock(f->ip);
      if((r = writei(f->ip, 1, addr + i, f->off, n1)) > 0)
        f->off += r;
      iunlock(f->ip);
      end_op();

      if(r != n1)
        break;
      i += r;
    }

    ret = (i == n ? n : -1);
  } else {
    panic("filewrite");
  }

  return ret;
}

int
filereadat(struct file *f, uint64 addr, int n, uint off)
{
  int r;

  if(f->readable == 0 || f->type != FD_INODE)
    return -1;

  ilock(f->ip);
  r = readi(f->ip, 0, addr, off, n);
  iunlock(f->ip);
  return r;
}

int
filewriteat(struct file *f, uint64 addr, int n, uint off)
{
  int i, r;

  if(f->writable == 0 || f->type != FD_INODE)
    return -1;

  // A single log transaction cannot modify an arbitrary number of blocks.
  int max = ((MAXOPBLOCKS - 1 - 1 - 2) / 2) * BSIZE;

  for(i = 0; i < n; i += r){
    int n1 = n - i;
    if(n1 > max)
      n1 = max;

    begin_op();
    ilock(f->ip);
    r = writei(f->ip, 0, addr + i, off + i, n1);
    iunlock(f->ip);
    end_op();

    if(r != n1)
      break;
  }

  return i == n ? n : -1;
}
