#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "fs.h"
#include "sleeplock.h"
#include "buf.h"
#include "defs.h"
#include "swap.h"

#define SWAP_SLOT_BLOCKS (PGSIZE / BSIZE)

struct {
  struct spinlock lock;
  int refcnt[NSWAP];
} swaptab;

static int
swap_slot_valid(int slot)
{
  return slot >= 0 && slot < NSWAP;
}

static uint
swap_blockno(int slot, int block_index)
{
  return SWAPSTART + slot * SWAP_SLOT_BLOCKS + block_index;
}

void
swapinit(void)
{
  initlock(&swaptab.lock, "swap");
  for(int i = 0; i < NSWAP; i++)
    swaptab.refcnt[i] = 0;
}

int
swap_alloc(void)
{
  acquire(&swaptab.lock);
  for(int i = 0; i < NSWAP; i++){
    if(swaptab.refcnt[i] == 0){
      swaptab.refcnt[i] = 1;
      release(&swaptab.lock);
      return i;
    }
  }
  release(&swaptab.lock);
  return -1;
}

void
swap_ref(int slot)
{
  if(!swap_slot_valid(slot))
    panic("swap_ref");

  acquire(&swaptab.lock);
  if(swaptab.refcnt[slot] < 1)
    panic("swap_ref: free slot");
  swaptab.refcnt[slot]++;
  release(&swaptab.lock);
}

void
swap_free(int slot)
{
  if(!swap_slot_valid(slot))
    panic("swap_free");

  acquire(&swaptab.lock);
  if(swaptab.refcnt[slot] < 1)
    panic("swap_free: refcnt");
  swaptab.refcnt[slot]--;
  release(&swaptab.lock);
}

static int
swap_io(int write, int slot, char *pa)
{
  struct buf *bp;

  if(!swap_slot_valid(slot))
    return -1;

  for(int i = 0; i < SWAP_SLOT_BLOCKS; i++){
    bp = bread(ROOTDEV, swap_blockno(slot, i));
    if(write){
      memmove(bp->data, pa + i * BSIZE, BSIZE);
      bwrite(bp);
    } else {
      memmove(pa + i * BSIZE, bp->data, BSIZE);
    }
    brelse(bp);
  }

  return 0;
}

int
swap_write(int slot, char *pa)
{
  return swap_io(1, slot, pa);
}

int
swap_read(int slot, char *pa)
{
  return swap_io(0, slot, pa);
}
