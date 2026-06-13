#include "types.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "mmu.h"
#include "spinlock.h"
#include "proc.h"
#include "ipt.h"

void freerange(void *vstart, void *vend);
extern char end[]; // first address after kernel loaded from ELF file

// 페이지 상태를 추적하기 위한 간단한 배열(디버깅/표시용)
// PF_FREE/PF_ALLOC: 페이지가 현재 free-list에 있는지, 할당된 상태인지 추적.
// pf_owner_pid/va : 이 페이지를 마지막으로 "소유"한 pid/va 기록(옵션적 추적)
enum { PF_FREE=0, PF_ALLOC=1 };
static uchar pf_state[PHYSTOP/PGSIZE];
static uint  pf_owner_pid[PHYSTOP/PGSIZE];
static uint  pf_owner_va[PHYSTOP/PGSIZE];

// PFN 계산 유틸: 물리 주소 -> 페이지 프레임 번호
static inline uint pfn_of_pa(uint pa){ return pa >> PTXSHIFT; }

struct run {
  struct run *next;
};

struct {
  struct spinlock lock;
  int use_lock;
  struct run *freelist;
} kmem;

// free-list 노드 포인터가 합법적인지 가드하는 유틸.
// 목표: 손상된 free-list(잘못된 주소/정렬/범위)를 조기에 검출.
// 반환: 1(나쁨), 0(정상)
static inline int
freelist_ptr_bad(struct run *r) {
  if (r == 0) return 0;
  uint v = (uint)r;
  if (v < KERNBASE) return 1;       // 커널 가상공간 아래이면 비정상
  if (v % PGSIZE)   return 1;       // 페이지 정렬 위반
  uint pa = V2P(r);
  if (pa >= PHYSTOP) return 1;      // 물리 메모리 범위 밖
  return 0;
}

// 전역 물리 프레임 추적 테이블.
// pf_info[i]: i번째 PFN의 실사용 여부/소유 pid/시작 tick 등 메타데이터.
// PFNNUM 은 "총 프레임 개수"로 빌드 환경에서 정의되어 있다고 가정.
// pf_inited: 초기화 여부 플래그.
static struct physframe_info pf_info[PFNNUM];
static int pf_inited = 0;

// ticks(시계 틱) 외부 심볼
extern uint ticks;
extern struct spinlock tickslock;

// 물리 주소 -> PFN 계산(동일 의미의 보조 유틸). C89 호환을 위해 별도 제공.
static inline int
pfn_from_pa(uint pa) {
  return (int)(pa >> PTXSHIFT);
}

// pf_init: 전역 물리 프레임 추적 테이블 초기화
// 목적: 부팅 2단계(kinit2)가 끝난 뒤, 모든 PFN 엔트리를 초기 상태로 맞춤.
// 내부 동작:
//   - pf_info 배열을 0으로 초기화
//   - 각 엔트리에 frame_index 기록
//   - allocated/pid/start_tick 초기값 설정
static void
pf_init(void)
{
  int i;
  memset(pf_info, 0, sizeof(pf_info));
  for (i = 0; i < PFNNUM; i++) {
    pf_info[i].frame_index = i;
    pf_info[i].allocated   = 0;
    pf_info[i].pid         = -1;
    pf_info[i].start_tick  = 0;
  }
  pf_inited = 1;
}

// pf_dump_user: 현재 pf_info 스냅샷을 사용자 버퍼로 복사
// 목적: 유저 레벨 도구(예: memdump)가 커널의 프레임 추적 표를 읽을 수 있도록 함.
// 인자:
//   - uaddr: 사용자 공간 목적지 포인터
//   - max_entries: 사용자 측이 원하는 최대 엔트리 수
// 반환:
//   - 성공 시 실사용 복사 엔트리 수(<= max_entries, <= PFNNUM)
//   - 실패 시 -1
// 내부 동작:
//   1) lock을 잡고 pf_info 일부를 커널의 임시 버퍼로 복사(일관성 확보)
//   2) lock을 풀고 copyout으로 사용자 공간에 전달(락의 보유 시간 단축)
int
pf_dump_user(void *uaddr, int max_entries)
{
  if (max_entries < 0) return -1;

  // 실제로 내보낼 엔트리 수 계산
  // (사용자가 요청한 개수와 시스템 전체 개수 중 작은 값)
  int n = max_entries < PFNNUM ? max_entries : PFNNUM;

  // 커널 측 임시 스냅샷 버퍼
  static struct physframe_info snap[PFNNUM];

  // 1) pf_info를 원자적으로 스냅샷
  if (kmem.use_lock) acquire(&kmem.lock);
  memmove(snap, pf_info, n * sizeof(pf_info[0]));
  if (kmem.use_lock) release(&kmem.lock);

  // 2) 사용자 공간으로 복사
  {
    struct proc *p = myproc();
    int rc = copyout(p->pgdir, (uint)uaddr, snap, n * sizeof(snap[0]));
    return (rc < 0) ? -1 : n;
  }
}

