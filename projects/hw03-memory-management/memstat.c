#include "types.h"
#include "stat.h"
#include "user.h"

int
main(int argc, char **argv)
{
  struct tlbstat s;
  if (tlbstat(&s) < 0) {
    printf(1, "memstat: syscall failed\n");
    exit();
  }
  printf(1, "STLB: hits=%d misses=%d hitrate=%d%%\n",
         s.hits, s.misses, (s.hits + s.misses) ? (s.hits * 100 / (s.hits + s.misses)) : 0);
  exit();
}

