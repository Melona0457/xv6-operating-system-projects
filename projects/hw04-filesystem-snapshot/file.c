//
// File descriptors
//

#include "types.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "mmu.h"        // [추가] proc 구조 등에서 간접적으로 필요할 수 있어 포함
#include "proc.h"       // [추가] 디버그/확장 시 pid 접근 등 대비
#include "fs.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "file.h"
#include "fcntl.h"      // [추가] O_RDONLY/O_WRONLY/O_RDWR 상수
#include "buf.h"        // [추가] 공용 헤더로 분리된 buf 구조체/매크로 접근

struct devsw devsw[NDEV];
struct {
  struct spinlock lock;
  struct file file[NFILE];
} ftable;

void
fileinit(void)
{
  initlock(&ftable.lock, "ftable");
}

// Allocate a file structure.
struct file*
filealloc(void)
{
  struct file *f;

  acquire(&ftable.lock);
  for(f = ftable.file; f < ftable.file + NFILE; f++){
    if(f->ref == 0){
      f->ref = 1;
      release(&ftable.lock);
      return f;
    }
  }
  release(&ftable.lock);
  return 0;
}

// Increment ref count for file f.
struct file*
filedup(struct file *f)
{
  acquire(&ftable.lock);
  if(f->ref < 1)
    panic("filedup");
  f->ref++;
  release(&ftable.lock);
  return f;
}

// Close file f.  (Decrement ref count, close when reaches 0.)
void
fileclose(struct file *f)
{
  struct file ff;

  acquire(&ftable.lock);
  if(f->ref < 1)
    panic("fileclose");
  if(--f->ref > 0){
    release(&ftable.lock);
    return;
  }
  ff = *f;
  f->ref = 0;
  f->type = FD_NONE;
  release(&ftable.lock);

  if(ff.type == FD_PIPE)
    pipeclose(ff.pipe, ff.writable);
  else if(ff.type == FD_INODE){
    begin_op();
    iput(ff.ip);
    end_op();
  }
}

// Get metadata about file f.
int
filestat(struct file *f, struct stat *st)
{
  if(f->type == FD_INODE){
    ilock(f->ip);
    stati(f->ip, st);
    iunlock(f->ip);
    return 0;
  }
  return -1;
}

// Read from file f.
int
fileread(struct file *f, char *addr, int n)
{
  int r;

  if(f->readable == 0)
    return -1;
  if(f->type == FD_PIPE)
    return piperead(f->pipe, addr, n);
  if(f->type == FD_INODE){
    ilock(f->ip);
    if((r = readi(f->ip, addr, f->off, n)) > 0)
      f->off += r;
    iunlock(f->ip);
    return r;
  }
  panic("fileread");
}
/*
//PAGEBREAK!
// Write to file f.
// 아래 구현은 큰 쓰기를 로그 트랜잭션 크기(max)로 쪼개서 반복한다.
// max 계산 시 512 하드코딩 대신 BSIZE를 사용해 블록 크기 변경에 유연하게 대응.
int
filewrite(struct file *f, char *addr, int n)
{
  int r, i, n1;

  if(f->writable == 0)
    return -1;

  if(f->type == FD_PIPE)
    return pipewrite(f->pipe, addr, n);

  if(f->type == FD_INODE){
    // 한 트랜잭션에서 소비할 수 있는 최대 바이트(블록 수 기준)로 쪼개쓰기
    // MAXOPBLOCKS는 log.h에 정의, BSIZE는 fs.h에 정의.
    int max = ((MAXOPBLOCKS-1-1-2)/2) * BSIZE;  // [변경] 512 -> BSIZE

    i = 0;
    while(i < n){
      n1 = n - i;
      if(n1 > max)
        n1 = max;

      // 디버그 출력이 필요하면 아래 주석 해제
      // cprintf("[TAG] filewrite: pid=%d n1=%d off=%d inum=%d\n",
      //         myproc()? myproc()->pid : -1, n1, f->off, f->ip? f->ip->inum : -1);

      begin_op();
      ilock(f->ip);
      if((r = writei(f->ip, addr + i, f->off, n1)) > 0)
        f->off += r;
      iunlock(f->ip);
      end_op();

      if(r < 0)
        break;
      if(r != n1)
        panic("short filewrite");
      i += r;
    }
    return i == n ? n : -1;
  }

  panic("filewrite");
}
*/
//PAGEBREAK!
// Write to file f.
// 아래 구현은 큰 쓰기를 로그 트랜잭션 크기(max)로 쪼개서 반복한다.
// max 계산 시 512 하드코딩 대신 BSIZE를 사용해 블록 크기 변경에 유연하게 대응.
// 또한, writei()가 짧게 쓰거나(= short write) 실패하는 경우
// 과거처럼 panic을 발생시키지 않고, 지금까지 기록한 바이트 수를 반환한다.
int
filewrite(struct file *f, char *addr, int n)
{
  int r, i, n1;

  if(f->writable == 0)
    return -1;

  if(f->type == FD_PIPE)
    return pipewrite(f->pipe, addr, n);

  if(f->type == FD_INODE){
    // 한 트랜잭션에서 소비할 수 있는 최대 바이트(블록 수 기준)로 쪼개쓰기
    // MAXOPBLOCKS는 log.h에 정의, BSIZE는 fs.h에 정의.
    int max = ((MAXOPBLOCKS-1-1-2)/2) * BSIZE;  // [변경] 512 -> BSIZE

    i = 0;
    r = 0;
    while(i < n){
      n1 = n - i;
      if(n1 > max)
        n1 = max;

      // 디버그가 필요하면 주석 해제:
      // cprintf("[TAG] filewrite: pid=%d n1=%d off=%d inum=%d\n",
      //         myproc() ? myproc()->pid : -1,
      //         n1, f->off, f->ip ? f->ip->inum : -1);

      begin_op();
      ilock(f->ip);
      r = writei(f->ip, addr + i, f->off, n1);
      if(r > 0)
        f->off += r;
      iunlock(f->ip);
      end_op();

      if(r < 0){
        // 디스크 공간 부족 / 기타 오류
        break;
      }
      if(r == 0){
        // 더 이상 진전이 없으면 무한 루프 방지
        break;
      }

      i += r;

      if(r < n1){
        // 요청한 n1보다 적게 썼으면(short write) 더 이상 진행하지 않고 종료
        break;
      }
    }

    // 하나도 못 쓰고 에러가 났으면 -1
    if(i == 0 && r < 0)
      return -1;

    // 일부라도 쓴 경우에는 그만큼의 바이트 수를 반환
    // (mk_test_file은 512가 아니면 "write error"를 찍고 종료)
    return i;
  }

  panic("filewrite");
}

