#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "file.h"
#include "defs.h"
#include "pagecache.h"
#include "pcachestat.h"

#define NPCACHE 128
#define NPCACHE_BUCKET 17

// One syscall-triggered background pass writes back at most this many pages.
#define PCACHE_FLUSH_BATCH 4

// If dirty pages exceed this threshold, ask the flusher to run.
#define PCACHE_DIRTY_HIGH (NPCACHE / 3)

// Even if dirty pressure is low, occasionally flush a small batch.
#define PCACHE_FLUSH_INTERVAL 32

struct pcache_page {
  struct sleeplock lock;        // protects page contents and valid/dirty transitions

  int used;
  int bno;

  struct inode *ip;
  uint64 index;
  char *mem;

  int valid;
  int dirty;
  int loading;

  int ref;                     // transient kernel refs + mmap refs
  int mapcnt;                  // number of user mappings
  int refbit;                  // CLOCK second-chance bit

  struct pcache_page *next;    // bucket chain or free list
};

struct pcache_bucket {
  struct spinlock lock;
  struct pcache_page *head;
};

static struct {
  struct pcache_bucket bucket[NPCACHE_BUCKET];

  struct spinlock freelock;
  struct pcache_page *free;

  struct spinlock evictlock;
  int clockhand;

  struct spinlock flushlock;
  int flushing;
  int need_flush;
  int dirty_pages;
  int syscall_count;
  int flush_bucket;
  
  struct spinlock statlock;
  struct pcachestat stat;

  struct pcache_page page[NPCACHE];
} pcache;

static int
pcache_hash(struct inode *ip, uint64 index)
{
  uint64 x = (uint64)ip;
  x = (x >> 3) ^ index ^ (index >> 7);
  return x % NPCACHE_BUCKET;
}


static void
pcache_stat_inc(uint64 *x)
{
  acquire(&pcache.statlock);
  (*x)++;
  release(&pcache.statlock);
}

static void
pcache_stat_bucket_lookup(int bno)
{
  if(bno < 0 || bno >= PCACHE_STAT_BUCKETS)
    return;
  acquire(&pcache.statlock);
  pcache.stat.bucket_lookup[bno]++;
  release(&pcache.statlock);
}

static void
pcache_stat_bucket_hit(int bno)
{
  if(bno < 0 || bno >= PCACHE_STAT_BUCKETS)
    return;
  acquire(&pcache.statlock);
  pcache.stat.bucket_hit[bno]++;
  release(&pcache.statlock);
}

static void
pcache_stat_bucket_miss(int bno)
{
  if(bno < 0 || bno >= PCACHE_STAT_BUCKETS)
    return;
  acquire(&pcache.statlock);
  pcache.stat.bucket_miss[bno]++;
  release(&pcache.statlock);
}

static void
pcache_insert_locked(struct pcache_bucket *b, struct pcache_page *pg)
{
  pg->next = b->head;
  b->head = pg;
}

static void
pcache_remove_locked(struct pcache_bucket *b, struct pcache_page *pg)
{
  struct pcache_page **pp = &b->head;

  while(*pp){
    if(*pp == pg){
      *pp = pg->next;
      pg->next = 0;
      return;
    }
    pp = &(*pp)->next;
  }

  panic("pcache_remove");
}

