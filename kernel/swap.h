#ifndef XV6_SWAP_H
#define XV6_SWAP_H

void swapinit(void);
int  swap_alloc(void);
void swap_ref(int slot);
void swap_free(int slot);
int  swap_write(int slot, char *pa);
int  swap_read(int slot, char *pa);

#endif
