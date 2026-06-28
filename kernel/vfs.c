#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "fs.h"
#include "sleeplock.h"
#include "fcntl.h"
#include "file.h"
#include "stat.h"
#include "vfs.h"

struct {
  struct spinlock lock;
  struct vfs_mount mnt[VFS_MAX_MOUNTS];
} vfstab;

static int
vfs_streq(const char *a, const char *b)
{
  while(*a && *b && *a == *b){
    a++;
    b++;
  }
  return *a == 0 && *b == 0;
}

static int
vfs_path_prefix(char *path, char *prefix)
{
  int n = strlen(prefix);

  if(n == 1 && prefix[0] == '/')
    return path[0] == '/';

  if(strncmp(path, prefix, n) != 0)
    return 0;

  return path[n] == 0 || path[n] == '/';
}

static char*
vfs_skipelem(char *path, char *name)
{
  int len;

  while(*path == '/')
    path++;
  if(*path == 0)
    return 0;

  char *s = path;
  while(*path != '/' && *path != 0)
    path++;

  len = path - s;
  if(len >= DIRSIZ)
    memmove(name, s, DIRSIZ);
  else {
    memmove(name, s, len);
    name[len] = 0;
  }

  while(*path == '/')
    path++;
  return path;
}

void
vfsinit(void)
{
  initlock(&vfstab.lock, "vfs");
}

void
vfs_node_init(struct vnode *vn, short type, uint ino, const char *name,
              const struct vnode_ops *ops, void *data, uint flags)
{
  memset(vn, 0, sizeof(*vn));
  initlock(&vn->lock, "vnode");
  vn->type = type;
  vn->ino = ino;
  vn->ops = ops;
  vn->data = data;
  vn->flags = flags;
  if(name)
    safestrcpy(vn->name, name, sizeof(vn->name));
}

void
vfs_ref(struct vnode *vn)
{
  acquire(&vn->lock);
  vn->ref++;
  release(&vn->lock);
}

void
vfs_put(struct vnode *vn)
{
  int do_release = 0;

  acquire(&vn->lock);
  if(vn->ref < 1)
    panic("vfs_put");
  vn->ref--;
  if(vn->ref == 0 && vn->ops && vn->ops->release)
    do_release = 1;
  release(&vn->lock);

  if(do_release)
    vn->ops->release(vn);
}

int
vfs_mount(char *path, char *name, struct vnode *root)
{
  acquire(&vfstab.lock);
  for(int i = 0; i < VFS_MAX_MOUNTS; i++){
    if(vfstab.mnt[i].used == 0){
      struct vfs_mount *m = &vfstab.mnt[i];
      m->used = 1;
      safestrcpy(m->path, path, sizeof(m->path));
      safestrcpy(m->name, name, sizeof(m->name));
      m->pathlen = strlen(m->path);
      m->root = root;
      root->mnt = m;
      vfs_ref(root);
      release(&vfstab.lock);
      return 0;
    }
  }
  release(&vfstab.lock);
  return -1;
}

static struct vfs_mount*
vfs_find_mount(char *path)
{
  struct vfs_mount *best = 0;
  int bestlen = -1;

  acquire(&vfstab.lock);
  for(int i = 0; i < VFS_MAX_MOUNTS; i++){
    struct vfs_mount *m = &vfstab.mnt[i];
    if(m->used && vfs_path_prefix(path, m->path) && m->pathlen > bestlen){
      best = m;
      bestlen = m->pathlen;
    }
  }
  release(&vfstab.lock);
  return best;
}

int
vfs_is_mounted_path(char *path)
{
  return vfs_find_mount(path) != 0;
}

static char*
vfs_relative_path(struct vfs_mount *m, char *path)
{
  char *p = path + m->pathlen;

  if(m->pathlen == 1 && m->path[0] == '/')
    p = path + 1;
  if(*p == '/')
    p++;
  return p;
}

static int
vfs_lookup_path(char *path, struct vnode **out)
{
  char name[DIRSIZ];
  struct vfs_mount *m;
  struct vnode *vn, *next;
  char *p;

  *out = 0;
  m = vfs_find_mount(path);
  if(m == 0)
    return VFS_NOTMOUNTED;

  vn = m->root;
  vfs_ref(vn);

  p = vfs_relative_path(m, path);
  if(*p == 0){
    *out = vn;
    return 0;
  }

  while((p = vfs_skipelem(p, name)) != 0){
    if(vn->type != T_DIR || vn->ops == 0 || vn->ops->lookup == 0){
      vfs_put(vn);
      return -1;
    }
    if(vfs_streq(name, "."))
      continue;
    if(vfs_streq(name, "..")){
      continue;
    }
    if(vn->ops->lookup(vn, name, &next) < 0){
      vfs_put(vn);
      return -1;
    }
    vfs_put(vn);
    vn = next;
  }

  *out = vn;
  return 0;
}

static int
vfs_parent_path(char *path, struct vnode **parent, char name[DIRSIZ])
{
  char elem[DIRSIZ];
  struct vfs_mount *m;
  struct vnode *vn, *next;
  char *p, *last;

  *parent = 0;
  memset(name, 0, DIRSIZ);

  m = vfs_find_mount(path);
  if(m == 0)
    return VFS_NOTMOUNTED;

  vn = m->root;
  vfs_ref(vn);
  p = vfs_relative_path(m, path);
  if(*p == 0){
    vfs_put(vn);
    return -1;
  }

  for(;;){
    last = p;
    p = vfs_skipelem(p, elem);
    if(p == 0){
      safestrcpy(name, elem, DIRSIZ);
      *parent = vn;
      return 0;
    }
    if(*p == 0){
      safestrcpy(name, elem, DIRSIZ);
      *parent = vn;
      return 0;
    }
    if(vn->type != T_DIR || vn->ops == 0 || vn->ops->lookup == 0){
      vfs_put(vn);
      return -1;
    }
    if(vn->ops->lookup(vn, elem, &next) < 0){
      vfs_put(vn);
      return -1;
    }
    vfs_put(vn);
    vn = next;
    if(last == p){
      vfs_put(vn);
      return -1;
    }
  }
}

