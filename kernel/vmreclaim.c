#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "swap.h"
#include "vmreclaim.h"

#define NPHYSPAGES ((PHYSTOP - KERNBASE) / PGSIZE)

enum {
  CP_FREE = 0,
  CP_ANON = 1,
};

struct corepage {
  int used;
  int kind;
  int pinned;
  struct proc *owner;
  uint64 va;
  int age;
};

static struct {
  struct spinlock lock;
  int inited;
  uint hand;
  struct corepage page[NPHYSPAGES];
} coremap;

static int
pa_valid(char *pa)
{
  uint64 a = (uint64)pa;
  return a >= KERNBASE && a < PHYSTOP && (a % PGSIZE) == 0;
}

static int
pa_index(char *pa)
{
  return ((uint64)pa - KERNBASE) / PGSIZE;
}

static char*
index_pa(int index)
{
  return (char *)(KERNBASE + (uint64)index * PGSIZE);
}

void
vmreclaiminit(void)
{
  initlock(&coremap.lock, "coremap");
  coremap.inited = 1;
  coremap.hand = 0;
  for(int i = 0; i < NPHYSPAGES; i++){
    coremap.page[i].used = 0;
    coremap.page[i].kind = CP_FREE;
    coremap.page[i].pinned = 0;
    coremap.page[i].owner = 0;
    coremap.page[i].va = 0;
    coremap.page[i].age = 0;
  }
}

char*
vm_kalloc_user(void)
{
  char *mem;
  struct proc *p;

  mem = kalloc();
  if(mem)
    return mem;

  p = myproc();
  if(p && vm_reclaim(p, 1) > 0)
    mem = kalloc();

  return mem;
}

void
vm_page_register_anon(struct proc *p, uint64 va, char *pa)
{
  int idx;
  struct corepage *cp;

  if(!coremap.inited || p == 0 || !pa_valid(pa))
    return;

  idx = pa_index(pa);
  va = PGROUNDDOWN(va);

  acquire(&coremap.lock);
  cp = &coremap.page[idx];
  cp->used = 1;
  cp->kind = CP_ANON;
  cp->pinned = 0;
  cp->owner = p;
  cp->va = va;
  cp->age = 0x80;
  release(&coremap.lock);
}

void
vm_page_unregister(char *pa)
{
  int idx;
  struct corepage *cp;

  if(!coremap.inited || !pa_valid(pa))
    return;

  idx = pa_index(pa);

  acquire(&coremap.lock);
  cp = &coremap.page[idx];
  cp->used = 0;
  cp->kind = CP_FREE;
  cp->pinned = 0;
  cp->owner = 0;
  cp->va = 0;
  cp->age = 0;
  release(&coremap.lock);
}

void
vm_register_range(struct proc *p, uint64 start, uint64 end)
{
  pte_t *pte;
  uint64 a;

  if(p == 0 || p->pagetable == 0)
    return;

  start = PGROUNDDOWN(start);
  for(a = start; a < end; a += PGSIZE){
    pte = walk(p->pagetable, a, 0);
    if(pte == 0)
      continue;
    if((*pte & PTE_V) && (*pte & PTE_U))
      vm_page_register_anon(p, a, (char *)PTE2PA(*pte));
  }
}

static void
vm_unpin_page(char *pa)
{
  int idx;

  if(!pa_valid(pa))
    return;

  idx = pa_index(pa);

  acquire(&coremap.lock);
  coremap.page[idx].pinned = 0;
  release(&coremap.lock);
}

static void
vm_age_page(char *pa, int accessed)
{
  int idx;
  struct corepage *cp;

  if(!pa_valid(pa))
    return;

  idx = pa_index(pa);

  acquire(&coremap.lock);
  cp = &coremap.page[idx];
  if(cp->used){
    cp->age >>= 1;
    if(accessed)
      cp->age |= 0x80;
  }
  release(&coremap.lock);
}

