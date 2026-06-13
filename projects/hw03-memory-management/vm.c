#include "param.h"
#include "types.h"
#include "defs.h"
#include "x86.h"
#include "memlayout.h"
#include "mmu.h"
#include "proc.h"
#include "elf.h"

// IPT/STLB 연동을 위한 헤더
#include "ipt.h"
#include "stlb.h"
#include "vm_pub.h"

extern char data[];  // defined by kernel.ld
pde_t *kpgdir;       // for use in scheduler()

// VM 훅(ipt/stlb)의 초기화가 끝났는지 표시. 1이면 훅을 동작시킴.
int vmhooks_ready = 0;

// 이 파일 안에서 사용하는 정적 함수 원형
static pte_t *walkpgdir(pde_t *pgdir, const void *va, int alloc);
static int mappages(pde_t *pgdir, void *va, uint size, uint pa, int perm);

// clearpteu에서 사용하므로 미리 원형 선언
void pte_update_flags(pde_t *pgdir, uint va, uint set_mask, uint clear_mask);

// 외부에서 PTE 위치를 조회할 수 있도록 하는 얇은 래퍼.
// 목표: 페이지 테이블을 만들지 않고(alloc=0) 기존 PTE 포인터만 얻는다.
// 사용처: 디버깅, 검사 로직 등에서 PTE 주소가 필요할 때.
pte_t* walkpgdir_pub(pde_t *pgdir, const void *va)
{
  // 내부 정적 walkpgdir을 alloc=0 모드로 호출한다.
  // 즉, 해당 PTE가 없는 경우 새로 만들지 않고 NULL을 반환한다.
  return walkpgdir(pgdir, va, 0);
}

// Set up CPU's kernel segment descriptors.
// Run once on entry on each CPU.
void
seginit(void)
{
  struct cpu *c;

  c = &cpus[cpuid()];
  c->gdt[SEG_KCODE] = SEG(STA_X|STA_R, 0, 0xffffffff, 0);
  c->gdt[SEG_KDATA] = SEG(STA_W, 0, 0xffffffff, 0);
  c->gdt[SEG_UCODE] = SEG(STA_X|STA_R, 0, 0xffffffff, DPL_USER);
  c->gdt[SEG_UDATA] = SEG(STA_W, 0, 0xffffffff, DPL_USER);
  lgdt(c->gdt, sizeof(c->gdt));
}

// Return the address of the PTE in page table pgdir
// that corresponds to virtual address va.  If alloc!=0,
// create any required page table pages.
static pte_t *
walkpgdir(pde_t *pgdir, const void *va, int alloc)
{
  pde_t *pde;
  pte_t *pgtab;

  pde = &pgdir[PDX(va)];
  if(*pde & PTE_P){
    pgtab = (pte_t*)P2V(PTE_ADDR(*pde));
  } else {
    if(!alloc || (pgtab = (pte_t*)kalloc()) == 0)
      return 0;
    memset(pgtab, 0, PGSIZE);
    *pde = V2P(pgtab) | PTE_P | PTE_W | PTE_U;
  }
  return &pgtab[PTX(va)];
}

// Create PTEs for virtual addresses starting at va that refer to
// physical addresses starting at pa. va and size might not
// be page-aligned.
static int
mappages(pde_t *pgdir, void *va, uint size, uint pa, int perm)
{
  char *a, *last;
  pte_t *pte;

  a = (char*)PGROUNDDOWN((uint)va);
  last = (char*)PGROUNDDOWN(((uint)va) + size - 1);
  for(;;){
    if((pte = walkpgdir(pgdir, a, 1)) == 0)
      return -1;
    if(*pte & PTE_P)
      panic("remap");
    *pte = pa | perm | PTE_P;
    if(a == last)
      break;
    a += PGSIZE;
    pa += PGSIZE;
  }
  return 0;
}

