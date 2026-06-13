#include "types.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "mmu.h"
#include "x86.h"
#include "proc.h"
#include "spinlock.h"
#include "ipt.h"
#include "stlb.h"

// vm.c에서 정의된 훅 활성화 플래그를 참조한다.
extern int vmhooks_ready;

struct {
  struct spinlock lock;
  struct proc proc[NPROC];
} ptable;

static struct proc *initproc;

int nextpid = 1;
extern void forkret(void);
extern void trapret(void);

static void wakeup1(void *chan);

void
pinit(void)
{
  initlock(&ptable.lock, "ptable");
}

// Must be called with interrupts disabled
int
cpuid() {
  return mycpu()-cpus;
}

// Must be called with interrupts disabled to avoid the caller being
// rescheduled between reading lapicid and running through the loop.
struct cpu*
mycpu(void)
{
  int apicid, i;
  
  if(readeflags()&FL_IF)
    panic("mycpu called with interrupts enabled\n");
  
  apicid = lapicid();
  // APIC IDs are not guaranteed to be contiguous. Maybe we should have
  // a reverse map, or reserve a register to store &cpus[i].
  for (i = 0; i < ncpu; ++i) {
    if (cpus[i].apicid == apicid)
      return &cpus[i];
  }
  panic("unknown apicid\n");
}

// Disable interrupts so that we are not rescheduled
// while reading proc from the cpu structure
struct proc*
myproc(void) {
  struct cpu *c;
  struct proc *p;
  pushcli();
  c = mycpu();
  p = c->proc;
  popcli();
  return p;
}

//PAGEBREAK: 32
// Look in the process table for an UNUSED proc.
// If found, change state to EMBRYO and initialize
// state required to run in the kernel.
// Otherwise return 0.
static struct proc*
allocproc(void)
{
  struct proc *p;
  char *sp;

  acquire(&ptable.lock);

  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++)
    if(p->state == UNUSED)
      goto found;

  release(&ptable.lock);
  return 0;

found:
  p->state = EMBRYO;
  p->pid = nextpid++;

  release(&ptable.lock);

  // Allocate kernel stack.
  if((p->kstack = kalloc()) == 0){
    p->state = UNUSED;
    return 0;
  }
  sp = p->kstack + KSTACKSIZE;

  // Leave room for trap frame.
  sp -= sizeof *p->tf;
  p->tf = (struct trapframe*)sp;

  // Set up new context to start executing at forkret,
  // which returns to trapret.
  sp -= 4;
  *(uint*)sp = (uint)trapret;

  sp -= sizeof *p->context;
  p->context = (struct context*)sp;
  memset(p->context, 0, sizeof *p->context);
  p->context->eip = (uint)forkret;

  return p;
}

//PAGEBREAK: 32
// userinit: 첫 번째 사용자 프로세스를 생성하고 실행 가능 상태로 만든다.
// 추가 역할: init 프로세스의 페이지 디렉터리(pgdir)를 스캔하여
// IPT에 반영한다. 이렇게 하면 시작 시점부터 "어떤 VA가 어떤 PA를 쓰는지"
// 전역 추적 테이블에 등록되어 디버깅/통계가 가능해진다.
void
userinit(void)
{
  struct proc *p;
  extern char _binary_initcode_start[], _binary_initcode_size[];

  p = allocproc();
  
  initproc = p;
  if((p->pgdir = setupkvm()) == 0)
    panic("userinit: out of memory?");
  inituvm(p->pgdir, _binary_initcode_start, (int)_binary_initcode_size);
  p->sz = PGSIZE;
  memset(p->tf, 0, sizeof(*p->tf));
  p->tf->cs = (SEG_UCODE << 3) | DPL_USER;
  p->tf->ds = (SEG_UDATA << 3) | DPL_USER;
  p->tf->es = p->tf->ds;
  p->tf->ss = p->tf->ds;
  p->tf->eflags = FL_IF;
  p->tf->esp = PGSIZE;
  p->tf->eip = 0;  // beginning of initcode.S

  safestrcpy(p->name, "initcode", sizeof(p->name));
  p->cwd = namei("/");

  // 다른 코어들에서 이 프로세스를 실행할 수 있게 만든다.
  acquire(&ptable.lock);
  p->state = RUNNABLE;
  release(&ptable.lock);

  // IPT 초기 적재:
  // p->pgdir를 순회하여 유저 페이지 매핑을 IPT에 삽입한다.
  // STLB는 ipt/stlb 내부에서 필요 시 무효화가 처리될 수 있다.
  ipt_build_for_pgdir(p->pid, p->pgdir, p->sz);
}

