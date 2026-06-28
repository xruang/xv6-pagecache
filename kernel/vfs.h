#ifndef XV6_VFS_H
#define XV6_VFS_H

struct file;
struct vnode;
struct vfs_mount;
struct vnode;

#define VFS_MAX_MOUNTS 8
#define VFS_PATH_MAX   128
#define VFS_NAME_MAX   DIRSIZ
#define VFS_NOTMOUNTED (-2)

#define VNODE_STATIC   0x0001
#define VNODE_DYNAMIC  0x0002

struct vnode_ops {
  int  (*lookup)(struct vnode *dir, char *name, struct vnode **out);
  int  (*create)(struct vnode *dir, char *name, short type, int mode, struct vnode **out);
  int  (*unlink)(struct vnode *dir, char *name);
  int  (*read)(struct vnode *vn, int user_dst, uint64 dst, uint off, uint n);
  int  (*write)(struct vnode *vn, int user_src, uint64 src, uint off, uint n);
  int  (*truncate)(struct vnode *vn, uint size);
  int  (*stat)(struct vnode *vn, struct stat *st);
  void (*release)(struct vnode *vn);
};

struct vnode {
  struct spinlock lock;
  int ref;
  short type;
  uint ino;
  uint size;
  uint flags;
  char name[VFS_NAME_MAX];
  struct vfs_mount *mnt;
  const struct vnode_ops *ops;
  void *data;
};

struct vfs_mount {
  int used;
  char path[VFS_PATH_MAX];
  int pathlen;
  char name[VFS_NAME_MAX];
  struct vnode *root;
};

void vfsinit(void);
void vfs_node_init(struct vnode *vn, short type, uint ino, const char *name,
                   const struct vnode_ops *ops, void *data, uint flags);
void vfs_ref(struct vnode *vn);
void vfs_put(struct vnode *vn);

int  vfs_mount(char *path, char *name, struct vnode *root);
int  vfs_is_mounted_path(char *path);
int  vfs_open(char *path, int omode, struct file **out);
int  vfs_mkdir(char *path);
int  vfs_unlink(char *path);
int  vfs_stat(char *path, uint64 user_dst);

void vfs_fileclose(struct file *f);
int  vfs_filestat(struct file *f, uint64 user_dst);
int  vfs_fileread(struct file *f, uint64 dst, int n);
int  vfs_filewrite(struct file *f, uint64 src, int n);

int  vfs_dirbuf_add(char *buf, int cap, int *len, uint ino, const char *name);
int  vfs_copyout_buf(int user_dst, uint64 dst, uint off, uint n, char *buf, int len);

void procfsinit(void);
void tmpfsinit(void);

#endif