static struct pcache_page*
pcache_lookup_locked(struct pcache_bucket *b, struct inode *ip, uint64 index)
{
  for(struct pcache_page *pg = b->head; pg; pg = pg->next){
    if(pg->used && pg->ip == ip && pg->index == index)
      return pg;
  }
  return 0;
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
pcache_note_clean(void)
{
  acquire(&pcache.flushlock);
  if(pcache.dirty_pages > 0)
    pcache.dirty_pages--;
  release(&pcache.flushlock);
}

static void
pcache_drop_inode_ref(struct inode *ip)
{
  if(ip == 0)
    return;

  begin_op();
  iput(ip);
  end_op();
}

void
pcacheinit(void)
{
  for(int i = 0; i < NPCACHE_BUCKET; i++){
    initlock(&pcache.bucket[i].lock, "pcache_bucket");
    pcache.bucket[i].head = 0;
  }

  initlock(&pcache.freelock, "pcache_free");
  initlock(&pcache.evictlock, "pcache_evict");
  initlock(&pcache.flushlock, "pcache_flush");
  initlock(&pcache.statlock, "pcache_stat");
  memset(&pcache.stat, 0, sizeof(pcache.stat));
 
  pcache.free = 0;
  pcache.clockhand = 0;
  pcache.flushing = 0;
  pcache.need_flush = 0;
  pcache.dirty_pages = 0;
  pcache.syscall_count = 0;
  pcache.flush_bucket = 0;

  for(int i = 0; i < NPCACHE; i++){
    struct pcache_page *pg = &pcache.page[i];
    initsleeplock(&pg->lock, "pcache_page");

    pg->used = 0;
    pg->bno = -1;
    pg->ip = 0;
    pg->index = 0;
    pg->mem = 0;
    pg->valid = 0;
    pg->dirty = 0;
    pg->loading = 0;
    pg->ref = 0;
    pg->mapcnt = 0;
    pg->refbit = 0;

    pg->next = pcache.free;
    pcache.free = pg;
  }
}

static struct pcache_page*
pcache_take_free(void)
{
  struct pcache_page *pg;

  acquire(&pcache.freelock);
  pg = pcache.free;
  if(pg)
    pcache.free = pg->next;
  release(&pcache.freelock);

  if(pg)
    pg->next = 0;
  return pg;
}

static void
pcache_return_free(struct pcache_page *pg)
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

  acquire(&pcache.freelock);
  pg->next = pcache.free;
  pcache.free = pg;
  release(&pcache.freelock);
}

void
pcache_mark_dirty(struct pcache_page *pg)
{
  // Caller normally holds pg->lock.
  if(pg->dirty == 0){
    pg->dirty = 1;
    pcache_note_dirty();
  }
  pcache_stat_inc(&pcache.stat.mark_dirty);
}

int
pcache_writeback(struct pcache_page *pg)
{
  int r = 0;
  int cleaned = 0;

  acquiresleep(&pg->lock);

  if(pg->used && pg->valid && pg->dirty){
    r = filepage_writeback(pg->ip, pg->index, pg->mem);
    if(r >= 0){
      pg->dirty = 0;
      cleaned = 1;
    }
  }

  releasesleep(&pg->lock);

  if(cleaned)
    pcache_note_clean();

  return r;
}

static struct pcache_page*
pcache_reclaim_clock(void)
{
  struct pcache_page *victim = 0;
  struct inode *oldip = 0;

  acquire(&pcache.evictlock);

  for(int scanned = 0; scanned < NPCACHE * 3; scanned++){
    int i = pcache.clockhand;
    pcache.clockhand = (pcache.clockhand + 1) % NPCACHE;
    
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
      // Write dirty victim first, but do not hold bucket lock during I/O.
       pg->ref++;
       release(&b->lock);
       release(&pcache.evictlock);

       pcache_writeback(pg);
       pcache_put(pg);

       acquire(&pcache.evictlock);

      continue;
    }

    pcache_remove_locked(b, pg);
    pcache_stat_inc(&pcache.stat.evict_clean);


    oldip = pg->ip;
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

    release(&b->lock);
    if(oldip)  pcache_drop_inode_ref(oldip);

    victim = pg;
    break;
  }

  release(&pcache.evictlock);

  return victim;
}

static struct pcache_page*
pcache_alloc_slot(void)
{
  struct pcache_page *pg = pcache_take_free();
  if(pg == 0)
    pg = pcache_reclaim_clock();

  if(pg == 0)
    return 0;

  if(pg->mem == 0){
    pg->mem = kalloc();
    if(pg->mem == 0){
      pcache_return_free(pg);
      return 0;
    }
  }

  memset(pg->mem, 0, PGSIZE);
  return pg;
}