// growproc: 현재 프로세스의 주소 공간을 n바이트 증가/감소한다.
// 추가 역할: 크기가 변하면 VA→PA 매핑도 변하므로,
// 변경 후 최신 매핑 상태를 IPT에 다시 반영한다.
int
growproc(int n)
{
  uint sz;
  struct proc *curproc = myproc();

  sz = curproc->sz;
  if(n > 0){
    // 확장: 부족한 만큼 물리 페이지를 할당하고 매핑한다.
    if((sz = allocuvm(curproc->pgdir, sz, sz + n)) == 0)
      return -1;
  } else if(n < 0){
    // 축소: 필요 없는 구간을 언매핑한다.
    if((sz = deallocuvm(curproc->pgdir, sz, sz + n)) == 0)
      return -1;
  }
  curproc->sz = sz;

  // 하드웨어 페이지 테이블을 이 프로세스의 pgdir로 전환
  switchuvm(curproc);

  // 변경된 매핑을 IPT에 재구축:
  // pgdir의 유저 영역을 훑어 최신 상태로 갱신한다.
  ipt_build_for_pgdir(curproc->pid, curproc->pgdir, curproc->sz);
  return 0;
}

// fork: 부모의 주소 공간을 복제하여 자식 프로세스를 만든다.
// 추가 역할: 자식의 pgdir에 대한 IPT 엔트리를 구성한다.
// vm 훅이 준비된 경우에만 IPT 구축을 수행한다.
int
fork(void)
{
  int i, pid;
  struct proc *np;
  struct proc *curproc = myproc();

  // 프로세스 구조체 할당
  if((np = allocproc()) == 0){
    return -1;
  }

  // 주소 공간 복제
  if((np->pgdir = copyuvm(curproc->pgdir, curproc->sz)) == 0){
    kfree(np->kstack);
    np->kstack = 0;
    np->state = UNUSED;
    return -1;
  }
  np->sz = curproc->sz;
  np->parent = curproc;
  *np->tf = *curproc->tf;

  // 자식에게는 fork 반환값이 0이 되도록 설정
  np->tf->eax = 0;

  // 열린 파일 테이블 복제
  for(i = 0; i < NOFILE; i++)
    if(curproc->ofile[i])
      np->ofile[i] = filedup(curproc->ofile[i]);
  np->cwd = idup(curproc->cwd);

  safestrcpy(np->name, curproc->name, sizeof(curproc->name));

  // 자식 주소 공간을 IPT에 반영:
  // 자식의 pgdir를 스캔하여 유저 매핑을 IPT에 삽입한다.
  if (vmhooks_ready)
    ipt_build_for_pgdir(np->pid, np->pgdir, np->sz);

  pid = np->pid;

  acquire(&ptable.lock);
  np->state = RUNNABLE;
  release(&ptable.lock);

  return pid;
}

// exit: 현재 프로세스를 종료 상태로 만든다(ZOMBIE).
// 주의: IPT/STLB 정리는 wait 경로에서 자원을 회수할 때 수행한다.
// 이유: 부모가 wait로 회수하기 전까지는 각종 메타데이터 접근 가능성이 있어,
// 여기서 모두 비우면 디버깅이나 후처리에 불편할 수 있다.
void
exit(void)
{
  struct proc *curproc = myproc();
  struct proc *p;
  int fd;

  if(curproc == initproc)
    panic("init exiting");

  // 열린 파일 정리
  for(fd = 0; fd < NOFILE; fd++){
    if(curproc->ofile[fd]){
      fileclose(curproc->ofile[fd]);
      curproc->ofile[fd] = 0;
    }
  }

  begin_op();
  iput(curproc->cwd);
  end_op();
  curproc->cwd = 0;

  // IPT/STLB 정리는 wait에서 처리한다.
  // 필요 시 여기에서 선정리할 수도 있으나, 현재 설계에선 보류.
  // ipt_cleanup_pid(curproc->pid);
  // stlb_flush_pid(curproc->pid);

  acquire(&ptable.lock);

  // 부모가 wait에서 깨어날 수 있게 함
  wakeup1(curproc->parent);

  // 고아 프로세스는 init에 위탁
  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
    if(p->parent == curproc){
      p->parent = initproc;
      if(p->state == ZOMBIE)
        wakeup1(initproc);
    }
  }

  // 스케줄러로 진입(돌아오지 않음)
  curproc->state = ZOMBIE;
  sched();
  panic("zombie exit");
}

// wait: 종료한 자식(ZOMBIE)의 자원을 회수하고 pid를 반환한다.
// 추가 역할: 이 시점에서 자식의 IPT 체인과 STLB 엔트리를 정리한다.
// 순서 요약:
//   1) kstack 해제
//   2) freevm으로 유저 페이지 해제
//   3) ipt_cleanup_pid로 IPT에서 해당 pid의 엔트리 제거
//   4) stlb_flush_pid로 소프트 TLB 정리
//   5) proc 구조체 필드 초기화
int
wait(void)
{
  struct proc *p;
  int havekids, pid;
  struct proc *curproc = myproc();
  
  acquire(&ptable.lock);
  for(;;){
    havekids = 0;
    for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
      if(p->parent != curproc)
        continue;
      havekids = 1;
      if(p->state == ZOMBIE){
        // 종료한 자식 발견
        pid = p->pid;

        // 1) 커널 스택 해제
        kfree(p->kstack);
        p->kstack = 0;

        // 2) 유저 주소 공간 해제
        freevm(p->pgdir);

        // 3) IPT 정리: 이 pid로 등록된 모든 IPT 링크 제거
        ipt_cleanup_pid(p->pid);

        // 4) STLB 정리: 이 pid 관련 소프트 TLB 엔트리 무효화
        stlb_flush_pid(p->pid);

        // 5) 프로세스 구조체 초기화
        p->pid = 0;
        p->parent = 0;
        p->name[0] = 0;
        p->killed = 0;
        p->state = UNUSED;

        release(&ptable.lock);
        return pid;
      }
    }

    // 자식이 없거나, 현재 프로세스가 kill 당했으면 반환
    if(!havekids || curproc->killed){
      release(&ptable.lock);
      return -1;
    }

    // 자식 종료를 기다림
    sleep(curproc, &ptable.lock);  // wait-sleep
  }
}

