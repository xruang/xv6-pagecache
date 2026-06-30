#ifndef XV6_VMRECLAIM_H
#define XV6_VMRECLAIM_H

struct proc;

void  vmreclaiminit(void);
char* vm_kalloc_user(void);

void vm_page_register_anon(struct proc *p, uint64 va, char *pa);
void vm_page_unregister(char *pa);
void vm_register_range(struct proc *p, uint64 start, uint64 end);

int  vm_reclaim(struct proc *p, int target_pages);
int  vm_handle_swap_fault(struct proc *p, uint64 va, int is_store);
int  vm_ensure_user_page(pagetable_t pagetable, uint64 va, int is_store);

void vm_sample_workingset(struct proc *p);

#endif