// Return with pg->lock held. Caller must call pcache_unlock(pg), then pcache_put(pg).
struct pcache_page*
pcache_get(struct inode *ip, uint64 index)
{
  int bno = pcache_hash(ip, index);
  struct pcache_bucket *b = &pcache.bucket[bno];
  pcache_stat_bucket_lookup(bno);
  struct pcache_page *pg;

retry:
  acquire(&b->lock);
  pg = pcache_lookup_locked(b, ip, index);
  if(pg){
    
    pcache_stat_inc(&pcache.stat.hits);
    pcache_stat_bucket_hit(bno);
    
    pg->ref++;
    pg->refbit = 1;

    while(pg->loading)
      {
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
 
 if(pg == 0)  return 0;

  struct inode *hold = idup(ip);

  acquire(&b->lock);

  // Race check: another CPU may have inserted the page while we allocated.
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
    pg->used = 0;
    pg->valid = 0;
    pg->loading = 0;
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

  struct pcache_bucket *b = &pcache.bucket[bno];
  acquire(&b->lock);
  if(pg->ref <= 0)
    panic("pcache_put");
  pg->ref--;
  release(&b->lock);
}

char*
pcache_kva(struct pcache_page *pg)
{
  return pg->mem;
}

uint64
pcache_pa(struct pcache_page *pg)
{
  return (uint64)pg->mem;
}

void
pcache_map(struct pcache_page *pg)
{
  int bno = pg->bno;
  struct pcache_bucket *b = &pcache.bucket[bno];

  acquire(&b->lock);
  pg->mapcnt++;
  pg->ref++;
  pg->refbit = 1;
  release(&b->lock);
}

void
pcache_invalidate_inode(struct inode *ip)
{
  struct pcache_page *target;
  struct inode *oldip;
  int bno;

  for(;;){
    target = 0;
    oldip = 0;

    for(bno = 0; bno < NPCACHE_BUCKET; bno++){
      struct pcache_bucket *b = &pcache.bucket[bno];

      acquire(&b->lock);
      for(struct pcache_page *pg = b->head; pg; pg = pg->next){
        if(pg->used &&
           pg->ip == ip &&
           !pg->loading &&
           pg->ref == 0 &&
           pg->mapcnt == 0){
          pg->ref++;       // temporary ref
          target = pg;
          break;
        }
      }
      release(&b->lock);

      if(target)
        break;
    }

    if(target == 0)
      return;

    if(target->dirty){
      if(pcache_writeback(target) < 0){
        pcache_put(target);
        return;
      }
    }

    bno = target->bno;
    if(bno < 0 || bno >= NPCACHE_BUCKET){
      pcache_put(target);
      continue;
    }

    struct pcache_bucket *b = &pcache.bucket[bno];

    acquire(&b->lock);
    if(target->used &&
       target->ip == ip &&
       !target->loading &&
       target->ref == 1 &&
       target->mapcnt == 0){
      pcache_remove_locked(b, target);

      oldip = target->ip;

      target->used = 0;
      target->bno = -1;
      target->ip = 0;
      target->index = 0;
      target->valid = 0;
      target->dirty = 0;
      target->loading = 0;
      target->ref = 0;
      target->mapcnt = 0;
      target->refbit = 0;

      release(&b->lock);

      pcache_return_free(target);
      pcache_drop_inode_ref(oldip);
      continue;
    }
    release(&b->lock);

    pcache_put(target);
  }
}

int
pcache_unmap(struct inode *ip, uint64 index, int dirty, int writeback)
{
  int bno = pcache_hash(ip, index);
  struct pcache_bucket *b = &pcache.bucket[bno];
  struct pcache_page *pg;

  acquire(&b->lock);
  pg = pcache_lookup_locked(b, ip, index);
  if(pg){
    pg->ref++;  // temporary ref
    if(pg->mapcnt > 0){
      pg->mapcnt--;
      pg->ref--; // drop mapping ref added by pcache_map()
    }
  }
  release(&b->lock);

  if(pg == 0)
    return 0;

  if(dirty){
    acquiresleep(&pg->lock);
    pcache_mark_dirty(pg);
    releasesleep(&pg->lock);
  }

  if(writeback){
    if(pcache_writeback(pg) < 0){
      pcache_put(pg);
      return -1;
    }
  }

  pcache_put(pg);
  return 0;
}

void
pcache_flush_background(void)
{
  int run = 0;
  int start_bucket;

  acquire(&pcache.flushlock);

  pcache.syscall_count++;

  if(pcache.flushing){
    release(&pcache.flushlock);
    return;
  }

  if(pcache.need_flush ||
     pcache.dirty_pages >= PCACHE_DIRTY_HIGH ||
     (pcache.dirty_pages > 0 &&
      pcache.syscall_count % PCACHE_FLUSH_INTERVAL == 0)){
    pcache.flushing = 1;
    pcache.need_flush = 0;
    run = 1;
    start_bucket = pcache.flush_bucket;
    pcache_stat_inc(&pcache.stat.flush_runs);
  }

  release(&pcache.flushlock);

  if(!run)
    return;

  int done = 0;
  int next_bucket = start_bucket;

  for(int visited = 0; visited < NPCACHE_BUCKET && done < PCACHE_FLUSH_BATCH; visited++){
    int bno = (start_bucket + visited) % NPCACHE_BUCKET;
    struct pcache_bucket *b = &pcache.bucket[bno];
    struct pcache_page *target = 0;

    acquire(&b->lock);
    for(struct pcache_page *pg = b->head; pg; pg = pg->next){
      // Skip mapped pages to avoid racing with user stores through mmap.
      // They are written back on munmap.
      if(pg->used && pg->valid && pg->dirty &&
         !pg->loading && pg->ref == 0 && pg->mapcnt == 0){
        pg->ref++;
        pg->refbit = 1;
        target = pg;
        break;
      }
    }
    release(&b->lock);

    if(target){
      pcache_writeback(target);
      pcache_put(target);
      done++;
    }

    next_bucket = (bno + 1) % NPCACHE_BUCKET;
  }

  acquire(&pcache.flushlock);
  pcache.flush_bucket = next_bucket;
  pcache.flushing = 0;
  if(pcache.dirty_pages >= PCACHE_DIRTY_HIGH)
    pcache.need_flush = 1;
  release(&pcache.flushlock);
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
      return tot > 0 ? tot : -1;

    if(either_copyout(user_dst, dst + tot, pcache_kva(pg) + poff, m) < 0){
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
  if(off > ip->size || off + n < off || off + n > MAXFILE*BSIZE){
    iunlock(ip);
    return -1;
  }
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
      return tot > 0 ? tot : -1;

    if(either_copyin(pcache_kva(pg) + poff, user_src, src + tot, m) < 0){
      pcache_unlock(pg);
      pcache_put(pg);
      return -1;
    }

    pcache_mark_dirty(pg);
    pcache_unlock(pg);

    // File size metadata must still be updated synchronously.
    begin_op();
    ilock(ip);
    if(cur + m > ip->size){
      ip->size = cur + m;
      iupdate(ip);
    }
    iunlock(ip);
    end_op();

    // Do not write back immediately. The background flusher or eviction will
    // write dirty pages later. This is the core write-back behavior.
    pcache_put(pg);
    tot += m;
  }

  acquire(&pcache.flushlock);
  if(pcache.dirty_pages >= PCACHE_DIRTY_HIGH)
    pcache.need_flush = 1;
  release(&pcache.flushlock);

  if(tot == n)
    return n;
  return tot > 0 ? tot : -1;
}

void
pcache_stat(struct pcachestat *st)
{
  acquire(&pcache.statlock);
  *st = pcache.stat;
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
}
