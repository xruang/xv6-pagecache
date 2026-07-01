#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "file.h"
#include "pcachestat.h"
#include "proc.h"
#include "defs.h"

#ifndef NPCACHE
#define NPCACHE 64
#endif

#ifndef NPCACHE_BUCKET
#define NPCACHE_BUCKET 17
#endif

#ifndef PCACHE_DIRTY_HIGH
#define PCACHE_DIRTY_HIGH ((NPCACHE * 3) / 4)
#endif

#ifndef PCACHE_DIRTY_LOW
#define PCACHE_DIRTY_LOW  (NPCACHE / 4)
#endif

struct pcache_page {
  int used;
  int bno;
  struct inode *ip;
  uint64 index;

  int valid;
  int dirty;
  int loading;
  int ref;
  int mapcnt;
  int refbit;

  char *mem;
  struct sleeplock lock;

  struct pcache_page *hprev;
  struct pcache_page *hnext;
  struct pcache_page *fnext;
};

struct pcache_bucket {
  struct spinlock lock;
  struct pcache_page *head;
};

struct pcache_stats {
  uint64 hits;
  uint64 misses;

  uint64 load_start;
  uint64 load_wait;

  uint64 mark_dirty;
  uint64 writeback_pages;
  uint64 flush_runs;

  uint64 evict_scan;
  uint64 evict_clean;
  uint64 evict_dirty;

  uint64 bucket_lookup[NPCACHE_BUCKET];
  uint64 bucket_hit[NPCACHE_BUCKET];
  uint64 bucket_miss[NPCACHE_BUCKET];
};

static struct {
  struct pcache_page page[NPCACHE];
  struct pcache_bucket bucket[NPCACHE_BUCKET];

  struct spinlock freelock;
  struct pcache_page *free;

  struct spinlock evictlock;
  int clockhand;

  struct spinlock flushlock;
  int dirty_pages;
  int need_flush;

  struct spinlock statlock;
  struct pcache_stats stat;
} pcache;

static uint
pcache_hash(struct inode *ip, uint64 index)
{
  uint64 x = ((uint64)ip >> 3) ^ index ^ ((uint64)ip->inum << 1);
  return x % NPCACHE_BUCKET;
}

static void
pcache_stat_inc(uint64 *p)
{
  acquire(&pcache.statlock);
  (*p)++;
  release(&pcache.statlock);
}

static void
pcache_stat_bucket_lookup(int bno)
{
  if(bno >= 0 && bno < NPCACHE_BUCKET)
    pcache_stat_inc(&pcache.stat.bucket_lookup[bno]);
}

static void
pcache_stat_bucket_hit(int bno)
{
  if(bno >= 0 && bno < NPCACHE_BUCKET)
    pcache_stat_inc(&pcache.stat.bucket_hit[bno]);
}

static void
pcache_stat_bucket_miss(int bno)
{
  if(bno >= 0 && bno < NPCACHE_BUCKET)
    pcache_stat_inc(&pcache.stat.bucket_miss[bno]);
}

static void
pcache_note_dirty(void)
{
  acquire(&pcache.flushlock);
  pcache.dirty_pages++;
  if(pcache.dirty_pages >= PCACHE_DIRTY_HIGH)
    pcache.need_flush = 1;
  release(&pcache.flushlock);
}

static void
pcache_iput_trans(struct inode *ip)
{
  if(ip == 0)
    return;

  begin_op();
  iput(ip);
  end_op();
}

static void
pcache_note_clean(void)
{
  acquire(&pcache.flushlock);
  if(pcache.dirty_pages > 0)
    pcache.dirty_pages--;
  if(pcache.dirty_pages <= PCACHE_DIRTY_LOW)
    pcache.need_flush = 0;
  release(&pcache.flushlock);
}

static struct pcache_page*
pcache_lookup_locked(struct pcache_bucket *b, struct inode *ip, uint64 index)
{
  struct pcache_page *pg;

  for(pg = b->head; pg; pg = pg->hnext)
    if(pg->used && pg->ip == ip && pg->index == index)
      return pg;
  return 0;
}

static void
pcache_insert_locked(struct pcache_bucket *b, struct pcache_page *pg)
{
  pg->hprev = 0;
  pg->hnext = b->head;
  if(b->head)
    b->head->hprev = pg;
  b->head = pg;
}