// There is one page table per process, plus one that's used when
// a CPU is not running any process (kpgdir). The kernel uses the
// current process's page table during system calls and interrupts;
// page protection bits prevent user code from using the kernel's
// mappings.
//
// setupkvm() and exec() set up every page table like this:
//
//   0..KERNBASE: user memory (text+data+stack+heap), mapped to
//                phys memory allocated by the kernel
//   KERNBASE..KERNBASE+EXTMEM: mapped to 0..EXTMEM (for I/O space)
//   KERNBASE+EXTMEM..data: mapped to EXTMEM..V2P(data)
//                for the kernel's instructions and r/o data
//   data..KERNBASE+PHYSTOP: mapped to V2P(data)..PHYSTOP,
//                                  rw data + free physical memory
//   0xfe000000..0: mapped direct (devices such as ioapic)
//
// The kernel allocates physical memory for its heap and for user memory
// between V2P(end) and the end of physical memory (PHYSTOP)
// (directly addressable from end..P2V(PHYSTOP)).

// This table defines the kernel's mappings, which are present in
// every process's page table.
static struct kmap {
  void *virt;
  uint phys_start;
  uint phys_end;
  int perm;
} kmap[] = {
 { (void*)KERNBASE, 0,             EXTMEM,    PTE_W}, // I/O space
 { (void*)KERNLINK, V2P(KERNLINK), V2P(data), 0},     // kern text+rodata
 { (void*)data,     V2P(data),     PHYSTOP,   PTE_W}, // kern data+memory
 { (void*)DEVSPACE, DEVSPACE,      0,         PTE_W}, // more devices
};

// Set up kernel part of a page table.
pde_t*
setupkvm(void)
{
  pde_t *pgdir;
  struct kmap *k;

  if((pgdir = (pde_t*)kalloc()) == 0)
    return 0;
  memset(pgdir, 0, PGSIZE);
  if (P2V(PHYSTOP) > (void*)DEVSPACE)
    panic("PHYSTOP too high");
  for(k = kmap; k < &kmap[NELEM(kmap)]; k++)
    if(mappages(pgdir, k->virt, k->phys_end - k->phys_start,
                (uint)k->phys_start, k->perm) < 0) {
      freevm(pgdir);
      return 0;
    }
  return pgdir;
}

// Allocate one page table for the machine for the kernel address
// space for scheduler processes.
void
kvmalloc(void)
{
  kpgdir = setupkvm();
  switchkvm();
}

// Switch h/w page table register to the kernel-only page table,
// for when no process is running.
void
switchkvm(void)
{
  lcr3(V2P(kpgdir));   // switch to the kernel page table
}

// Switch TSS and h/w page table to correspond to process p.
void
switchuvm(struct proc *p)
{
  if(p == 0)
    panic("switchuvm: no process");
  if(p->kstack == 0)
    panic("switchuvm: no kstack");
  if(p->pgdir == 0)
    panic("switchuvm: no pgdir");

  pushcli();
  mycpu()->gdt[SEG_TSS] = SEG16(STS_T32A, &mycpu()->ts,
                                sizeof(mycpu()->ts)-1, 0);
  mycpu()->gdt[SEG_TSS].s = 0;
  mycpu()->ts.ss0 = SEG_KDATA << 3;
  mycpu()->ts.esp0 = (uint)p->kstack + KSTACKSIZE;
  mycpu()->ts.iomb = (ushort) 0xFFFF;
  ltr(SEG_TSS << 3);
  lcr3(V2P(p->pgdir));
  popcli();
}

// Load the initcode into address 0 of pgdir.
// sz must be less than a page.
void
inituvm(pde_t *pgdir, char *init, uint sz)
{
  char *mem;

  if(sz >= PGSIZE)
    panic("inituvm: more than a page");
  mem = kalloc();
  memset(mem, 0, PGSIZE);
  mappages(pgdir, 0, PGSIZE, V2P(mem), PTE_W|PTE_U);
  memmove(mem, init, sz);
}

