#include "types.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "mmu.h"
#include "proc.h"
#include "x86.h"
#include "stlb.h"
#include "ipt.h"

static void startothers(void);
static void mpmain(void)  __attribute__((noreturn));
extern pde_t *kpgdir;
extern char end[];      // first address after kernel loaded from ELF file
extern int vmhooks_ready;

/*
 * main():
 *  - 부트스트랩 프로세서(BSP)가 실행하는 커널 진입점.
 *  - 메모리 할당기 1단계(kinit1)와 커널 페이지테이블(kvmalloc)을 준비한 뒤,
 *    다중 프로세서, 인터럽트, 콘솔, 파일시스템, 디스크 등을 초기화한다.
 *  - 다른 CPU(AP)를 깨워 공통 설정을 마치게 하고(kinit2 이전), 남은 물리 페이지를 free list에 넣는다(kinit2).
 *  - STLB/ IPT 서브시스템을 초기화(stlb_init, ipt_init)하고, 훅 활성 플래그(vmhooks_ready)를 1로 설정.
 *    이 순서는 userinit 이전이어야 하며, 이렇게 해야 이후 생성되는 프로세스들에서 vm 훅이 정상 동작한다.
 */
int
main(void)
{
  // 1) 초기가용 물리 메모리를 allocator에 등록(4MB까지)
  kinit1(end, P2V(4*1024*1024));     // phys page allocator

  // 2) 커널 전용 페이지테이블 준비
  kvmalloc();                        // kernel page table

  // 3) 다중 프로세서 및 인터럽트 관련 초기화
  mpinit();                          // detect other processors
  lapicinit();                       // local apic
  seginit();                         // segment descriptors
  picinit();                         // disable legacy pic
  ioapicinit();                      // io apic

  // 4) 콘솔/직렬포트/프로세스테이블/트랩/버퍼캐시/파일테이블/디스크 초기화
  consoleinit();
  uartinit();
  pinit();                           // process table
  tvinit();                          // trap vectors
  binit();                           // buffer cache
  fileinit();                        // file table
  ideinit();                         // disk

  // 5) 다른 CPU(AP)들을 깨워 공통 설정 루틴을 돌게 함
  startothers();

  // 6) 남은 물리 메모리를 allocator에 등록 (must come after startothers)
  kinit2(P2V(4*1024*1024), P2V(PHYSTOP));

  // 7) 서브시스템 초기화: STLB와 IPT를 먼저 초기화한 뒤 훅 활성화
  //    - stlb_init: 소프트웨어 TLB 캐시 구조 초기화
  //    - ipt_init:  전역 물리 프레임 추적 테이블 초기화
  //    - vmhooks_ready=1: vm.c 내의 ipt/stlb 연동 훅 사용 시작
  stlb_init();
  ipt_init();
  vmhooks_ready = 1;

  // 8) 최초 사용자 프로세스 생성 및 스케줄링 루프 진입
  userinit();
  mpmain();                          // finish this processor's setup (no return)
}

/*
 * mpenter():
 *  - AP들이 entryother.S에서 여기로 점프해 들어온다.
 *  - 커널 페이지테이블로 전환하고, 세그먼트/로컬 APIC을 초기화한 뒤
 *    mpmain으로 넘어가 공통 마무리를 수행한다.
 */
static void
mpenter(void)
{
  switchkvm();
  seginit();
  lapicinit();
  mpmain();
}

/*
 * mpmain():
 *  - 각 CPU가 공통으로 실행하는 마무리 단계.
 *  - IDT를 로드하고, 자신이 올라왔음을 표시한 뒤 스케줄러로 진입한다.
 *  - 스케줄러는 반환하지 않는다.
 */
static void
mpmain(void)
{
  cprintf("cpu%d: starting %d\n", cpuid(), cpuid());
  idtinit();                         // load idt register
  xchg(&(mycpu()->started), 1);      // tell startothers() we're up
  scheduler();                       // start running processes
}

pde_t entrypgdir[];  // For entry.S

/*
 * startothers():
 *  - 부트스트랩 CPU가 아닌 나머지 AP들을 기동한다.
 *  - 0x7000에 entryother.S의 코드를 복사하고, AP별 스택/진입점/pgdir를 셋업한 뒤
 *    LAPIC을 통해 AP를 시작시킨다. 각 AP는 mpenter -> mpmain 순으로 들어온다.
 */
static void
startothers(void)
{
  extern uchar _binary_entryother_start[], _binary_entryother_size[];
  uchar *code;
  struct cpu *c;
  char *stack;

  // entryother.S 코드를 0x7000에 복사
  code = P2V(0x7000);
  memmove(code, _binary_entryother_start, (uint)_binary_entryother_size);

  // 각 AP에 대해 스택, 진입점, 임시 pgdir을 설정한 뒤 기동
  for(c = cpus; c < cpus+ncpu; c++){
    if(c == mycpu())                 // BSP는 이미 실행 중
      continue;

    stack = kalloc();
    *(void**)(code-4) = stack + KSTACKSIZE;     // AP가 사용할 커널 스택
    *(void(**)(void))(code-8) = mpenter;        // C 진입점
    *(int**)(code-12) = (void *) V2P(entrypgdir); // 임시 부트용 pgdir

    lapicstartap(c->apicid, V2P(code));

    // AP가 mpmain까지 완료될 때까지 대기
    while(c->started == 0)
      ;
  }
}

// 부트 단계에서 entry.S 와 entryother.S 가 공유하는 부트용 페이지 디렉터리.
// 페이지 디렉터리/테이블은 페이지 경계에 맞춰야 하므로 aligned 처리.
__attribute__((__aligned__(PGSIZE)))
pde_t entrypgdir[NPDENTRIES] = {
  // Map VA [0, 4MB) -> PA [0, 4MB) (4MB superpage)
  [0] = (0) | PTE_P | PTE_W | PTE_PS,
  // Map VA [KERNBASE, KERNBASE+4MB) -> PA [0, 4MB)
  [KERNBASE>>PDXSHIFT] = (0) | PTE_P | PTE_W | PTE_PS,
};

//PAGEBREAK!
// Blank page.
//PAGEBREAK!
// Blank page.
//PAGEBREAK!
// Blank page.

