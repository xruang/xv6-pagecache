#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "proc.h"
#include "defs.h"
#include "fs.h"
#include "stat.h"
#include "vfs.h"

#define TMPFS_MAX_NODES      128
#define TMPFS_MAX_FILE_PAGES 128
#define TMPFS_INO_BASE       10000

struct tmpfs_node {
  int used;
  int unlinked;
  short type;
  uint ino;
  uint size;
  char name[DIRSIZ];
  struct sleeplock lock;
  struct tmpfs_node *parent;
  struct tmpfs_node *child;
  struct tmpfs_node *sibling;
  char *pages[TMPFS_MAX_FILE_PAGES];
  struct vnode vn;
};

static int tmpfs_lookup(struct vnode *dir, char *name, struct vnode **out);
static int tmpfs_create(struct vnode *dir, char *name, short type, int mode, struct vnode **out);
static int tmpfs_unlink(struct vnode *dir, char *name);
static int tmpfs_read(struct vnode *vn, int user_dst, uint64 dst, uint off, uint n);
static int tmpfs_write(struct vnode *vn, int user_src, uint64 src, uint off, uint n);
static int tmpfs_truncate(struct vnode *vn, uint size);
static int tmpfs_stat(struct vnode *vn, struct stat *st);
static void tmpfs_release(struct vnode *vn);

static const struct vnode_ops tmpfs_ops = {
  .lookup = tmpfs_lookup,
  .create = tmpfs_create,
  .unlink = tmpfs_unlink,
  .read = tmpfs_read,
  .write = tmpfs_write,
  .truncate = tmpfs_truncate,
  .stat = tmpfs_stat,
  .release = tmpfs_release,
};

static struct {
  struct spinlock lock;
  uint next_ino;
  struct tmpfs_node nodes[TMPFS_MAX_NODES];
  struct tmpfs_node *root;
} tmpfs;

static int
tmpfs_nameeq(char *a, char *b)
{
  return strncmp(a, b, DIRSIZ) == 0;
}

static void
tmpfs_vnode_refresh(struct tmpfs_node *n)
{
  n->vn.type = n->type;
  n->vn.ino = n->ino;
  n->vn.size = n->size;
}

static struct tmpfs_node*
tmpfs_alloc_node(struct tmpfs_node *parent, char *name, short type)
{
  struct tmpfs_node *n = 0;

  acquire(&tmpfs.lock);
  for(int i = 0; i < TMPFS_MAX_NODES; i++){
    if(tmpfs.nodes[i].used == 0){
      n = &tmpfs.nodes[i];
      memset(n, 0, sizeof(*n));
      n->used = 1;
      n->type = type;
      n->ino = tmpfs.next_ino++;
      n->parent = parent;
      safestrcpy(n->name, name, sizeof(n->name));
      initsleeplock(&n->lock, "tmpfsnode");
      vfs_node_init(&n->vn, type, n->ino, name, &tmpfs_ops, n, VNODE_STATIC);
      if(parent){
        n->sibling = parent->child;
        parent->child = n;
      }
      break;
    }
  }
  release(&tmpfs.lock);
  return n;
}

static struct tmpfs_node*
tmpfs_find_child(struct tmpfs_node *dir, char *name)
{
  struct tmpfs_node *c;

  for(c = dir->child; c; c = c->sibling){
    if(c->used && c->unlinked == 0 && tmpfs_nameeq(c->name, name))
      return c;
  }
  return 0;
}

static int
tmpfs_lookup(struct vnode *dir, char *name, struct vnode **out)
{
  struct tmpfs_node *d = dir->data;
  struct tmpfs_node *c;

  *out = 0;

  if(dir->type != T_DIR)
    return -1;

  if(tmpfs_nameeq(name, ".")){
    vfs_ref(dir);
    *out = dir;
    return 0;
  }

  if(tmpfs_nameeq(name, "..")){
    c = d->parent ? d->parent : d;
    vfs_ref(&c->vn);
    *out = &c->vn;
    return 0;
  }

  acquire(&tmpfs.lock);
  c = tmpfs_find_child(d, name);
  if(c)
    vfs_ref(&c->vn);
  release(&tmpfs.lock);

  if(c == 0)
    return -1;
  *out = &c->vn;
  return 0;
}