//PAGEBREAK: 42
// Per-CPU process scheduler.
// Each CPU calls scheduler() after setting itself up.
// Scheduler never returns.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();
  c->proc = 0;
  
  for(;;){
    // 인터럽트 허용
    sti();

    // 실행 가능한 프로세스를 탐색
    acquire(&ptable.lock);
    for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
      if(p->state != RUNNABLE)
        continue;

      // 선택된 프로세스로 전환
      c->proc = p;
      switchuvm(p);
      p->state = RUNNING;

      swtch(&(c->scheduler), p->context);
      switchkvm();

      // 한 라운드 실행 후 복귀
      c->proc = 0;
    }
    release(&ptable.lock);
  }
}

// Enter scheduler.  Must hold only ptable.lock ...
void
sched(void)
{
  int intena;
  struct proc *p = myproc();

  if(!holding(&ptable.lock))
    panic("sched ptable.lock");
  if(mycpu()->ncli != 1)
    panic("sched locks");
  if(p->state == RUNNING)
    panic("sched running");
  if(readeflags()&FL_IF)
    panic("sched interruptible");
  intena = mycpu()->intena;
  swtch(&p->context, mycpu()->scheduler);
  mycpu()->intena = intena;
}

// Give up the CPU for one scheduling round.
void
yield(void)
{
  acquire(&ptable.lock);  // yieldlock
  myproc()->state = RUNNABLE;
  sched();
  release(&ptable.lock);
}

// A fork child's very first scheduling by scheduler() will swtch here.
void
forkret(void)
{
  static int first = 1;
  // Still holding ptable.lock from scheduler.
  release(&ptable.lock);

  if (first) {
    // 프로세스 컨텍스트에서만 가능한 초기화 작업
    first = 0;
    iinit(ROOTDEV);
    initlog(ROOTDEV);
  }

  // Return to "caller", actually trapret (see allocproc).
}

// Atomically release lock and sleep on chan.
// Reacquires lock when awakened.
void
sleep(void *chan, struct spinlock *lk)
{
  struct proc *p = myproc();
  
  if(p == 0)
    panic("sleep");

  if(lk == 0)
    panic("sleep without lk");

  if(lk != &ptable.lock){
    acquire(&ptable.lock);
    release(lk);
  }
  // 수면 진입: 상태와 채널을 기록하고 스케줄러에 양도
  p->chan = chan;
  p->state = SLEEPING;

  sched();

  // 깨어난 뒤 정리
  p->chan = 0;

  if(lk != &ptable.lock){
    release(&ptable.lock);
    acquire(lk);
  }
}

//PAGEBREAK!
// Wake up all processes sleeping on chan.
// The ptable lock must be held.
static void
wakeup1(void *chan)
{
  struct proc *p;

  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++)
    if(p->state == SLEEPING && p->chan == chan)
      p->state = RUNNABLE;
}

// Wake up all processes sleeping on chan.
void
wakeup(void *chan)
{
  acquire(&ptable.lock);
  wakeup1(chan);
  release(&ptable.lock);
}

// Kill the process with the given pid.
int
kill(int pid)
{
  struct proc *p;

  acquire(&ptable.lock);
  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
    if(p->pid == pid){
      p->killed = 1;
      // SLEEPING이면 RUNNABLE로 올려 빠르게 trap으로 복귀시키게 한다.
      if(p->state == SLEEPING)
        p->state = RUNNABLE;
      release(&ptable.lock);
      return 0;
    }
  }
  release(&ptable.lock);
  return -1;
}

//PAGEBREAK: 36
// Process listing for debugging (^P).
void
procdump(void)
{
  static char *states[] = {
  [UNUSED]    "unused",
  [EMBRYO]    "embryo",
  [SLEEPING]  "sleep ",
  [RUNNABLE]  "runble",
  [RUNNING]   "run   ",
  [ZOMBIE]    "zombie"
  };
  int i;
  struct proc *p;
  char *state;
  uint pc[10];

  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
    if(p->state == UNUSED)
      continue;
    if(p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";
    cprintf("%d %s %s", p->pid, state, p->name);
    if(p->state == SLEEPING){
      getcallerpcs((uint*)p->context->ebp+2, pc);
      for(i=0; i<10 && pc[i] != 0; i++)
        cprintf(" %p", pc[i]);
    }
    cprintf("\n");
  }
}

