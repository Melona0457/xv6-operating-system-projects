#include "types.h"
#include "x86.h"
#include "defs.h"
#include "date.h"
#include "param.h"
#include "memlayout.h"
#include "mmu.h"
#include "proc.h"
#include "stlb.h"
#include "ipt.h"
#include "vm_pub.h"

// 외부 함수
extern int sw_vtop(pde_t *pgdir, const void *va, uint *pa_out, uint *pte_flags_out);
extern pte_t *walkpgdir_pub(pde_t *pgdir, const void *va);
extern int mappages_pub(pde_t *pgdir, void *va, uint size, uint pa, int perm);
extern int pgprot_set(uint va, uint set_mask, uint clear_mask);
extern int vm_dupmap(pde_t *pgdir, void *src, void *dst, int keep_writable);

// kalloc.c에 구현된 스냅샷 함수
extern int pf_dump_user(void *uaddr, int max_entries);

// 커널 전용 레이아웃(유저와 동일해야 함)
struct pvref_k { uint pid; uint va_page; uint flags; };
struct tlbstat_k { uint hits; uint misses; };
struct memdiag_res_k {
  uint va;

  uint hits_before;
  uint misses_before;

  uint pa1;
  uint fl1;
  int  hit1;

  uint pa2;
  uint fl2;
  int  hit2;

  uint hits_after;
  uint misses_after;

  uint pfind_pa;
  int  pfind_total;
  int  pfind_shown;

  struct pvref_k refs[8];
};

int
sys_fork(void)
{
  return fork();
}

int
sys_exit(void)
{
  exit();
  return 0;
}

int
sys_wait(void)
{
  return wait();
}

int
sys_kill(void)
{
  int pid;

  if(argint(0, &pid) < 0)
    return -1;
  return kill(pid);
}

int
sys_getpid(void)
{
  return myproc()->pid;
}

int
sys_sbrk(void)
{
  int addr;
  int n;

  if(argint(0, &n) < 0)
    return -1;
  addr = myproc()->sz;
  if(growproc(n) < 0)
    return -1;
  return addr;
}

int
sys_sleep(void)
{
  int n;
  uint ticks0;

  if(argint(0, &n) < 0)
    return -1;
  acquire(&tickslock);
  ticks0 = ticks;
  while(ticks - ticks0 < n){
    if(myproc()->killed){
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);
  }
  release(&tickslock);
  return 0;
}

// return how many clock tick interrupts have occurred since start.
int
sys_uptime(void)
{
  uint xticks;

  acquire(&tickslock);
  xticks = ticks;
  release(&tickslock);
  return xticks;
}

int
sys_dump_physmem_info(void)
{
  char *uaddr;
  int max;

  if (argptr(0, &uaddr, 1) < 0)
    return -1;

  if (argint(1, &max) < 0)
    return -1;

  return pf_dump_user((void*)uaddr, max);
}

// vtop: STLB 조회 -> miss 시 소프트 워킹 후 캐시
int
sys_vtop(void)
{
  int va_in;
  uint *u_pa_out, *u_fl_out;

  if (argint(0, &va_in) < 0) return -1;
  if (argptr(1, (char**)&u_pa_out, sizeof(uint)) < 0) return -1;
  if (argptr(2, (char**)&u_fl_out, sizeof(uint)) < 0) return -1;

  struct proc *p = myproc();
  if (!p) return -1;

  uint va = (uint)va_in;
  uint va_page = PGROUNDDOWN(va);
  uint pa, pa_page;
  ushort fl;

  if (stlb_lookup(p->pid, va_page, &pa_page, &fl)) {
    pa = pa_page | (va & 0xFFF);
  } else {
    if (sw_vtop(p->pgdir, (void*)va, &pa, (uint*)&fl) < 0) return -1;
    pa_page = PGROUNDDOWN(pa);
    stlb_insert(p->pid, va_page, pa_page, fl);
  }

  if (copyout(p->pgdir, (uint)u_pa_out, &pa, sizeof(uint)) < 0) return -1;
  uint fl32 = fl;
  if (copyout(p->pgdir, (uint)u_fl_out, &fl32, sizeof(uint)) < 0) return -1;
  return 0;
}

int
sys_tlbstat(void)
{
  if (!myproc()) return -1;

  struct tlbstat_k s;
  stlb_getstat(&s.hits, &s.misses);

  char *uout;
  if (argptr(0, &uout, sizeof(struct tlbstat_k)) < 0)
    return -1;

  if (copyout(myproc()->pgdir, (uint)uout, &s, sizeof(s)) < 0)
    return -1;

  return 0;
}