static int
tmpfs_create(struct vnode *dir, char *name, short type, int mode, struct vnode **out)
{
  struct tmpfs_node *d = dir->data;
  struct tmpfs_node *n;

  *out = 0;
  if(dir->type != T_DIR || name[0] == 0)
    return -1;

  acquire(&tmpfs.lock);
  n = tmpfs_find_child(d, name);
  if(n){
    vfs_ref(&n->vn);
    release(&tmpfs.lock);
    if(type == T_FILE && n->type == T_FILE){
      *out = &n->vn;
      return 0;
    }
    vfs_put(&n->vn);
    return -1;
  }
  release(&tmpfs.lock);

  n = tmpfs_alloc_node(d, name, type);
  if(n == 0)
    return -1;
  vfs_ref(&n->vn);
  *out = &n->vn;
  return 0;
}

static int
tmpfs_dir_empty(struct tmpfs_node *d)
{
  struct tmpfs_node *c;

  for(c = d->child; c; c = c->sibling){
    if(c->used && c->unlinked == 0)
      return 0;
  }
  return 1;
}

static int
tmpfs_free_file_pages(struct tmpfs_node *n, uint from_page)
{
  for(uint i = from_page; i < TMPFS_MAX_FILE_PAGES; i++){
    if(n->pages[i]){
      kfree(n->pages[i]);
      n->pages[i] = 0;
    }
  }
  return 0;
}

static void
tmpfs_reclaim_node(struct tmpfs_node *n)
{
  acquiresleep(&n->lock);
  tmpfs_free_file_pages(n, 0);
  n->size = 0;
  tmpfs_vnode_refresh(n);
  releasesleep(&n->lock);

  acquire(&tmpfs.lock);
  n->used = 0;
  release(&tmpfs.lock);
}

static int
tmpfs_unlink(struct vnode *dir, char *name)
{
  struct tmpfs_node *d = dir->data;
  struct tmpfs_node *prev = 0;
  struct tmpfs_node *c;
  int open_refs;

  if(dir->type != T_DIR)
    return -1;

  acquire(&tmpfs.lock);
  for(c = d->child; c; prev = c, c = c->sibling){
    if(c->used && c->unlinked == 0 && tmpfs_nameeq(c->name, name))
      break;
  }
  if(c == 0){
    release(&tmpfs.lock);
    return -1;
  }
  if(c->type == T_DIR && !tmpfs_dir_empty(c)){
    release(&tmpfs.lock);
    return -1;
  }
  if(prev)
    prev->sibling = c->sibling;
  else
    d->child = c->sibling;
  c->unlinked = 1;
  release(&tmpfs.lock);

  acquire(&c->vn.lock);
  open_refs = c->vn.ref;
  release(&c->vn.lock);
  if(open_refs == 0)
    tmpfs_reclaim_node(c);
  return 0;
}

static int
tmpfs_read_dir(struct tmpfs_node *d, int user_dst, uint64 dst, uint off, uint n)
{
  char *buf;
  int len = 0;
  int r;

  buf = kalloc();
  if(buf == 0)
    return -1;
  memset(buf, 0, PGSIZE);

  acquire(&tmpfs.lock);
  vfs_dirbuf_add(buf, PGSIZE, &len, d->ino, ".");
  vfs_dirbuf_add(buf, PGSIZE, &len, d->parent ? d->parent->ino : d->ino, "..");
  for(struct tmpfs_node *c = d->child; c; c = c->sibling){
    if(c->used && c->unlinked == 0)
      vfs_dirbuf_add(buf, PGSIZE, &len, c->ino, c->name);
  }
  release(&tmpfs.lock);

  r = vfs_copyout_buf(user_dst, dst, off, n, buf, len);
  kfree(buf);
  return r;
}

static int
tmpfs_read_file(struct tmpfs_node *n, int user_dst, uint64 dst, uint off, uint count)
{
  uint tot = 0;

  acquiresleep(&n->lock);
  if(off >= n->size){
    releasesleep(&n->lock);
    return 0;
  }
  if(off + count > n->size)
    count = n->size - off;

  while(tot < count){
    uint pos = off + tot;
    uint pgno = pos / PGSIZE;
    uint pgoff = pos % PGSIZE;
    uint ncopy = PGSIZE - pgoff;
    char zero[64];

    if(ncopy > count - tot)
      ncopy = count - tot;

    if(pgno >= TMPFS_MAX_FILE_PAGES){
      releasesleep(&n->lock);
      return tot;
    }

    if(n->pages[pgno]){
      if(either_copyout(user_dst, dst + tot, n->pages[pgno] + pgoff, ncopy) < 0){
        releasesleep(&n->lock);
        return -1;
      }
    } else {
      memset(zero, 0, sizeof(zero));
      uint done = 0;
      while(done < ncopy){
        uint z = ncopy - done;
        if(z > sizeof(zero))
          z = sizeof(zero);
        if(either_copyout(user_dst, dst + tot + done, zero, z) < 0){
          releasesleep(&n->lock);
          return -1;
        }
        done += z;
      }
    }
    tot += ncopy;
  }
  releasesleep(&n->lock);
  return tot;
}

