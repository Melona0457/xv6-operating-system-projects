#ifndef _STLB_H_
#define _STLB_H_
#include "types.h"
struct spinlock;

// 파워오브투 제약 없음 (모듈러 사용)
#define STLB_SETS 256

struct stlb_entry {
  uint  valid;
  int   pid;
  uint  va_page;   // 반드시 VA>>PTXSHIFT
  uint  pa_page;   // PA>>PTXSHIFT
  ushort flags;    // PTE 권한 스냅샷
};

extern struct stlb_entry stlb_tab[STLB_SETS];
extern struct spinlock stlb_lock;
extern uint stlb_hits, stlb_misses;

void stlb_init(void);
int  stlb_lookup(int pid, uint va_page, uint *pa_page, ushort *flags);
void stlb_insert(int pid, uint va_page, uint pa_page, ushort flags);
void stlb_invalidate(int pid, uint va_page);
void stlb_flush_pid(int pid);
void stlb_getstat(uint *hits, uint *misses);

// 추가: PA 기준/전체 무효화 (일관성 유지에 필요)
void stlb_invalidate_pa(uint pa_page);
void stlb_invalidate_all(void);

#endif