static void
pcache_remove_locked(struct pcache_bucket *b, struct pcache_page *pg)
{
  if(pg->hprev)
    pg->hprev->hnext = pg->hnext;
  else if(b->head == pg)
    b->head = pg->hnext;
  if(pg->hnext)
    pg->hnext->hprev = pg->hprev;
  pg->hprev = 0;
  pg->hnext = 0;
}

static struct pcache_page*
pcache_take_free(void)
{
  struct pcache_page *pg;

  acquire(&pcache.freelock);
  pg = pcache.free;
  if(pg)
    pcache.free = pg->fnext;
  release(&pcache.freelock);

  if(pg)
    pg->fnext = 0;
  return pg;
}

static void
pcache_return_free(struct pcache_page *pg)
{
  pg->fnext = 0;

  acquire(&pcache.freelock);
  pg->fnext = pcache.free;
  pcache.free = pg;
  release(&pcache.freelock);
}

static void
pcache_clear_page_state(struct pcache_page *pg)
{
  pg->used = 0;
  pg->bno = -1;
  pg->ip = 0;
  pg->index = 0;
  pg->valid = 0;
  pg->dirty = 0;
  pg->loading = 0;
  pg->ref = 0;
  pg->mapcnt = 0;
  pg->refbit = 0;
  pg->hprev = 0;
  pg->hnext = 0;
}


void
pcacheinit(void)
{
  int i;

  for(i = 0; i < NPCACHE_BUCKET; i++)
    initlock(&pcache.bucket[i].lock, "pcache_bucket");

  initlock(&pcache.freelock, "pcache_free");
  initlock(&pcache.evictlock, "pcache_evict");
  initlock(&pcache.flushlock, "pcache_flush");
  initlock(&pcache.statlock, "pcache_stat");

  pcache.free = 0;
  pcache.clockhand = 0;
  pcache.dirty_pages = 0;
  pcache.need_flush = 0;
  memset(&pcache.stat, 0, sizeof(pcache.stat));

  for(i = 0; i < NPCACHE; i++){
    memset(&pcache.page[i], 0, sizeof(pcache.page[i]));
    pcache.page[i].bno = -1;
    pcache.page[i].mem = kalloc();
    if(pcache.page[i].mem == 0)
      panic("pcacheinit: kalloc");
    memset(pcache.page[i].mem, 0, PGSIZE);
    initsleeplock(&pcache.page[i].lock, "pcache_page");
    pcache_return_free(&pcache.page[i]);
  }
}

void
pcache_mark_dirty(struct pcache_page *pg)
{
  if(!holdingsleep(&pg->lock))
    panic("pcache_mark_dirty");

  if(!pg->dirty){
    pg->dirty = 1;
    pcache_note_dirty();
    pcache_stat_inc(&pcache.stat.mark_dirty);
  }
}

int
pcache_writeback(struct pcache_page *pg)
{
  int r = 0;
  int was_dirty = 0;

  acquiresleep(&pg->lock);
  if(pg->used && pg->valid && pg->dirty){
    was_dirty = 1;
    r = filepage_writeback(pg->ip, pg->index, pg->mem);
    if(r >= 0)
      pg->dirty = 0;
  }
  releasesleep(&pg->lock);

  if(was_dirty && r >= 0){
    pcache_note_clean();
    pcache_stat_inc(&pcache.stat.writeback_pages);
  }
  return r;
}

void
pcache_unlock(struct pcache_page *pg)
{
  releasesleep(&pg->lock);
}

void
pcache_put(struct pcache_page *pg)
{
  int bno = pg->bno;

  if(bno < 0 || bno >= NPCACHE_BUCKET)
    return;

  acquire(&pcache.bucket[bno].lock);
  if(pg->ref <= 0)
    panic("pcache_put");
  pg->ref--;
  wakeup(pg);
  release(&pcache.bucket[bno].lock);
}