// Initialization happens in two phases.
// 1. main() calls kinit1() while still using entrypgdir to place just
// the pages mapped by entrypgdir on free list.
// 2. main() calls kinit2() with the rest of the physical pages
// after installing a full page table that maps them on all cores.
void
kinit1(void *vstart, void *vend)
{
  initlock(&kmem.lock, "kmem");
  kmem.use_lock = 0;
  freerange(vstart, vend);
}

void
kinit2(void *vstart, void *vend)
{
  freerange(vstart, vend);
  kmem.use_lock = 1;

  // free-list 구성 이후 추적 테이블을 초기화한다.
  // (PFN 메타데이터를 깨끗한 기본 상태로 맞춤)
  pf_init();
}

void
freerange(void *vstart, void *vend)
{
  char *p;
  p = (char*)PGROUNDUP((uint)vstart);
  for(; p + PGSIZE <= (char*)vend; p += PGSIZE)
    kfree(p);
}

//PAGEBREAK: 21
// Free the page of physical memory pointed at by v,
// which normally should have been returned by a
// call to kalloc().  (The exception is when
// initializing the allocator; see kinit above).

// kfree: 물리 페이지를 free-list로 반환
// 내부 동작(요약):
//   1) 인자로 받은 가상주소 v의 합법성 검사(정렬/범위)
//   2) pa로 변환 후 아직 참조 중(예: 다른 VA에서 매핑됨)인지 IPT로 확인
//   3) 페이지 내용에 패턴을 채워 덩글링 참조 조기 검출
//   4) 락을 잡고 free-list에 push, pf_info 메타데이터 정리
void
kfree(char *v)
{
  struct run *r;
  uint pa;

  // 1) 포인터 합법성 체크: 페이지 정렬, 커널 구간, 물리 상한
  if((uint)v % PGSIZE || v < end || V2P(v) >= PHYSTOP)
    panic("kfree");

  pa = V2P(v);

  // 2) 아직 매핑/참조 중이면 free 금지: IPT의 참조 수로 검증
  //    개발 단계에서는 즉시 panic으로 잡아 원인 파악을 쉽게 한다.
  if (pf_inited) {
    int rc = ipt_refcnt_get_pa(pa);
    if (rc > 0) {
      cprintf("[kfree-guard] free of mapped page pa=%x refs=%d\n", pa, rc);
      panic("kfree of mapped page");
    }
  }

  // 3) 덩글링 참조 탐지용 패턴 채우기(읽히면 문제 발견이 쉬워짐)
  memset(v, 1, PGSIZE);

  if(kmem.use_lock)
    acquire(&kmem.lock);

#ifdef KMEM_CHECK
  // free-list 조작 전 무결성 점검(락 보유 상태에서 수행)
  kcheck_freelist_internal(0);
#endif

  // 4) PF 추적 테이블 정리: 이 PFN은 더 이상 할당 상태가 아님
  if (pf_inited) {
    int idx = pfn_from_pa(pa);
    if (0 <= idx && idx < PFNNUM) {
      pf_info[idx].allocated  = 0;
      pf_info[idx].pid        = -1;
      pf_info[idx].start_tick = 0;
    } else {
      cprintf("[pf_info] OOB idx=%d pa=%x\n", idx, pa);
    }
  }

  // 5) free-list에 반환(push)
  r = (struct run*)v;
  r->next = kmem.freelist;
  kmem.freelist = r;

#ifdef KMEM_CHECK
  // free-list 조작 후 무결성 점검
  kcheck_freelist_internal(0);
#endif

  if(kmem.use_lock)
    release(&kmem.lock);
}

// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if the memory cannot be allocated.

// kalloc: free-list에서 4KB 페이지 하나를 pop하여 반환
// 내부 동작(요약):
//   1) 필요 시 락을 잡고 free-list 무결성 점검(옵션)
//   2) 리스트 헤드 pop, 포인터 합법성 가드
//   3) 디버그 패턴으로 페이지 초기화(선택)
//   4) pf_info에 "할당됨" 상태를 기록(매핑 시점의 pid/va는 별도 반영)
char*
kalloc(void)
{
  struct run *r;

  if(kmem.use_lock) acquire(&kmem.lock);

#ifdef KMEM_CHECK
  // 가져오기 전에 전체 free-list를 빠르게 점검
  kcheck_freelist_internal(0);
#endif

  r = kmem.freelist;

  // 헤드 포인터에 대해 빠른 가드(손상 즉시 검출)
  if (freelist_ptr_bad(r)) {
    cprintf("[kalloc] bad freelist head=%p V2P=%x\n", r, r ? (uint)V2P(r) : 0);
    // 필요 시 내부 통계 출력 추가 가능
    kmem.freelist = 0;
    if(kmem.use_lock) release(&kmem.lock);
    panic("freelist corrupt (head)");
  }

  if (r)
    kmem.freelist = r->next;

#ifdef KMEM_CHECK
  // pop 이후에도 무결성 재확인
  kcheck_freelist_internal(0);
#endif

  if(kmem.use_lock) release(&kmem.lock);

  // 디버그 패턴: 새로 할당한 페이지를 특정 값으로 채워 추적 용이
  if (r)
    memset((char*)r, 5, PGSIZE);

  // pf_info 갱신: "할당됨"만 표시 (실제 매핑/소유주는 vm 단계에서 반영)
  if (r && pf_inited) {
    uint pa = V2P((char*)r);
    int idx = pfn_from_pa(pa);
    if (0 <= idx && idx < PFNNUM) {
      pf_info[idx].allocated  = 1;
      pf_info[idx].pid        = -1;  // vm에서 매핑할 때 설정
      pf_info[idx].start_tick = 0;   // vm에서 매핑할 때 설정
    } else {
      cprintf("[pf_info] OOB idx=%d pa=%x\n", idx, pa);
    }
  }

  return (char*)r;
}

