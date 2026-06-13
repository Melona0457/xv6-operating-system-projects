#ifndef _IPT_H_
#define _IPT_H_
#include "types.h"
struct spinlock;

#define IPT_BUCKETS 4096

// 2의 거듭제곱 강제 금지(선택): 컴파일 타임 assert 흉내
//#if (IPT_BUCKETS & (IPT_BUCKETS - 1)) == 0
//#warning "IPT_BUCKETS is power-of-two; modulo still OK but '&' would look tempting. Keep using %."
//#endif

struct ipt_entry {
  uint pfn;            // 물리 프레임 번호
  int  pid;            // 소유 PID
  uint va_page;        // 가상 페이지(하위 12비트 0)
  ushort flags;        // 권한
  ushort refcnt;       // 옵션
  struct ipt_entry *next;
};

extern struct ipt_entry *ipt_hash[IPT_BUCKETS];
extern struct spinlock ipt_lock;

int  ipt_refcnt_get_pa(uint pa);
void ipt_init(void);
void ipt_insert(int pid, uint va_page, uint pa_page, ushort flags);
void ipt_remove(int pid, uint va_page, uint pa_page);
int  ipt_query(uint pa_page, uint max, /*out*/uint *n, /*kernel buf*/void *kbuf);
void ipt_cleanup_pid(int pid);
void ipt_build_for_pgdir(int pid, pde_t *pgdir, uint sz);
void ipt_update_flags(int pid, uint va_page, ushort flags);  // 선언

#endif

