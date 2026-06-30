#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

#define PGSIZE 4096
#define NPAGES 6000

static unsigned char
pattern(int page, int round)
{
  return (unsigned char)((page * 131 + round * 17) & 0xff);
}

int
main(void)
{
  char *base;
  int i, r;

  printf("swaptest: allocating %d pages\n", NPAGES);
  base = sbrk(NPAGES * PGSIZE);
  if(base == (char *)-1){
    printf("swaptest: sbrk failed\n");
    exit(1);
  }

  for(i = 0; i < NPAGES; i++)
    base[i * PGSIZE] = pattern(i, 0);

  for(r = 1; r <= 5; r++){
    for(i = NPAGES - 1; i >= 0; i--){
      unsigned char want = pattern(i, r - 1);
      unsigned char got = base[i * PGSIZE];
      if(got != want){
        printf("swaptest: mismatch page=%d round=%d got=%d want=%d\n",
               i, r, got, want);
        exit(1);
      }
      base[i * PGSIZE] = pattern(i, r);
    }
    printf("swaptest: round %d ok\n", r);
  }

  printf("swaptest: ok\n");
  exit(0);
}
