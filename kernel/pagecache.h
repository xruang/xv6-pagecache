#ifndef XV6_PAGECACHE_H
#define XV6_PAGECACHE_H

struct inode;
struct pcache_page;
struct pcachestat;

void pcacheinit(void);

struct pcache_page* pcache_get(struct inode *ip, uint64 index);
void pcache_unlock(struct pcache_page *pg);
void pcache_put(struct pcache_page *pg);

char* pcache_kva(struct pcache_page *pg);
uint64 pcache_pa(struct pcache_page *pg);

void pcache_mark_dirty(struct pcache_page *pg);
int pcache_writeback(struct pcache_page *pg);
void pcache_flush_background(void);

void pcache_map(struct pcache_page *pg);
int pcache_unmap(struct inode *ip, uint64 index, int dirty, int writeback);

int pcache_read(struct inode *ip, int user_dst, uint64 dst, uint off, uint n);
int pcache_write(struct inode *ip, int user_src, uint64 src, uint off, uint n);

void pcache_stat(struct pcachestat *st);
void pcache_reset(void);
void pcache_invalidate_inode(struct inode *ip);

#endif
