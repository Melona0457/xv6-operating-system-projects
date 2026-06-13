#include "types.h"
#include "defs.h"
#include "mmu.h"        // PGSHIFT, PGSIZE
#include "spinlock.h"
#include "stlb.h"

struct stlb_entry stlb_tab[STLB_SETS];
struct spinlock stlb_lock;
uint stlb_hits = 0, stlb_misses = 0;

/* 기능: 어떤 VA든 페이지 경계에 맞춘 키로 정규화한다.
 * 이유: STLB는 페이지 단위 캐시라서 하위 12비트는 의미가 없다. */
static inline uint va_norm(uint va_or_page) {
  // 동작: 하위 12비트를 0으로 만든다.
  return va_or_page & ~(PGSIZE - 1);
}

/* 기능: (pid, va_page) 조합에 대한 해시 값을 계산한다.
 * 특징: 곱셈-해시와 xor-축약으로 적당히 균등한 분포를 노린다. */
static inline uint stlb_hash(uint pid, uint va_page_aligned) {
  // 동작: 서로 다른 상수로 pid와 va를 섞고 상위/하위를 다시 섞는다.
  uint x = (uint)pid * 2654435761u ^ va_page_aligned * 2246822519u;
  x ^= x >> 16;
  return x;
}

/* 기능: 해시 값을 STLB 버킷 인덱스로 변환한다.
 * 주의: STLB_SETS가 2의 거듭제곱이 아니어도 모듈러로 안전하다. */
static inline uint stlb_idx(int pid, uint va_page_aligned) {
  uint h = stlb_hash((uint)pid, va_page_aligned);
  // 동작: 해시를 STLB_SETS로 나눈 나머지를 인덱스로 사용한다.
  return h % STLB_SETS;
}

/* 기능: STLB 전역 상태를 초기화한다.
 * 결과: 락, 테이블, 카운터를 초기값으로 리셋한다. */
void stlb_init(void) {
  // 동작: 락 초기화, 테이블을 0으로 채움, 히트/미스 카운터 리셋.
  initlock(&stlb_lock, "stlb");
  memset(stlb_tab, 0, sizeof(stlb_tab));
  stlb_hits = stlb_misses = 0;
}

/* 기능: (pid, va_page)에 대한 캐시 조회를 수행한다.
 * 입력: pid, va_page(비정렬 허용)
 * 출력: HIT이면 *pa_page, *flags에 채우고 1 반환. MISS면 0 반환. */
int stlb_lookup(int pid, uint va_page, uint *pa_page, ushort *flags) {
  // 동작1: va를 페이지 경계로 정규화한다.
  uint key = va_norm(va_page);
  // 동작2: 해시 인덱스를 계산한다.
  uint i = stlb_idx(pid, key);

  acquire(&stlb_lock);
  struct stlb_entry *e = &stlb_tab[i];

  // 동작3: 유효 플래그가 켜져 있고 pid/va가 일치하면 적중.
  if (e->valid && e->pid == pid && e->va_page == key) {
    if (pa_page) *pa_page = e->pa_page;
    if (flags)   *flags   = e->flags;
    stlb_hits++;                // 적중 카운트 증가
    release(&stlb_lock);
    return 1;
  }

  // 동작4: 일치하지 않으면 미스 카운트 증가 후 0 반환.
  stlb_misses++;
  release(&stlb_lock);
  return 0;
}

/* 기능: (pid, va_page) -> (pa_page, flags) 매핑을 STLB에 기록한다.
 * 주의: 페이지 경계 주소만 저장한다(정렬 강제). */
void stlb_insert(int pid, uint va_page, uint pa_page, ushort flags) {
  // 동작1: 키와 페이로드 모두 페이지 경계로 정규화.
  uint key = va_norm(va_page);
  uint pap = va_norm(pa_page);

  // 동작2: 해시 인덱스를 구해 해당 슬롯을 갱신한다(직접 매핑).
  uint i = stlb_idx(pid, key);
  acquire(&stlb_lock);
  stlb_tab[i].valid   = 1;
  stlb_tab[i].pid     = pid;
  stlb_tab[i].va_page = key;
  stlb_tab[i].pa_page = pap;
  stlb_tab[i].flags   = flags;
  // 주의: insert는 히트/미스 카운터를 변경하지 않는다.
  release(&stlb_lock);
}

/* 기능: 특정 (pid, va_page) 엔트리를 무효화한다.
 * 효과: 해당 엔트리의 valid를 0으로 만든다. */
void stlb_invalidate(int pid, uint va_page) {
  // 동작: 동일한 인덱스를 찾아 pid/va가 일치하면 valid를 내린다.
  uint key = va_norm(va_page);
  uint i = stlb_idx(pid, key);

  acquire(&stlb_lock);
  struct stlb_entry *e = &stlb_tab[i];
  if (e->valid && e->pid == pid && e->va_page == key)
    e->valid = 0;
  release(&stlb_lock);
}

/* 기능: 특정 pid가 가진 모든 STLB 엔트리를 무효화한다.
 * 사용처: exec, wait, 주소공간 대규모 변경 등. */
void stlb_flush_pid(int pid) {
  // 동작: 전체 테이블을 선형 스캔하며 pid가 일치하는 슬롯을 비운다.
  acquire(&stlb_lock);
  for (int i = 0; i < STLB_SETS; i++) {
    if (stlb_tab[i].valid && stlb_tab[i].pid == pid)
      stlb_tab[i].valid = 0;
  }
  release(&stlb_lock);
}

/* 기능: STLB 히트/미스 통계를 읽는다.
 * 주의: 포인터가 NULL일 수 있으니 각각 조건부로 채운다. */
void stlb_getstat(uint *hits, uint *misses) {
  // 동작: 락 보호 하에 전역 카운터 값을 복사한다.
  acquire(&stlb_lock);
  if (hits)   *hits   = stlb_hits;
  if (misses) *misses = stlb_misses;
  release(&stlb_lock);
}

/* 기능: 특정 물리 페이지(pa_page)를 가리키는 캐시 엔트리를 모두 무효화한다.
 * 사용처: 권한 변경이나 물리 페이지 해제 시 일관성 유지를 위함. */
void stlb_invalidate_pa(uint pa_page) {
  // 동작: pa도 페이지 경계로 맞춘 뒤, 테이블을 순회하며 pa가 일치하면 비운다.
  uint pap = va_norm(pa_page);
  acquire(&stlb_lock);
  for (int i = 0; i < STLB_SETS; i++) {
    if (stlb_tab[i].valid && stlb_tab[i].pa_page == pap)
      stlb_tab[i].valid = 0;
  }
  release(&stlb_lock);
}

/* 기능: STLB 전체를 초기 상태로 비운다.
 * 사용처: 디버깅이나 전역 리셋 시. */
void stlb_invalidate_all(void) {
  // 동작: 테이블 전체를 0으로 덮어쓰며 모든 엔트리를 무효화한다.
  acquire(&stlb_lock);
  memset(stlb_tab, 0, sizeof(stlb_tab));
  release(&stlb_lock);
}