// Load a program segment into pgdir.  addr must be page-aligned
// and the pages from addr to addr+sz must already be mapped.
int
loaduvm(pde_t *pgdir, char *addr, struct inode *ip, uint offset, uint sz)
{
  uint i, pa, n;
  pte_t *pte;

  if((uint) addr % PGSIZE != 0)
    panic("loaduvm: addr must be page aligned");
  for(i = 0; i < sz; i += PGSIZE){
    if((pte = walkpgdir(pgdir, addr+i, 0)) == 0)
      panic("loaduvm: address should exist");
    pa = PTE_ADDR(*pte);
    if(sz - i < PGSIZE)
      n = sz - i;
    else
      n = PGSIZE;
    if(readi(ip, P2V(pa), offset+i, n) != n)
      return -1;
  }
  return 0;
}

// Allocate page tables and physical memory to grow process from oldsz to
// newsz, which need not be page aligned.  Returns new size or 0 on error.
int
allocuvm(pde_t *pgdir, uint oldsz, uint newsz)
{
  char *mem;
  uint a;

  if(newsz >= KERNBASE)
    return 0;
  if(newsz < oldsz)
    return oldsz;

  a = PGROUNDUP(oldsz);
  for(; a < newsz; a += PGSIZE){
    mem = kalloc();
    if(mem == 0){
      cprintf("allocuvm out of memory\n");
      deallocuvm(pgdir, newsz, oldsz);
      return 0;
    }
    memset(mem, 0, PGSIZE);
    if(mappages(pgdir, (char*)a, PGSIZE, V2P(mem), PTE_W|PTE_U) < 0){
      cprintf("allocuvm out of memory (2)\n");
      deallocuvm(pgdir, newsz, oldsz);
      kfree(mem);
      return 0;
    }

    // 새로 만든 매핑을 IPT/STLB에 반영 (유저 페이지만 추적)
    if (vmhooks_ready) {
      struct proc *cp = myproc();
      if (cp && cp->pid > 0) {
        pte_t *pte = walkpgdir(pgdir, (char*)a, 0);
        if (pte && (*pte & PTE_P)) {
          uint   va_page = PGROUNDDOWN(a);
          uint   pa_page = PTE_ADDR(*pte);
          ushort fl      = *pte & (PTE_P|PTE_W|PTE_U);
          if (fl & PTE_U) {
            ipt_insert(cp->pid, va_page, pa_page, fl);
            stlb_invalidate(cp->pid, va_page);
          }
        }
      }
    }
  }
  return newsz;
}