static int
vm_swapout_one(struct proc *p, uint64 va, char *pa)
{
  pte_t *pte;
  uint64 flags;
  int slot;

  if(p == 0 || p->pagetable == 0)
    return 0;

  va = PGROUNDDOWN(va);
  pte = walk(p->pagetable, va, 0);
  if(pte == 0 || (*pte & PTE_V) == 0 || ((*pte & PTE_U) == 0)){
    vm_page_unregister(pa);
    return 0;
  }

  if(PTE2PA(*pte) != (uint64)pa){
    vm_page_unregister(pa);
    return 0;
  }

  if(*pte & PTE_A){
    *pte &= ~PTE_A;
    sfence_vma();
    vm_age_page(pa, 1);
    return 0;
  }

  slot = swap_alloc();
  if(slot < 0)
    return 0;

  flags = PTE_FLAGS(*pte) & (PTE_R | PTE_W | PTE_X | PTE_U);

  if(swap_write(slot, pa) < 0){
    swap_free(slot);
    return 0;
  }

  pte = walk(p->pagetable, va, 0);
  if(pte == 0 || (*pte & PTE_V) == 0 || PTE2PA(*pte) != (uint64)pa){
    swap_free(slot);
    return 0;
  }

  *pte = make_swap_pte(slot, flags);
  sfence_vma();

  vm_page_unregister(pa);
  kfree(pa);

  p->vmstat.swapouts++;
  p->vmstat.reclaimed++;
  return 1;
}

static int
vm_try_reclaim_one(struct proc *p)
{
  struct corepage *cp;
  char *pa;
  uint64 va;
  int idx;

  if(!coremap.inited || p == 0)
    return 0;

  for(int scanned = 0; scanned < NPHYSPAGES * 2; scanned++){
    acquire(&coremap.lock);
    idx = coremap.hand;
    coremap.hand = (coremap.hand + 1) % NPHYSPAGES;
    cp = &coremap.page[idx];

    if(cp->used == 0 ||
       cp->kind != CP_ANON ||
       cp->pinned ||
       cp->owner != p){
      release(&coremap.lock);
      continue;
    }

    cp->pinned = 1;
    va = cp->va;
    pa = index_pa(idx);
    release(&coremap.lock);

    p->vmstat.reclaim_scans++;

    if(vm_swapout_one(p, va, pa))
      return 1;

    vm_unpin_page(pa);
  }

  return 0;
}

int
vm_reclaim(struct proc *p, int target_pages)
{
  int done = 0;

  if(!coremap.inited || p == 0)
    return 0;

  while(done < target_pages){
    if(vm_try_reclaim_one(p) == 0)
      break;
    done++;
  }

  return done;
}

int
vm_handle_swap_fault(struct proc *p, uint64 va, int is_store)
{
  pte_t *pte;
  int slot;
  uint64 flags;
  char *mem;

  if(p == 0 || p->pagetable == 0)
    return -1;

  va = PGROUNDDOWN(va);
  if(va >= MAXVA)
    return -1;

  pte = walk(p->pagetable, va, 0);
  if(pte == 0 || !pte_isswap(*pte))
    return -1;

  slot = pte_swap_slot(*pte);
  flags = PTE_FLAGS(*pte) & (PTE_R | PTE_W | PTE_X | PTE_U);

  mem = vm_kalloc_user();
  if(mem == 0)
    return -1;

  if(swap_read(slot, mem) < 0){
    kfree(mem);
    return -1;
  }

  *pte = PA2PTE(mem) | flags | PTE_V | PTE_A;
  if(is_store)
    *pte |= PTE_D;
  sfence_vma();

  swap_free(slot);
  vm_page_register_anon(p, va, mem);

  p->vmstat.swapins++;
  return 0;
}

int
vm_ensure_user_page(pagetable_t pagetable, uint64 va, int is_store)
{
  struct proc *p;
  pte_t *pte;

  va = PGROUNDDOWN(va);
  if(va >= MAXVA)
    return -1;

  pte = walk(pagetable, va, 0);
  if(pte == 0 || !pte_isswap(*pte))
    return 0;

  p = myproc();
  if(p == 0 || p->pagetable != pagetable)
    return -1;

  return vm_handle_swap_fault(p, va, is_store);
}

void
vm_sample_workingset(struct proc *p)
{
  uint64 active = 0;
  uint64 a;
  pte_t *pte;
  int accessed;

  if(p == 0 || p->pagetable == 0)
    return;

  for(a = 0; a < p->sz; a += PGSIZE){
    pte = walk(p->pagetable, a, 0);
    if(pte == 0)
      continue;
    if((*pte & PTE_V) == 0 || (*pte & PTE_U) == 0)
      continue;

    accessed = (*pte & PTE_A) != 0;
    if(accessed){
      active++;
      *pte &= ~PTE_A;
    }
    vm_age_page((char *)PTE2PA(*pte), accessed);
  }

  p->vmstat.working_set_pages = active;
  sfence_vma();
}