static struct pcache_page*
pcache_reclaim_clock(void)
{
  for(int scanned = 0; scanned < NPCACHE * 3; scanned++){
    int i;

    acquire(&pcache.evictlock);
    i = pcache.clockhand;
    pcache.clockhand = (pcache.clockhand + 1) % NPCACHE;
    release(&pcache.evictlock);

    pcache_stat_inc(&pcache.stat.evict_scan);

    struct pcache_page *pg = &pcache.page[i];
    if(!pg->used)
      continue;

    int bno = pg->bno;
    if(bno < 0 || bno >= NPCACHE_BUCKET)
      continue;

    struct pcache_bucket *b = &pcache.bucket[bno];
    acquire(&b->lock);

    if(!pg->used || pg->loading || pg->ref != 0 || pg->mapcnt != 0){
      release(&b->lock);
      continue;
    }

    if(pg->refbit){
      pg->refbit = 0;
      release(&b->lock);
      continue;
    }

    if(pg->dirty){
      pcache_stat_inc(&pcache.stat.evict_dirty);
      pg->ref++;
      release(&b->lock);

      pcache_writeback(pg);
      pcache_put(pg);
      continue;
    }

    pcache_remove_locked(b, pg);
    pcache_stat_inc(&pcache.stat.evict_clean);
    struct inode *oldip = pg->ip;
    pcache_clear_page_state(pg);
    release(&b->lock);

    pcache_iput_trans(oldip);
    return pg;
  }

  return 0;
}

static struct pcache_page*
pcache_alloc_slot(void)
{
  struct pcache_page *pg = pcache_take_free();

  if(pg == 0)
    pg = pcache_reclaim_clock();
  if(pg == 0)
    return 0;

 if(pg->mem == 0)
    panic("pcache_alloc_slot: no mem");

  memset(pg->mem, 0, PGSIZE);
  return pg;
}

struct pcache_page*
pcache_get(struct inode *ip, uint64 index)
{
  int bno = pcache_hash(ip, index);
  struct pcache_bucket *b = &pcache.bucket[bno];
  struct pcache_page *pg;

  pcache_stat_bucket_lookup(bno);

retry:
  acquire(&b->lock);
  pg = pcache_lookup_locked(b, ip, index);
  if(pg){
    pcache_stat_inc(&pcache.stat.hits);
    pcache_stat_bucket_hit(bno);

    pg->ref++;
    pg->refbit = 1;

    while(pg->loading){
      pcache_stat_inc(&pcache.stat.load_wait);
      sleep(pg, &b->lock);
    }
    release(&b->lock);

    acquiresleep(&pg->lock);
    if(!pg->valid){
      releasesleep(&pg->lock);
      pcache_put(pg);
      goto retry;
    }
    return pg;
  }
  release(&b->lock);

  pcache_stat_inc(&pcache.stat.misses);
  pcache_stat_bucket_miss(bno);

  pg = pcache_alloc_slot();
  if(pg == 0)
    return 0;

  struct inode *hold = idup(ip);

  acquire(&b->lock);
  struct pcache_page *again = pcache_lookup_locked(b, ip, index);
  if(again){
    again->ref++;
    again->refbit = 1;
    while(again->loading)
      sleep(again, &b->lock);
    release(&b->lock);

    iput(hold);
    pcache_return_free(pg);

    acquiresleep(&again->lock);
    if(!again->valid){
      releasesleep(&again->lock);
      pcache_put(again);
      goto retry;
    }
    return again;
  }

  pg->used = 1;
  pg->bno = bno;
  pg->ip = hold;
  pg->index = index;
  pg->valid = 0;
  pg->dirty = 0;
  pg->loading = 1;
  pg->ref = 1;
  pg->mapcnt = 0;
  pg->refbit = 1;
  pcache_insert_locked(b, pg);
  release(&b->lock);

  acquiresleep(&pg->lock);
  memset(pg->mem, 0, PGSIZE);
  pcache_stat_inc(&pcache.stat.load_start);
  int r = filepage_load(ip, index, pg->mem);

  acquire(&b->lock);
  if(r < 0){
    pcache_remove_locked(b, pg);
    pcache_clear_page_state(pg);
    wakeup(pg);
    release(&b->lock);

    releasesleep(&pg->lock);
    iput(hold);
    pcache_return_free(pg);
    return 0;
  }

  pg->valid = 1;
  pg->loading = 0;
  wakeup(pg);
  release(&b->lock);

  return pg;
}

uint64
pcache_kva(struct pcache_page *pg)
{
  return (uint64)pg->mem;
}

uint64
pcache_pa(struct pcache_page *pg)
{
  return (uint64)pg->mem;
}