// Deallocate user pages to bring the process size from oldsz to
// newsz.  oldsz and newsz need not be page-aligned, nor does newsz
// need to be less than oldsz.  oldsz can be larger than the actual
// process size.  Returns the new process size.
int
deallocuvm(pde_t *pgdir, uint oldsz, uint newsz)
{
  pte_t *pte;
  uint a, pa;

  if (newsz >= oldsz)
    return oldsz;

  a = PGROUNDUP(newsz);
  for (; a < oldsz; a += PGSIZE) {
    pte = walkpgdir(pgdir, (char*)a, 0);
    if (!pte) {
      a = PGADDR(PDX(a) + 1, 0, 0) - PGSIZE;
      continue;
    }
    if ((*pte & PTE_P) == 0)
      continue;

    pa = PTE_ADDR(*pte);
    if (pa == 0)
      panic("kfree");

    // 마지막 참조 여부 결정. 기본은 free한다.
    int do_free = 1;

#ifdef SAFE_SELF_SCAN
    // 같은 pgdir 안에서 동일 PA를 참조하는 다른 VA가 있으면 free하지 않는다.
    {
      uint s; int still_mapped = 0;
      for (s = a + PGSIZE; s < oldsz; s += PGSIZE) {
        pte_t *pp = walkpgdir(pgdir, (char*)s, 0);
        if (pp && (*pp & PTE_P) && PTE_ADDR(*pp) == pa) { still_mapped = 1; break; }
      }
      if (!still_mapped) {
        for (s = PGROUNDUP(newsz); s < a; s += PGSIZE) {
          pte_t *pp = walkpgdir(pgdir, (char*)s, 0);
          if (pp && (*pp & PTE_P) && PTE_ADDR(*pp) == pa) { still_mapped = 1; break; }
        }
      }
      if (still_mapped) do_free = 0;
    }
#endif

    // IPT/STLB 훅: (pid,va) 매핑 제거, 동일 PA의 남은 참조 수 확인
    if (vmhooks_ready) {
      struct proc *cp = myproc();
      uint va_page = PGROUNDDOWN(a);
      if (cp && cp->pid > 0) {
        ipt_remove(cp->pid, va_page, pa);
        stlb_invalidate(cp->pid, va_page);
      }
      // 남은 참조가 0이면 실제 물리 페이지 free 가능
      if (ipt_refcnt_get_pa(pa) == 0)
        do_free = 1;
      else
        do_free = 0;
    }

    // 언매핑을 먼저 하고, 현재 주소공간이면 CR3 재기입으로 HW TLB flush
    *pte = 0;
    {
      struct proc *cp2 = myproc();
      if (cp2 && cp2->pgdir == pgdir)
        lcr3(V2P(pgdir));
    }

    if (do_free)
      kfree((char*)P2V(pa));
  }

  return newsz;
}

// Free a page table and all the physical memory pages
// in the user part.
void
freevm(pde_t *pgdir)
{
  uint i;

  if(pgdir == 0)
    panic("freevm: no pgdir");
  deallocuvm(pgdir, KERNBASE, 0);
  for(i = 0; i < NPDENTRIES; i++){
    if(pgdir[i] & PTE_P){
      char * v = P2V(PTE_ADDR(pgdir[i]));
      kfree(v);
    }
  }
  kfree((char*)pgdir);
}

// 사용자 스택 아래 보호 페이지를 만들기 위해 PTE_U 비트를 지운다.
// 기존에는 직접 비트를 지웠지만, 이제는 공용 유틸로 갱신하여
// STLB/CR3 flush, IPT 동기화까지 일관되게 처리한다.
void
clearpteu(pde_t *pgdir, char *uva)
{
  pte_update_flags(pgdir, (uint)uva, 0, PTE_U);
}

// Given a parent process's page table, create a copy
// of it for a child.
pde_t*
copyuvm(pde_t *pgdir, uint sz)
{
  pde_t *d;
  pte_t *pte;
  uint pa, i, flags;
  char *mem;

  if((d = setupkvm()) == 0)
    return 0;
  for(i = 0; i < sz; i += PGSIZE){
    if((pte = walkpgdir(pgdir, (void *) i, 0)) == 0)
      panic("copyuvm: pte should exist");
    if(!(*pte & PTE_P))
      panic("copyuvm: page not present");
    pa = PTE_ADDR(*pte);
    flags = PTE_FLAGS(*pte);
    if((mem = kalloc()) == 0)
      goto bad;
    memmove(mem, (char*)P2V(pa), PGSIZE);
    if(mappages(d, (void*)i, PGSIZE, V2P(mem), flags) < 0) {
      kfree(mem);
      goto bad;
    }
  }
  return d;

bad:
  freevm(d);
  return 0;
}

//PAGEBREAK!
// Map user virtual address to kernel address.
char*
uva2ka(pde_t *pgdir, char *uva)
{
  pte_t *pte;

  pte = walkpgdir(pgdir, uva, 0);
  if((*pte & PTE_P) == 0)
    return 0;
  if((*pte & PTE_U) == 0)
    return 0;

  // 물리 주소가 PHYSTOP 범위를 벗어나는 비정상 상황 방어
  uint pa = PTE_ADDR(*pte);
  if (pa >= PHYSTOP)
    return 0;

  return (char*)P2V(pa);
}