static int
tmpfs_read(struct vnode *vn, int user_dst, uint64 dst, uint off, uint n)
{
  struct tmpfs_node *tn = vn->data;

  if(tn->type == T_DIR)
    return tmpfs_read_dir(tn, user_dst, dst, off, n);
  if(tn->type == T_FILE)
    return tmpfs_read_file(tn, user_dst, dst, off, n);
  return -1;
}

static int
tmpfs_write(struct vnode *vn, int user_src, uint64 src, uint off, uint count)
{
  struct tmpfs_node *n = vn->data;
  uint tot = 0;

  if(n->type != T_FILE)
    return -1;

  if(off + count < off)
    return -1;
  if((off + count + PGSIZE - 1) / PGSIZE > TMPFS_MAX_FILE_PAGES)
    return -1;

  acquiresleep(&n->lock);
  while(tot < count){
    uint pos = off + tot;
    uint pgno = pos / PGSIZE;
    uint pgoff = pos % PGSIZE;
    uint ncopy = PGSIZE - pgoff;

    if(ncopy > count - tot)
      ncopy = count - tot;
    if(n->pages[pgno] == 0){
      n->pages[pgno] = kalloc();
      if(n->pages[pgno] == 0){
        releasesleep(&n->lock);
        return tot ? tot : -1;
      }
      memset(n->pages[pgno], 0, PGSIZE);
    }
    if(either_copyin(n->pages[pgno] + pgoff, user_src, src + tot, ncopy) < 0){
      releasesleep(&n->lock);
      return -1;
    }
    tot += ncopy;
  }
  if(off + tot > n->size)
    n->size = off + tot;
  tmpfs_vnode_refresh(n);
  releasesleep(&n->lock);
  return tot;
}

static int
tmpfs_truncate(struct vnode *vn, uint size)
{
  struct tmpfs_node *n = vn->data;
  uint keep_pages;

  if(n->type != T_FILE)
    return -1;
  if((size + PGSIZE - 1) / PGSIZE > TMPFS_MAX_FILE_PAGES)
    return -1;

  acquiresleep(&n->lock);
  if(size < n->size){
    keep_pages = (size + PGSIZE - 1) / PGSIZE;
    tmpfs_free_file_pages(n, keep_pages);
    if(size % PGSIZE && keep_pages > 0 && n->pages[keep_pages - 1])
      memset(n->pages[keep_pages - 1] + (size % PGSIZE), 0, PGSIZE - (size % PGSIZE));
  }
  n->size = size;
  tmpfs_vnode_refresh(n);
  releasesleep(&n->lock);
  return 0;
}

static int
tmpfs_stat(struct vnode *vn, struct stat *st)
{
  struct tmpfs_node *n = vn->data;

  memset(st, 0, sizeof(*st));
  acquiresleep(&n->lock);
  st->dev = 0;
  st->ino = n->ino;
  st->type = n->type;
  st->nlink = n->type == T_DIR ? 2 : 1;
  st->size = n->size;
  releasesleep(&n->lock);
  return 0;
}

static void
tmpfs_release(struct vnode *vn)
{
  struct tmpfs_node *n = vn->data;

  if(n && n->unlinked)
    tmpfs_reclaim_node(n);
}

void
tmpfsinit(void)
{
  initlock(&tmpfs.lock, "tmpfs");
  tmpfs.next_ino = TMPFS_INO_BASE;
  tmpfs.root = tmpfs_alloc_node(0, "tmp", T_DIR);
  if(tmpfs.root == 0)
    panic("tmpfsinit");
  tmpfs.root->parent = tmpfs.root;
  vfs_mount("/tmp", "tmpfs", &tmpfs.root->vn);
}