int
pcache_read(struct inode *ip, int user_dst, uint64 dst, uint off, uint n)
{
  uint tot = 0;

  ilock(ip);
  if(off > ip->size){
    iunlock(ip);
    return 0;
  }
  if(off + n < off)
    n = ip->size - off;
  if(off + n > ip->size)
    n = ip->size - off;
  iunlock(ip);

  while(tot < n){
    uint64 cur = off + tot;
    uint64 index = cur / PGSIZE;
    uint poff = cur % PGSIZE;
    uint m = PGSIZE - poff;
    if(m > n - tot)
      m = n - tot;

    struct pcache_page *pg = pcache_get(ip, index);
    if(pg == 0)
      return tot ? (int)tot : -1;

    if(either_copyout(user_dst, dst + tot, (char*)pcache_kva(pg) + poff, m) < 0){
      pcache_unlock(pg);
      pcache_put(pg);
      return -1;
    }

    pcache_unlock(pg);
    pcache_put(pg);
    tot += m;
  }

  return tot;
}

int
pcache_write(struct inode *ip, int user_src, uint64 src, uint off, uint n)
{
  uint tot = 0;

  ilock(ip);
  if(off > ip->size || off + n < off || off + n > MAXFILE * BSIZE){
    iunlock(ip);
    return -1;
  }
  iunlock(ip);

  while(tot < n){
    uint64 cur = off + tot;
    uint64 index = cur / PGSIZE;
    uint poff = cur % PGSIZE;
    uint m = PGSIZE - poff;
    struct pcache_page *pg;

    if(m > n - tot)
      m = n - tot;

    if(filepage_alloc_range(ip, cur, m) < 0)
      break;

    pg = pcache_get(ip, index);
    if(pg == 0)
      break;

    if(either_copyin((char*)pcache_kva(pg) + poff, user_src, src + tot, m) < 0){
      pcache_unlock(pg);
      pcache_put(pg);
      return -1;
    }

    if(cur + m > ip->size){
      begin_op();
      ilock(ip);
      if(cur + m > ip->size){
        ip->size = cur + m;
        iupdate(ip);
      }
      iunlock(ip);
      end_op();
    }

    pcache_mark_dirty(pg);
    pcache_unlock(pg);
    pcache_put(pg);

    tot += m;
  }

  if(tot == n)
    return n;
  return tot > 0 ? (int)tot : -1;
}

void
pcache_flush_background(void)
{
  pcache_stat_inc(&pcache.stat.flush_runs);
  for(;;){
    struct pcache_page *pg = 0;

    acquire(&pcache.flushlock);
    int need = pcache.need_flush || pcache.dirty_pages > 0;
    release(&pcache.flushlock);
    if(!need)
      break;

    for(int i = 0; i < NPCACHE && pg == 0; i++){
      struct pcache_page *p = &pcache.page[i];
      int bno = p->bno;
      if(bno < 0 || bno >= NPCACHE_BUCKET)
        continue;

      struct pcache_bucket *b = &pcache.bucket[bno];
      acquire(&b->lock);
      if(p->used && p->valid && p->dirty && !p->loading){
        p->ref++;
        p->refbit = 1;
        pg = p;
      }
      release(&b->lock);
    }

    if(pg == 0)
      break;

    pcache_writeback(pg);
    pcache_put(pg);

    acquire(&pcache.flushlock);
    int done = pcache.dirty_pages <= PCACHE_DIRTY_LOW && !pcache.need_flush;
    release(&pcache.flushlock);
    if(done)
      break;
  }
}

int
pcache_discard_inode(struct inode *ip)
{
  int dropped = 0;

again:
  for(int i = 0; i < NPCACHE; i++){
    struct pcache_page *pg = &pcache.page[i];
    int bno = pg->bno;
    if(bno < 0 || bno >= NPCACHE_BUCKET)
      continue;

    struct pcache_bucket *b = &pcache.bucket[bno];
    acquire(&b->lock);
    if(!(pg->used && pg->ip == ip && !pg->loading &&
         pg->ref == 0 && pg->mapcnt == 0)){
      release(&b->lock);
      continue;
    }

    struct inode *oldip = pg->ip;
    int was_dirty = pg->dirty;

    pcache_remove_locked(b, pg);
    pcache_clear_page_state(pg);
    release(&b->lock);

    if(was_dirty)
      pcache_note_clean();

    if(oldip)
      iput(oldip);

    pcache_return_free(pg);
    dropped++;
    goto again;
  }

  return dropped;
}