int
sys_phys2virt(void)
{
  uint pa_page;
  char *u_out;
  int max;
  if (argint(0, (int*)&pa_page) < 0) return -1;
  if (argptr(1, &u_out, sizeof(struct pvref_k)) < 0) return -1;
  if (argint(2, &max) < 0) return -1;
  if (max <= 0) return -1;

  if (max > 256) max = 256;
  struct pvref_k kbuf[256];
  uint n = 0;
  int wrote = ipt_query(pa_page, (uint)max, &n, (void*)kbuf);
  if (wrote < 0) return -1;

  uint to_copy = wrote * sizeof(struct pvref_k);
  if (copyout(myproc()->pgdir, (uint)u_out, kbuf, to_copy) < 0) return -1;

  return n;
}

// 내부 헬퍼: vtop 1회 수행
static int
k_vtop_once(struct proc *p, uint va, uint *pa_out, uint *fl_out, int *hit_out)
{
  if (!p || !p->pgdir) return -1;

  uint va_page = PGROUNDDOWN(va);
  uint offset  = va & 0xFFF;

  uint pa_page;
  ushort fl;
  int hit = stlb_lookup(p->pid, va_page, &pa_page, &fl);
  if (hit) {
    if (pa_out) *pa_out = (pa_page | offset);
    if (fl_out) *fl_out = (uint)fl;
    if (hit_out) *hit_out = 1;
    return 0;
  }

  uint pa;
  if (sw_vtop(p->pgdir, (void*)va, &pa, (uint*)&fl) < 0)
    return -1;

  stlb_insert(p->pid, va_page, PGROUNDDOWN(pa), fl);

  if (pa_out) *pa_out = pa;
  if (fl_out) *fl_out = (uint)fl;
  if (hit_out) *hit_out = 0;
  return 0;
}

int
sys_memdiag(void)
{
  int mode;
  uint va, pfind_pa;
  char *uout;

  if (argint(0, (int*)&va) < 0) return -1;
  if (argint(1, &mode) < 0) return -1;
  if (argint(2, (int*)&pfind_pa) < 0) return -1;
  if (argptr(3, &uout, sizeof(struct memdiag_res_k)) < 0) return -1;

  struct proc *p = myproc();
  if (!p) return -1;

  struct memdiag_res_k r;
  memset(&r, 0, sizeof(r));
  r.va = va;

  // 일관성 확인용: 요청 시 먼저 flush + rebuild
  if (mode & 2) {
    stlb_flush_pid(p->pid);
    ipt_build_for_pgdir(p->pid, p->pgdir, p->sz);
  }

  stlb_getstat(&r.hits_before, &r.misses_before);

  if (k_vtop_once(p, va, &r.pa1, &r.fl1, &r.hit1) < 0)
    r.hit1 = -1;

  if (mode & 1) {
    if (k_vtop_once(p, va, &r.pa2, &r.fl2, &r.hit2) < 0)
      r.hit2 = -1;
  } else {
    r.hit2 = -1;
  }

  stlb_getstat(&r.hits_after, &r.misses_after);

  if (mode & 4) {
    uint target = pfind_pa ? PGROUNDDOWN(pfind_pa) : PGROUNDDOWN(r.pa1);
    r.pfind_pa = target;

    struct { uint pid, va_page, flags; } kbuf[8];
    uint n_total = 0;
    int wrote = ipt_query(target, 8, &n_total, (void*)kbuf);
    if (wrote < 0) {
      r.pfind_total = -1;
      r.pfind_shown = 0;
    } else {
      r.pfind_total = (int)n_total;
      r.pfind_shown = wrote;
      for (int i = 0; i < wrote; i++) {
        r.refs[i].pid     = kbuf[i].pid;
        r.refs[i].va_page = kbuf[i].va_page;
        r.refs[i].flags   = kbuf[i].flags;
      }
    }
  }

  if (copyout(p->pgdir, (uint)uout, &r, sizeof(struct memdiag_res_k)) < 0)
    return -1;

  return 0;
}

// PTE 권한 토글: W/U만 허용, 충돌 시 clear 우선
int
sys_pgprot_set(void)
{
  uint va, setm, clearm;
  if (argint(0, (int*)&va) < 0) return -1;
  if (argint(1, (int*)&setm) < 0) return -1;
  if (argint(2, (int*)&clearm) < 0) return -1;

  uint allow = PTE_W | PTE_U;
  setm   &= allow;
  clearm &= allow;
  setm   &= ~clearm;

  return pgprot_set(va, setm, clearm);
}

// 동일 물리페이지를 다른 VA로 중복 매핑
int
sys_dupmap(void)
{
  int src_va, dst_va, make_ro;
  if (argint(0, &src_va) < 0) return -1;
  if (argint(1, &dst_va) < 0) return -1;
  if (argint(2, &make_ro) < 0) return -1;

  struct proc *p = myproc();
  int keep_writable = make_ro ? 0 : 1;
  return vm_dupmap(p->pgdir, (void*)src_va, (void*)dst_va, keep_writable);
}