// Copy len bytes from p to user address va in page table pgdir.
// Most useful when pgdir is not the current page table.
// uva2ka ensures this only works for PTE_U pages.
int
copyout(pde_t *pgdir, uint va, void *p, uint len)
{
  char *buf, *pa0;
  uint n, va0;

  buf = (char*)p;
  while(len > 0){
    va0 = (uint)PGROUNDDOWN(va);
    pa0 = uva2ka(pgdir, (char*)va0);
    if(pa0 == 0)
      return -1;
    n = PGSIZE - (va - va0);
    if(n > len)
      n = len;
    memmove(pa0 + (va - va0), buf, n);
    len -= n;
    buf += n;
    va = va0 + PGSIZE;
  }
  return 0;
}

// 순수 소프트웨어 방식의 VA->PA 변환기.
// 목표: 하드웨어 TLB나 소프트 TLB(STLB)를 건드리지 않고,
//       현재 pgdir에 대한 va의 물리 주소와 PTE 플래그를 계산한다.
// 사용처: 도구성 시스템콜, 디버그 출력 등 부작용 없는 주소 변환.
// 반환: 0이면 성공, pa_out/pte_flags_out에 값을 채운다.
int
sw_vtop(pde_t *pgdir, const void *va, uint *pa_out, uint *pte_flags_out)
{
  if (!pgdir) return -1;

  uint a = (uint)va;

  // PDE가 유효한지 확인
  pde_t pde = pgdir[PDX(a)];
  if ((pde & PTE_P) == 0)
    return -1;

  // PTE가 유효한지 확인
  pte_t *pgtab = (pte_t*)P2V(PTE_ADDR(pde));
  pte_t pte = pgtab[PTX(a)];
  if ((pte & PTE_P) == 0)
    return -1;

  // 페이지 프레임과 오프셋을 합쳐 실제 물리 주소를 얻는다.
  uint pa_page   = PTE_ADDR(pte);
  uint pa        = pa_page | (a & (PGSIZE - 1));
  uint pte_flags = (uint)(pte & 0x1FF); // 하위 비트들(P/U/W 등)

  if (pa_out)        *pa_out        = pa;
  if (pte_flags_out) *pte_flags_out = pte_flags;

  // STLB나 하드웨어 TLB는 건드리지 않는다(부작용 없음).
  return 0;
}

// mappages를 외부에서 재사용하기 위한 얇은 래퍼.
// 목표: 테스트 코드나 도구 코드에서 내부 static이 아닌 심볼로 호출.
// 주의: 실제 동작은 mappages와 동일.
int
mappages_pub(pde_t *pgdir, void *va, uint size, uint pa, int perm)
{
  return mappages(pgdir, va, size, pa, perm);
}

// 디버그 로그를 보고 싶으면 1로 설정
#ifndef PGPROT_DBG
#define PGPROT_DBG 0
#endif

// PTE 플래그를 일관성 있게 갱신하는 유틸.
// 목표: 단순 비트 수정뿐 아니라 STLB 무효화, IPT 갱신, 필요시 CR3 flush까지
//       한 군데에서 처리해 동기화 문제를 예방한다.
// 동작:
//  1) va의 PTE를 찾고, set_mask를 OR, clear_mask를 AND NOT으로 적용
//  2) 값이 바뀌었으면 STLB 무효화, IPT 플래그 갱신
//  3) 현재 프로세스의 pgdir이면 CR3 재기입으로 HW TLB flush
void
pte_update_flags(pde_t *pgdir, uint va, uint set_mask, uint clear_mask)
{
  pte_t *pte = walkpgdir(pgdir, (char*)va, 0);
  if (!pte || !(*pte & PTE_P)) return;

#if PGPROT_DBG
  cprintf("[pgprot] va=%x old=%x set=%x clr=%x\n", va, *pte, set_mask, clear_mask);
#endif

  uint oldv = *pte;
  uint newv = (oldv | set_mask) & ~clear_mask;
  if (oldv == newv) return;

  *pte = newv;

  if (vmhooks_ready) {
    struct proc *p = myproc();
    uint va_page = PGROUNDDOWN(va);
    if (p) stlb_invalidate(p->pid, va_page);                  // 소프트 TLB 무효화
    ipt_update_flags(p ? p->pid : 0, va_page, (ushort)(newv & 0x1FF)); // IPT 플래그 갱신
    if (p && p->pgdir == pgdir) lcr3(V2P(pgdir));             // HW TLB flush
  }
}

