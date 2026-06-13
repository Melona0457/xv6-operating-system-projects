#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "mmu.h"
#include "proc.h"
#include "defs.h"
#include "x86.h"
#include "elf.h"
#include "ipt.h"
#include "stlb.h"          // stlb_flush_pid 사용

extern int vmhooks_ready;  // vm.c에서 정의

// 새 pgdir을 순회해 유저 매핑을 IPT에 적재하는 헬퍼.
// 구현은 ipt.c에 있으며, 여기서는 선언만 사용.
void ipt_build_for_pgdir(int pid, pde_t *pgdir, uint sz);

/*
 * exec(path, argv):
 *  - path의 ELF 실행파일을 읽어 새 페이지 디렉터리(pgdir)를 만든다.
 *  - 각 program header(LOAD 타입)마다 필요한 유저 가상주소 범위를 할당(allocuvm)하고,
 *    파일 내용을 물리페이지에 적재(loaduvm)한 뒤 매핑한다.
 *  - 유저 스택 영역 2페이지를 확보하고(첫 페이지는 가드, 둘째는 스택),
 *    argv 문자열들을 스택에 복사한 후 ustack 배열을 이용해 인자 정보를 배치한다.
 *  - 트랩프레임(eip, esp)을 새 이미지로 설정하고, curproc에 새 pgdir/사이즈를 커밋한다.
 *  - 추가: 주소 공간이 통째로 바뀌었으므로,
 *      1) stlb_flush_pid(pid)로 소프트 TLB를 비우고,
 *      2) ipt_build_for_pgdir(pid, pgdir, sz)로 IPT를 최신 상태로 재구성한다.
 *  - 실패 시 만들어 두었던 pgdir 등 자원을 정리하고 -1을 반환한다.
 */
int
exec(char *path, char **argv)
{
  char *s, *last;
  int i, off;
  uint argc, sz, sp, ustack[3+MAXARG+1];
  struct elfhdr elf;
  struct inode *ip;
  struct proghdr ph;
  pde_t *pgdir, *oldpgdir;
  struct proc *curproc = myproc();

  // 1) 파일 열기 및 잠금
  begin_op();
  if((ip = namei(path)) == 0){
    end_op();
    cprintf("exec: fail\n");
    return -1;
  }
  ilock(ip);
  pgdir = 0;

  // 2) ELF 헤더 확인
  if(readi(ip, (char*)&elf, 0, sizeof(elf)) != sizeof(elf))
    goto bad;
  if(elf.magic != ELF_MAGIC)
    goto bad;

  // 3) 새 커널 기반 pgdir 생성 (커널 영역 공통 매핑 포함)
  if((pgdir = setupkvm()) == 0)
    goto bad;

  // 4) 프로그램 세그먼트 적재
  //    - 각 LOAD 세그먼트마다 필요한 유저 VA 범위를 할당하고
  //      파일 내용을 해당 물리페이지로 복사한다.
  sz = 0;
  for(i=0, off=elf.phoff; i<elf.phnum; i++, off+=sizeof(ph)){
    if(readi(ip, (char*)&ph, off, sizeof(ph)) != sizeof(ph))
      goto bad;
    if(ph.type != ELF_PROG_LOAD)
      continue;
    if(ph.memsz < ph.filesz)              // 파일 크기 > 메모리 크기이면 비정상
      goto bad;
    if(ph.vaddr + ph.memsz < ph.vaddr)    // 오버플로 방지
      goto bad;
    if((sz = allocuvm(pgdir, sz, ph.vaddr + ph.memsz)) == 0)
      goto bad;
    if(ph.vaddr % PGSIZE != 0)            // 세그먼트 시작은 페이지 정렬 필수
      goto bad;
    if(loaduvm(pgdir, (char*)ph.vaddr, ip, ph.off, ph.filesz) < 0)
      goto bad;
  }
  iunlockput(ip);
  end_op();
  ip = 0;

  // 5) 유저 스택 준비
  //    - 다음 페이지 경계로 올림 후, 2페이지 확보
  //      첫 페이지는 접근 불가(가드), 둘째 페이지는 스택으로 사용
  sz = PGROUNDUP(sz);
  if((sz = allocuvm(pgdir, sz, sz + 2*PGSIZE)) == 0)
    goto bad;
  clearpteu(pgdir, (char*)(sz - 2*PGSIZE));  // 가드 페이지: 사용자 접근 비트 제거
  sp = sz;

  // 6) argv 문자열들을 스택에 복사하고, ustack에 메타데이터(argc, argv 포인터 등)를 채운다.
  for(argc = 0; argv[argc]; argc++) {
    if(argc >= MAXARG)
      goto bad;
    // 문자열 공간 확보(4바이트 정렬) 후 문자열 복사
    sp = (sp - (strlen(argv[argc]) + 1)) & ~3;
    if(copyout(pgdir, sp, argv[argc], strlen(argv[argc]) + 1) < 0)
      goto bad;
    ustack[3+argc] = sp;  // argv[i] 시작 주소
  }
  ustack[3+argc] = 0;     // argv[argc] = NULL

  // ustack 레이아웃: [fake return][argc][argv 포인터][argv[0]..argv[argc-1]][NULL]
  ustack[0] = 0xffffffff;               // fake return PC
  ustack[1] = argc;
  ustack[2] = sp - (argc+1)*4;          // argv 배열의 시작 주소

  sp -= (3+argc+1) * 4;
  if(copyout(pgdir, sp, ustack, (3+argc+1)*4) < 0)
    goto bad;

  // 7) 디버깅용 프로세스 이름 설정(파일 경로의 마지막 토큰)
  for(last=s=path; *s; s++)
    if(*s == '/')
      last = s+1;
  safestrcpy(curproc->name, last, sizeof(curproc->name));

  // 8) 새 이미지로 커밋
  //    - 트랩프레임의 eip/esp를 새 엔트리/스택으로 설정
  //    - curproc에 새 pgdir과 사이즈 반영
  oldpgdir = curproc->pgdir;
  curproc->pgdir = pgdir;
  curproc->sz = sz;
  curproc->tf->eip = elf.entry;  // 유저 엔트리
  curproc->tf->esp = sp;
  switchuvm(curproc);            // HW 페이지 테이블 전환

  // 9) 주소 공간이 완전히 바뀌었으므로 STLB/ITP 동기화
  //    - STLB: 이전 주소공간의 잔여 항목이 남아있지 않게 pid 단위로 flush
  //    - IPT: 새 pgdir을 스캔하여 유저 매핑을 전역 추적 테이블에 재등록
  if (vmhooks_ready) {
    stlb_flush_pid(curproc->pid);
    ipt_build_for_pgdir(curproc->pid, curproc->pgdir, curproc->sz);
  }

  // 10) 이전 pgdir 해제
  freevm(oldpgdir);
  return 0;

 bad:
  // 실패 경로: 만들어둔 자원 해제
  if(pgdir)
    freevm(pgdir);
  if(ip){
    iunlockput(ip);
    end_op();
  }
  return -1;
}

