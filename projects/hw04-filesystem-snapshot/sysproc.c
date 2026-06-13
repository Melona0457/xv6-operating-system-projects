#include "types.h"
#include "x86.h"
#include "defs.h"
#include "date.h"
#include "param.h"
#include "memlayout.h"
#include "mmu.h"
#include "proc.h"

//extern int snapshot_create(void);
//extern int snapshot_rollback(int);
//extern int snapshot_delete(int);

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

// fblocks / findirect — print_addr용 보조
int
sys_fblocks(void)                  // [add] 파일 블록 번호들을 유저버퍼로 복사
{
  char *path;
  int max;
  if(argstr(0, &path) < 0) return -1;                          // [add]
  if(argint(2, &max) < 0) return -1;                           // [add]
  uint *ubuf;
  if(argptr(1, (char**)&ubuf, max * sizeof(uint)) < 0) return -1; // [add]
  return sys_fblocks_impl(path, ubuf, max);                    // [add]
}

int
sys_findirect(void)               // [add] 간접블록에서 포인터 목록을 유저버퍼로 복사
{
  uint ind;
  int max;
  if(argint(0, (int*)&ind) < 0) return -1;                     // [add]
  if(argint(2, &max) < 0) return -1;                           // [add]
  uint *ubuf;
  if(argptr(1, (char**)&ubuf, max * sizeof(uint)) < 0) return -1; // [add]
  return sys_findirect_impl(ind, ubuf, max);                   // [add]
}

