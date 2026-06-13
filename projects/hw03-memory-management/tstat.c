// tstat.c
// 목적: 소프트 TLB(STLB)의 누적 hits/misses와 간단한 hit rate를 출력한다.
// 사용 시점 예:
//   - vtop, mdiag 등을 수행한 뒤 호출하여 캐시 효과를 확인

#include "types.h"
#include "stat.h"
#include "user.h"

int main(int argc, char **argv) {
  struct tlbstat s;
  if (tlbstat(&s) < 0) {
    printf(1, "tstat: syscall failed\n\n");
    exit();
  }
  uint total = s.hits + s.misses;
  uint rate  = total ? (s.hits * 100) / total : 0;
  printf(1, "stlb: hits=%d misses=%d hitrate=%d%%\n\n",
         (int)s.hits, (int)s.misses, (int)rate);
  exit();
}