int
pcache_map(pagetable_t pagetable, uint64 va, struct inode *ip, uint64 index, int perm)
{
  struct pcache_page *pg = pcache_get(ip, index);
  if(pg == 0)
    return -1;

  int flags = PTE_U | (perm & (PTE_R | PTE_W | PTE_X));
  if(flags == PTE_U)
    flags |= PTE_R;

  if(mappages(pagetable, va, PGSIZE, (uint64)pg->mem, flags) < 0){
    pcache_unlock(pg);
    pcache_put(pg);
    return -1;
  }

  int bno = pg->bno;
  if(bno >= 0 && bno < NPCACHE_BUCKET){
    acquire(&pcache.bucket[bno].lock);
    pg->mapcnt++;
    release(&pcache.bucket[bno].lock);
  }

  pcache_unlock(pg);
  pcache_put(pg);
  return 0;
}

int
pcache_unmap(pagetable_t pagetable, uint64 va)
{
  uint64 pa = walkaddr(pagetable, va);
  if(pa == 0)
    return -1;

  uvmunmap(pagetable, va, 1, 0);

  for(int i = 0; i < NPCACHE; i++){
    struct pcache_page *pg = &pcache.page[i];
    if((uint64)pg->mem == pa){
      int bno = pg->bno;
      if(bno >= 0 && bno < NPCACHE_BUCKET){
        acquire(&pcache.bucket[bno].lock);
        if(pg->mapcnt > 0)
          pg->mapcnt--;
        release(&pcache.bucket[bno].lock);
      }
      return 0;
    }
  }

  return 0;
}

void
pcache_stat(struct pcachestat *st)
{
  if(st == 0)
    return;

  acquire(&pcache.statlock);

  st->hits = pcache.stat.hits;
  st->misses = pcache.stat.misses;

  st->load_start = pcache.stat.load_start;
  st->load_wait = pcache.stat.load_wait;

  st->mark_dirty = pcache.stat.mark_dirty;
  st->writeback_pages = pcache.stat.writeback_pages;
  st->flush_runs = pcache.stat.flush_runs;

  st->evict_scan = pcache.stat.evict_scan;
  st->evict_clean = pcache.stat.evict_clean;
  st->evict_dirty = pcache.stat.evict_dirty;

  for(int i = 0; i < PCACHE_STAT_BUCKETS && i < NPCACHE_BUCKET; i++){
    st->bucket_lookup[i] = pcache.stat.bucket_lookup[i];
    st->bucket_hit[i] = pcache.stat.bucket_hit[i];
    st->bucket_miss[i] = pcache.stat.bucket_miss[i];
  }

  release(&pcache.statlock);

  acquire(&pcache.flushlock);
  st->dirty_pages = pcache.dirty_pages;
  release(&pcache.flushlock);
}

void
pcache_reset(void)
{
  acquire(&pcache.statlock);
  memset(&pcache.stat, 0, sizeof(pcache.stat));
  release(&pcache.statlock);

  acquire(&pcache.flushlock);
  pcache.need_flush = 0;
  release(&pcache.flushlock);
}


int
pcache_flush_inode(struct inode *ip)
{
  int r = 0;

again:
  for(int i = 0; i < NPCACHE; i++){
    struct pcache_page *pg = &pcache.page[i];
    int bno = pg->bno;
    if(bno < 0 || bno >= NPCACHE_BUCKET)
      continue;

    struct pcache_bucket *b = &pcache.bucket[bno];
    acquire(&b->lock);
    if(pg->used && pg->ip == ip && pg->valid && pg->dirty && !pg->loading){
      pg->ref++;
      pg->refbit = 1;
      release(&b->lock);

      if(pcache_writeback(pg) < 0)
        r = -1;
      pcache_put(pg);
      goto again;
    }
    release(&b->lock);
  }

  return r;
}


void
pcache_flush_all(void)
{
again:
  for(int i = 0; i < NPCACHE; i++){
    struct pcache_page *pg = &pcache.page[i];
    int bno = pg->bno;
    if(bno < 0 || bno >= NPCACHE_BUCKET)
      continue;

    struct pcache_bucket *b = &pcache.bucket[bno];
    acquire(&b->lock);
    if(pg->used && pg->valid && pg->dirty && !pg->loading){
      pg->ref++;
      pg->refbit = 1;
      release(&b->lock);

      pcache_writeback(pg);
      pcache_put(pg);
      goto again;
    }
    release(&b->lock);
  }
}
