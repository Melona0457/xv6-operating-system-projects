#include "types.h"
#include "defs.h"
#include "param.h"
#include "mmu.h"
#include "spinlock.h"
#include "proc.h"
#include "ipt.h"
#include "memlayout.h"

void stlb_flush_pid(int pid);

/* 해시 버킷 인덱스 계산기: PFN을 받아 IPT_BUCKETS 크기 안의 인덱스로 줄인다. */
static inline uint ipt_idx(uint pfn) { return pfn & (IPT_BUCKETS - 1); }

/* 물리주소에서 PFN 추출: 페이지 크기만큼 우시프트해서 프레임 번호를 얻는다. */
static inline uint ipt_pfn_from_pa(uint pa) {
  return pa >> PTXSHIFT;
}

/* PFN -> 버킷 인덱스: 모듈로로 버킷을 고른다. IPT_BUCKETS가 2의 거듭제곱이면 & 최적화 가능. */
static inline uint ipt_bucket_idx(uint pfn) {
  return pfn % IPT_BUCKETS;
}

struct ipt_entry *ipt_hash[IPT_BUCKETS];
struct spinlock ipt_lock;

#define IPT_POOL_MAX 16384
static struct ipt_entry ipt_pool[IPT_POOL_MAX];
static struct ipt_entry *ipt_free;
static int ipt_inited = 0;

/* 고정 크기 엔트리 풀 초기화: 단순 단일 연결리스트로 프리 리스트를 만든다. */
static void ipt_pool_init(void) {
  ipt_free = 0;
  for (int i = 0; i < IPT_POOL_MAX; i++) {
    ipt_pool[i].next = ipt_free;   // 새 노드를 헤드로 붙인다.
    ipt_free = &ipt_pool[i];
  }
}

/* 엔트리 하나 할당: 프리 리스트 헤드를 pop하고 내용을 0으로 초기화한다. */
static struct ipt_entry* ipt_alloc_ent(void) {
  if (!ipt_free) return 0;
  struct ipt_entry *e = ipt_free;
  ipt_free = ipt_free->next;       // 헤드를 다음으로 이동
  memset(e, 0, sizeof(*e));
  return e;
}

/* 엔트리 하나 반환: 프리 리스트 헤드로 밀어 넣는다. */
static void ipt_free_ent(struct ipt_entry *e) {
  e->next = ipt_free;
  ipt_free = e;
}

/* IPT 전역 초기화: 락, 해시 테이블, 엔트리 풀을 준비한다. */
void ipt_init(void) {
  initlock(&ipt_lock, "ipt");
  memset(ipt_hash, 0, sizeof(ipt_hash));
  ipt_pool_init();
  ipt_inited = 1;
}

/* (pid, va_page) -> pa_page 매핑을 IPT에 삽입한다.
 * 유저 페이지(PTE_U)만 추적하며, 같은 PFN을 쓰는 여러 프로세스가 있으면 체인으로 쌓인다.
 */
void
ipt_insert(int pid, uint va_page, uint pa_page, ushort flags)
{
  if (!ipt_inited) return;
  if (pid <= 0)    return;

  // 유저 영역만 추적: 커널 영역 주소거나 사용자 비트가 없으면 무시
  if (va_page >= KERNBASE) return;
  if ((flags & PTE_U) == 0) return;

  uint pfn = pa_page >> PTXSHIFT;
  uint b = ipt_idx(pfn);

  struct ipt_entry *e = ipt_alloc_ent();
  if (!e) return;

  // 엔트리 채우기
  e->pfn     = pfn;
  e->pid     = pid;
  e->va_page = va_page;
  e->flags   = flags;
  e->refcnt  = 1;

  // 해시 체인 앞쪽에 붙인다.
  acquire(&ipt_lock);
  e->next = ipt_hash[b];
  ipt_hash[b] = e;
  release(&ipt_lock);
}

/* 특정 (pid, va_page, pa_page) 매핑을 제거한다.
 * 같은 버킷의 단일 연결리스트를 따라가며 조건을 만족하는 노드를 끊어낸다.
 */
void ipt_remove(int pid, uint va_page, uint pa_page) {
  if (!ipt_inited) return;
  if (pid <= 0)    return;
  uint pfn = pa_page >> PTXSHIFT;
  uint b = ipt_idx(pfn);

  acquire(&ipt_lock);
  struct ipt_entry **pp = &ipt_hash[b], *cur;
  while ((cur = *pp) != 0) {
    if (cur->pfn == pfn && cur->pid == pid && cur->va_page == va_page) {
      *pp = cur->next;        // 현재 노드를 체인에서 제거
      ipt_free_ent(cur);      // 프리 리스트로 반납
      break;
    }
    pp = &cur->next;          // 다음 노드로 진행
  }
  release(&ipt_lock);
}

/* pa_page를 누가 참조하는지 커널 버퍼에 요약을 채운다.
 * pvref_k 배열 레이아웃(pid, va_page, flags)로 최대 max개를 채우고 총 개수를 반환한다.
 */
struct pvref_k { uint pid; uint va_page; uint flags; };