// 현재 프로세스 주소공간에서 va의 PTE 비트를 일괄 수정하는 편의 함수.
// 목표: 시스템콜 구현이 간단해지도록 래핑.
// 반환: 0 성공, 음수 실패.
int
pgprot_set(uint va, uint set_mask, uint clear_mask)
{
  struct proc *p = myproc();
  if (!p || !p->pgdir) return -1;
  pte_update_flags(p->pgdir, va, set_mask, clear_mask);
  return 0;
}

// 동일 pgdir 내에서 한 물리 페이지를 서로 다른 가상주소(src -> dst)에
// 중복 매핑하는 유틸.
// 목표: 테스트, C기능, 코드 공유 등의 도구적 용도.
// 동작 요약:
//  1) src의 PTE를 읽어 물리 프레임과 권한을 가져온다.
//  2) dst에 매핑이 이미 있으면 실패(보수적 정책).
//  3) 같은 물리 프레임으로 dst를 매핑한다.
//  4) keep_writable==0이면 dst의 쓰기 비트를 제거해 공유-읽기 형태로 만든다.
//  5) 유저 페이지면 IPT/STLB를 갱신하고, 현재 주소공간이면 CR3 flush.
int
vm_dupmap(pde_t *pgdir, void *src, void *dst, int keep_writable)
{
  if (!pgdir) return -1;

  uint sva = PGROUNDDOWN((uint)src);
  uint dva = PGROUNDDOWN((uint)dst);

  // 1) src PTE 확인
  pte_t *spte = walkpgdir(pgdir, (char*)sva, 0);
  if (!spte || (*spte & PTE_P) == 0) return -1;

  uint pa_page = PTE_ADDR(*spte);
  uint flags   = PTE_FLAGS(*spte) & (PTE_U|PTE_W|PTE_P);

  // 2) dst가 이미 매핑돼 있으면 실패
  pte_t *dpte = walkpgdir(pgdir, (char*)dva, 0);
  if (dpte && (*dpte & PTE_P))
    return -1;

  // 3) 동일 물리 프레임으로 dst 매핑 생성
  if (mappages(pgdir, (char*)dva, PGSIZE, pa_page, flags & ~PTE_P) < 0)
    return -1;

  // 4) 필요 시 dst의 쓰기 권한 제거
  if (!keep_writable && (flags & PTE_W)) {
    dpte = walkpgdir(pgdir, (char*)dva, 0);
    if (dpte && (*dpte & PTE_P)) {
      *dpte &= ~PTE_W;
    }
  }

  // 5) 유저 매핑이라면 IPT/STLB 갱신
  if (vmhooks_ready && (flags & PTE_U)) {
    struct proc *p = myproc();
    int pid = p ? p->pid : 0;
    if (pid > 0) {
      ipt_insert(pid, dva, pa_page, PTE_FLAGS(*spte)); // src 기준 플래그 반영
      stlb_invalidate(pid, dva);
    }
  }

  // 6) 현재 주소공간이면 CR3 재기입으로 HW TLB flush
  {
    struct proc *cp = myproc();
    if (cp && cp->pgdir == pgdir)
      lcr3(V2P(pgdir));
  }

  return 0;
}

//PAGEBREAK!
// Blank page.
//PAGEBREAK!
// Blank page.
//PAGEBREAK!
// Blank page.

