#include "types.h"
#include "x86.h"
#include "defs.h"
#include "date.h"
#include "param.h"
#include "memlayout.h"
#include "mmu.h"
#include "proc.h"

//3 수정
struct k_procinfo {
	int pid, ppid, state;
	uint sz;
	char name[16];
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

//2-(2) 수정
int
sys_hello_number(void)
{
	int n;
	if(argint(0, &n) < 0) //argint()를 사용하여 인자값을 커널로 불러옴
		return -1;
	cprintf("Hello, xv6! Your number is %d\n", n);
	return n * 2;
}

int
sys_get_procinfo(void)
{
	int pid; //사용자로부터 전달받을 프로세스 ID
	char *uaddr; //사용자 공간의 procinfo 구조체 주소
	struct proc *p, *t; //프로세스 테이블을 순회, 타겟을 가리킴
	struct k_procinfo kinfo; //커널 공간에 임시로 프로세스 정보를 저장할 구조체
	if(argint(0, &pid) < 0) return -1; //첫 번째 정수 인자를 사용자 스택에서 가져옴
	if(argptr(1, &uaddr, sizeof(struct k_procinfo)) < 0) return -1; //두 번째 포인터 인자를 사용자 스택에서 가져옴

	acquire(&ptable.lock); //ptable에 여러 프로세스가 동시에 접근하는 것을 막음
	if(pid <= 0) t = myproc(); //PID가 0 이하면 현재 실행 중인 프로세스를 타겟으로 설정
	else {
		t = 0; 
		//전체 프로세스 테이블 순회
		for(p = ptable.proc; p < &ptable.proc[NPROC]; p++)
			if(p->pid == pid) {t = p; break;} //인자로 받은 pid와 일치하는 프로세스를 찾으면 t에 저장함
	}
	//프로세스 찾지 못하면 잠금 해제 후 -1 리턴
	if(t == 0 || (t->state == UNUSED)) { release(&ptable.lock); return -1;}

	// 채우는 부분
	kinfo.pid = t->pid; //프로세스 ID복사
	kinfo.state = t->state; //프로세스 상태복사
	kinfo.sz = t->sz; //메모리 크기 복사

	// 부모 프로세스가 없는 경우  예외 처리
	if (t->parent) {
	    kinfo.ppid = t->parent->pid;
	} else {
	    kinfo.ppid = 0; // 부모가 없으면 자기 자신을 0으로 설정
	}

	// 프로세스 이름 복사
	safestrcpy(kinfo.name, t->name, sizeof(t->name));
	release(&ptable.lock); //잠금 해제

	//커널 공간의 kinfo 데이터를 사용자 공간의 uaddr 주소로 복사
		if(copyout(myproc() -> pgdir, (uint)uaddr, (void*)&kinfo, sizeof(kinfo)) < 0)
			return -1;
		return 0;
	}