int ipt_query(uint pa_page, uint max, uint *n, void *kbuf) {
  if (!ipt_inited) return -1;
  uint pfn = pa_page >> PTXSHIFT;
  uint b = ipt_idx(pfn);
  uint cnt = 0;

  acquire(&ipt_lock);
  for (struct ipt_entry *e = ipt_hash[b]; e; e = e->next) {
    if (e->pfn != pfn) continue;
    if (cnt < max) {
      struct pvref_k *out = (struct pvref_k*)kbuf;
      out[cnt].pid     = e->pid;
      out[cnt].va_page = e->va_page;
      out[cnt].flags   = e->flags;
    }
    cnt++;
  }
  release(&ipt_lock);

  if (n) *n = cnt;            // 실제 총 개수
  return (cnt > max) ? max : cnt;  // 버퍼에 채운 개수
}

/* 특정 pid가 가진 모든 IPT 엔트리를 정리한다.
 * 모든 버킷을 순회하며 pid가 일치하는 노드를 제거한다.
 */
void ipt_cleanup_pid(int pid) {
  if (!ipt_inited) return;
  acquire(&ipt_lock);
  for (int b = 0; b < IPT_BUCKETS; b++) {
    struct ipt_entry **pp = &ipt_hash[b], *cur;
    while ((cur = *pp) != 0) {
      if (cur->pid == pid) {
        *pp = cur->next;      // 노드 제거
        ipt_free_ent(cur);
      } else {
        pp = &cur->next;
      }
    }
  }
  release(&ipt_lock);
}

/* 주어진 pgdir을 0..sz-1 사용자 영역에 대해 직접 스캔해 IPT를 재구축한다.
 * 기존 pid의 엔트리와 해당 pid의 STLB를 먼저 비우고, PDE/PTE를 보며 유저 페이지만 삽입한다.
 */
void ipt_build_for_pgdir(int pid, pde_t *pgdir, uint sz) {
  if (!ipt_inited || pid <= 0 || !pgdir) return;

  // 기존 엔트리 및 소프트 TLB를 비운다.
  ipt_cleanup_pid(pid);
  stlb_flush_pid(pid);

  // 0부터 sz 직전까지 페이지 단위로 훑는다.
  uint a = 0;
  uint end = PGROUNDDOWN(sz);

  while (a < end) {
    uint pdi = PDX(a);
    pde_t pde = pgdir[pdi];

    if ((pde & PTE_P) == 0) {
      // 비어있는 PDE는 통째로 건너뛴다.
      a = PGADDR(pdi + 1, 0, 0);
      continue;
    }

    pte_t *pgtab = (pte_t*)P2V(PTE_ADDR(pde));

    // 현재 PDE 영역에서 PTX(a) 위치부터 끝까지 진행한다.
    for (uint t = PTX(a); t < NPTENTRIES && a < end; t++, a += PGSIZE) {
      pte_t pte = pgtab[t];
      if ((pte & PTE_P) && (pte & PTE_U)) {
        uint pa_page = PTE_ADDR(pte);
        ushort flags = (ushort)PTE_FLAGS(pte);
        ipt_insert(pid, PGROUNDDOWN(a), pa_page, flags);
      }
    }
    // 다음 반복에서 a가 PDE 경계를 넘으면 새로운 PDE로 계속 진행한다.
  }
}

/* 주어진 물리주소(pa)가 속한 PFN을 몇 개의 엔트리가 참조하는지 센다.
 * refcnt가 관리되는 경우 refcnt를 사용하고, 아니면 체인 개수를 1씩 더한다.
 */
int ipt_refcnt_get_pa(uint pa)
{
  uint pfn = ipt_pfn_from_pa(pa);
  int sum = 0;

  acquire(&ipt_lock);
  for (struct ipt_entry *e = ipt_hash[ipt_bucket_idx(pfn)]; e; e = e->next) {
    if (e->pfn == pfn) {
      sum += (e->refcnt ? e->refcnt : 1);
    }
  }
  release(&ipt_lock);
  return sum;
}

/* PTE 권한 변경에 맞춰 IPT 엔트리의 flags를 동기화하거나 필요하면 제거한다.
 * PTE_U 또는 PTE_P가 빠지면 더 이상 유저 페이지가 아니므로 엔트리를 제거한다.
 */
void
ipt_update_flags(int pid, uint va_page, ushort flags)
{
  if (!ipt_inited) return;
  if (pid <= 0)    return;

  int keep = ((flags & PTE_U) != 0) && ((flags & PTE_P) != 0);

  acquire(&ipt_lock);
  for (int b = 0; b < IPT_BUCKETS; b++) {
    struct ipt_entry **pp = &ipt_hash[b], *cur;
    while ((cur = *pp) != 0) {
      if (cur->pid == pid && cur->va_page == va_page) {
        if (!keep) {
          *pp = cur->next;     // 제거
          ipt_free_ent(cur);
          continue;            // 동일 (pid,va_page) 중복 대비
        } else {
          cur->flags = flags;  // 유지 시 flags만 갱신
        }
      }
      pp = &cur->next;
    }
  }
  release(&ipt_lock);
}