int
vfs_open(char *path, int omode, struct file **out)
{
  struct vnode *vn = 0, *dp = 0;
  struct file *f;
  char name[DIRSIZ];
  int r;

  *out = 0;
  if(!vfs_is_mounted_path(path))
    return VFS_NOTMOUNTED;

  if(omode & O_CREATE){
    r = vfs_parent_path(path, &dp, name);
    if(r < 0)
      return r;
    if(dp->ops == 0 || dp->ops->create == 0){
      vfs_put(dp);
      return -1;
    }
    r = dp->ops->create(dp, name, T_FILE, omode, &vn);
    vfs_put(dp);
    if(r < 0)
      return -1;
  } else {
    r = vfs_lookup_path(path, &vn);
    if(r < 0)
      return r;
  }

  if(vn->type == T_DIR && omode != O_RDONLY){
    vfs_put(vn);
    return -1;
  }

  if((omode & O_TRUNC) && vn->type == T_FILE){
    if(vn->ops == 0 || vn->ops->truncate == 0 || vn->ops->truncate(vn, 0) < 0){
      vfs_put(vn);
      return -1;
    }
  }

  if((f = filealloc()) == 0){
    vfs_put(vn);
    return -1;
  }

  f->type = FD_VNODE;
  f->vn = vn;
  f->off = 0;
  f->readable = !(omode & O_WRONLY);
  f->writable = (omode & O_WRONLY) || (omode & O_RDWR);
  *out = f;
  return 0;
}

int
vfs_mkdir(char *path)
{
  struct vnode *dp, *vn;
  char name[DIRSIZ];
  int r;

  r = vfs_parent_path(path, &dp, name);
  if(r < 0)
    return r;
  if(dp->ops == 0 || dp->ops->create == 0){
    vfs_put(dp);
    return -1;
  }
  r = dp->ops->create(dp, name, T_DIR, 0, &vn);
  vfs_put(dp);
  if(r < 0)
    return -1;
  vfs_put(vn);
  return 0;
}

int
vfs_unlink(char *path)
{
  struct vnode *dp;
  char name[DIRSIZ];
  int r;

  r = vfs_parent_path(path, &dp, name);
  if(r < 0)
    return r;
  if(dp->ops == 0 || dp->ops->unlink == 0){
    vfs_put(dp);
    return -1;
  }
  r = dp->ops->unlink(dp, name);
  vfs_put(dp);
  return r;
}

int
vfs_stat(char *path, uint64 user_dst)
{
  struct vnode *vn;
  struct stat st;
  int r;

  r = vfs_lookup_path(path, &vn);
  if(r < 0)
    return r;
  if(vn->ops == 0 || vn->ops->stat == 0){
    vfs_put(vn);
    return -1;
  }
  r = vn->ops->stat(vn, &st);
  vfs_put(vn);
  if(r < 0)
    return -1;
  if(copyout(myproc()->pagetable, user_dst, (char *)&st, sizeof(st)) < 0)
    return -1;
  return 0;
}

void
vfs_fileclose(struct file *f)
{
  if(f->vn)
    vfs_put(f->vn);
}

int
vfs_filestat(struct file *f, uint64 user_dst)
{
  struct stat st;

  if(f->vn == 0 || f->vn->ops == 0 || f->vn->ops->stat == 0)
    return -1;
  if(f->vn->ops->stat(f->vn, &st) < 0)
    return -1;
  if(copyout(myproc()->pagetable, user_dst, (char *)&st, sizeof(st)) < 0)
    return -1;
  return 0;
}

int
vfs_fileread(struct file *f, uint64 dst, int n)
{
  int r;

  if(f->readable == 0 || f->vn == 0 || f->vn->ops == 0 || f->vn->ops->read == 0)
    return -1;

  r = f->vn->ops->read(f->vn, 1, dst, f->off, n);
  if(r > 0)
    f->off += r;
  return r;
}

int
vfs_filewrite(struct file *f, uint64 src, int n)
{
  int r;

  if(f->writable == 0 || f->vn == 0 || f->vn->ops == 0 || f->vn->ops->write == 0)
    return -1;

  r = f->vn->ops->write(f->vn, 1, src, f->off, n);
  if(r > 0)
    f->off += r;
  return r;
}

int
vfs_dirbuf_add(char *buf, int cap, int *len, uint ino, const char *name)
{
  struct dirent de;

  if(*len + sizeof(de) > cap)
    return -1;
  memset(&de, 0, sizeof(de));
  de.inum = ino;
  safestrcpy(de.name, name, DIRSIZ);
  memmove(buf + *len, &de, sizeof(de));
  *len += sizeof(de);
  return 0;
}

int
vfs_copyout_buf(int user_dst, uint64 dst, uint off, uint n, char *buf, int len)
{
  int r;

  if(off >= len)
    return 0;
  if(off + n > len)
    n = len - off;
  r = either_copyout(user_dst, dst, buf + off, n);
  if(r < 0)
    return -1;
  return n;
}

