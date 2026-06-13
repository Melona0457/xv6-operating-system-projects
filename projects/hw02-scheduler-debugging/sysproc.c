#include "types.h"
#include "x86.h"
#include "defs.h"
#include "date.h"
#include "param.h"
#include "memlayout.h"
#include "mmu.h"
#include "proc.h"

extern int sys_settickets(void);

int
sys_fork(void)
{
  return fork();
}

int
sys_exit(void)
{
  exit();
  return 0;  // not reached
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

int
sys_settickets(void)
{
  int tks, endt;
  struct proc *p = myproc();

  // 인자: (tickets, end_ticks)
  if(argint(0, &tks) < 0) return -1;
  if(argint(1, &endt) < 0) return -1;

  // 유효성: 1 <= tickets <= STRIDE_MAX
  if(tks < 1 || tks > STRIDE_MAX) return -1;

  // 설정
  p->tickets = tks;
  p->stride  = STRIDE_MAX / tks;  // 나머지는 버림
  if(endt >= 1)                   // end_ticks는 1 이상일 때만 반영
    p->end_ticks = endt;

  // pass는 그대로 둠
  return 0;
}

// return how many clock tick interrupts have occurred
// since start.
int
sys_uptime(void)
{
  uint xticks;

  acquire(&tickslock);
  xticks = ticks;
  release(&tickslock);
  return xticks;
}