// kalloc_mark: 특정 물리 페이지를 "할당됨"으로 표기하고 소유자 정보를 남김
// 목적: vm에서 실제로 매핑이 일어났을 때, 추적 보조 테이블(pf_state/owner*)에 기록.
// 주의: pf_info 메인 테이블은 vm 경로에서 직접 갱신할 수도 있음(설계에 따라 분리).
void
kalloc_mark(uint pa, int pid, uint va) {
  uint pfn = pfn_of_pa(pa);
  if (pf_state[pfn] == PF_ALLOC) panic("double-alloc");
  pf_state[pfn]     = PF_ALLOC;
  pf_owner_pid[pfn] = (uint)pid;
  pf_owner_va[pfn]  = va;
}

// kfree_mark: 특정 물리 페이지를 "free"로 표기하고 소유자 정보를 초기화
// 목적: vm에서 언매핑이 일어났을 때, 보조 테이블 상태를 반영.
void
kfree_mark(uint pa) {
  uint pfn = pfn_of_pa(pa);
  if (pf_state[pfn] == PF_FREE) panic("double-free");
  pf_state[pfn]     = PF_FREE;
  pf_owner_pid[pfn] = 0;
  pf_owner_va[pfn]  = 0;
}

// kcheck_freelist_internal: free-list 무결성을 깊게 검사하는 내부 함수
// 전제: 호출 시 이미 kmem.lock을 보유하고 있어야 한다(락 상태 변경 안 함).
// 검사 항목:
//   - 헤드 유효성, 순환(cycle) 존재 여부(Floyd), 주소/정렬/범위,
//   - 동일 PFN의 중복 등장(이중 free)을 seen[] 배열로 탐지
// verbose=1이면 페이지 개수 요약을 출력.
static void
kcheck_freelist_internal(int verbose)
{
  struct run *head = kmem.freelist;

  // 0) 헤드 빠른 가드
  if (freelist_ptr_bad(head)) {
    cprintf("[kcheck] bad head=%p V2P=%x\n", head, head ? V2P(head) : 0);
    panic("freelist corrupt (head)");
  }

  // 1) 순환 검출(Floyd의 토끼와 거북이)
  {
    struct run *slow = head, *fast = head;
    while (fast && fast->next) {
      slow = slow->next;
      fast = fast->next->next;
      if (slow == fast) {
        cprintf("[kcheck] cycle detected at %p\n", slow);
        panic("freelist cycle");
      }
    }
  }

  // 2) 전체 스캔: 주소/정렬/범위/중복 PFN 체크
  {
    static uchar seen[PFNNUM];
    int count = 0;
    struct run *r;

    memset(seen, 0, sizeof(seen));

    for (r = head; r; r = r->next) {
      uint v = (uint)r;
      if (v < KERNBASE || (v % PGSIZE) != 0) {
        cprintf("[kcheck] bad node vaddr=%x\n", v);
        panic("freelist corrupt (addr)");
      }
      {
        uint pa = V2P(r);
        if (pa >= PHYSTOP) {
          cprintf("[kcheck] bad node pa=%x\n", pa);
          panic("freelist corrupt (pa)");
        }
        {
          int pfn = pa >> PTXSHIFT;
          if (pfn < 0 || pfn >= PFNNUM) {
            cprintf("[kcheck] bad pfn=%d pa=%x\n", pfn, pa);
            panic("freelist corrupt (pfn)");
          }
          if (seen[pfn]) {
            cprintf("[kcheck] duplicate free page pfn=%d pa=%x node=%p\n", pfn, pa, r);
            panic("freelist duplicate");
          }
          seen[pfn] = 1;
        }
      }
      count++;
    }

    if (verbose) cprintf("[kcheck] OK, freelist pages=%d\n", count);
  }
}

// kcheck_freelist: 외부에서 호출 가능한 free-list 검사기
// 락 보유 여부를 확인해 필요 시 락을 잡고 kcheck_freelist_internal을 호출.
// tag가 주어지면 begin/end 로그와 함께 verbose 모드로 검사.
void
kcheck_freelist(const char *tag)
{
  int held = holding(&kmem.lock);
  if (!held && kmem.use_lock) acquire(&kmem.lock);

  if (tag) cprintf("[kcheck] begin (%s)\n", tag);
  kcheck_freelist_internal(/*verbose=*/tag != 0);
  if (tag) cprintf("[kcheck] end   (%s)\n", tag);

  if (!held && kmem.use_lock) release(&kmem.lock);
}

