// File-system system calls.
// 대부분의 인자 확인과 fs 함수 호출을 처리한다.
// 아래 변경으로 /snapshot 하위 쓰기 금지 및 스냅샷 호출 래퍼를 추가한다.
//

#include "types.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "mmu.h"
#include "proc.h"
#include "fs.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "file.h"
#include "fcntl.h"

// 스냅샷 코어 함수 연결 (snapshot.c에 구현되어 있음)
extern int snapshot_create(void);          // 추가
extern int snapshot_rollback(int snap_id); // 추가
extern int snapshot_delete(int snap_id);   // 추가

// 트랜잭션 종료 뒤에 안전하게 동기화
extern void cowfs_sync(void);              // 추가

extern int cowfs_enabled;
extern int cowfs_broken;

// 경로 문자열 안에 "snapshot/" 디렉토리 조각이 들어있는지 검사
// 예) "/snapshot/05/hi", "../snapshot/01/hi", "snapshot/01/hi" 모두 true
static int
path_hits_snapshot(char *path)
{
  if (path == 0)
    return 0;

  int len = strlen(path);

  // "snapshot/" 길이가 9라서, i+8이 len-1를 넘지 않게 i+9 <= len 범위만 검사
  for (int i = 0; i + 9 <= len; i++) {
    if (path[i]     == 's' &&
        path[i + 1] == 'n' &&
        path[i + 2] == 'a' &&
        path[i + 3] == 'p' &&
        path[i + 4] == 's' &&
        path[i + 5] == 'h' &&
        path[i + 6] == 'o' &&
        path[i + 7] == 't' &&
        path[i + 8] == '/') {

      // 앞 문자가 없거나, '/' 또는 '.'이면 디렉토리 경계로 취급
      if (i == 0 || path[i-1] == '/' || path[i-1] == '.')
        return 1;
    }
  }
  return 0;
}


// fd 인자 파싱
static int
argfd(int n, int *pfd, struct file **pf)
{
  int fd;
  struct file *f;

  if(argint(n, &fd) < 0)
    return -1;
  if(fd < 0 || fd >= NOFILE || (f=myproc()->ofile[fd]) == 0)
    return -1;
  if(pfd)
    *pfd = fd;
  if(pf)
    *pf = f;
  return 0;
}

// fd 할당
static int
fdalloc(struct file *f)
{
  int fd;
  struct proc *curproc = myproc();

  for(fd = 0; fd < NOFILE; fd++){
    if(curproc->ofile[fd] == 0){
      curproc->ofile[fd] = f;
      return fd;
    }
  }
  return -1;
}

// inode 조상 추적으로 "/snapshot" 하위 여부 판정 (상대경로 우회 방지)
//  - chdir 전면 금지에 사용
//  - 열려 있는 inode에서 ".."를 따라 루트까지 거슬러 올라가며 확인
static int
inode_is_under_snapshot(struct inode *ip)  // 추가
{
  int under = 0;
  struct inode *snap = namei("/snapshot");
  if (!snap)
    return 0;

  // ip를 별도 참조로 복제해서 부모 사슬을 타고 올라감
  struct inode *cur = iget(ip->dev, ip->inum);
  while (cur) {
    if (cur->dev == snap->dev && cur->inum == snap->inum) {
      under = 1;
      iput(cur);
      break;
    }
    if (cur->inum == ROOTINO) {
      iput(cur);
      break;
    }

    // ".." 엔트리 읽어서 부모 inode로 이동
    struct dirent de;
    ilock(cur);
    if (readi(cur, (char*)&de, sizeof(de), sizeof(de)) != sizeof(de)) {
      iunlock(cur);
      iput(cur);
      break;
    }
    uint parent = de.inum;
    iunlock(cur);

    if (parent == cur->inum) { // 자기 자신 보호
      iput(cur);
      break;
    }
    struct inode *next = iget(cur->dev, parent);
    iput(cur);
    cur = next;
  }

  iput(snap);
  return under;
}

int
sys_dup(void)
{
  struct file *f;
  int fd;

  if(argfd(0, 0, &f) < 0)
    return -1;
  if((fd=fdalloc(f)) < 0)
    return -1;
  filedup(f);
  return fd;
}

int
sys_read(void)
{
  struct file *f;
  int n;
  char *p;

  if(argfd(0, 0, &f) < 0 || argint(2, &n) < 0 || argptr(1, &p, n) < 0)
    return -1;
  return fileread(f, p, n);
}

int
sys_write(void)
{
  struct file *f;
  int n;
  char *p;

  if(argfd(0, 0, &f) < 0 || argint(2, &n) < 0 || argptr(1, &p, n) < 0)
    return -1;
  return filewrite(f, p, n);
}

int
sys_close(void)
{
  int fd;
  struct file *f;

  if(argfd(0, &fd, &f) < 0)
    return -1;
  myproc()->ofile[fd] = 0;
  fileclose(f);
  return 0;
}

int
sys_fstat(void)
{
  struct file *f;
  struct stat *st;

  if(argfd(0, 0, &f) < 0 || argptr(1, (void*)&st, sizeof(*st)) < 0)
    return -1;
  return filestat(f, st);
}

// 링크 생성
int
sys_link(void)
{
  char name[DIRSIZ], *new, *old;
  struct inode *dp, *ip;

  if(argstr(0, &old) < 0 || argstr(1, &new) < 0)
    return -1;

  // /snapshot 하위에 있는 경로가 old, new 어느 쪽이라도 포함되면 실패
  // (스냅샷 안 파일에 링크 추가도 금지)
  if (path_hits_snapshot(old) || path_hits_snapshot(new))
    return -1;

  begin_op();
  if((ip = namei(old)) == 0){
    end_op();
    return -1;
  }

  ilock(ip);
  if(ip->type == T_DIR){
    iunlockput(ip);
    end_op();
    return -1;
  }

  ip->nlink++;
  iupdate(ip);
  iunlock(ip);

  if((dp = nameiparent(new, name)) == 0)
    goto bad;
  ilock(dp);
  if(dp->dev != ip->dev || dirlink(dp, name, ip->inum) < 0){
    iunlockput(dp);
    goto bad;
  }
  iunlockput(dp);
  iput(ip);

  end_op();

  return 0;

bad:
  ilock(ip);
  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);
  end_op();
  return -1;
}

// 빈 디렉토리 판정
static int
isdirempty(struct inode *dp)
{
  int off;
  struct dirent de;

  for(off=2*sizeof(de); off<dp->size; off+=sizeof(de)){
    if(readi(dp, (char*)&de, off, sizeof(de)) != sizeof(de))
      panic("isdirempty: readi");
    if(de.inum != 0)
      return 0;
  }
  return 1;
}

// 삭제
int
sys_unlink(void)
{
  struct inode *ip, *dp;
  struct dirent de;
  char name[DIRSIZ], *path;
  uint off;

  if(argstr(0, &path) < 0)
    return -1;

  // /snapshot 하위 삭제 금지 (절대·상대경로 모두)
  if (path_hits_snapshot(path))
    return -1;

  begin_op();
  if((dp = nameiparent(path, name)) == 0){
    end_op();
    return -1;
  }

  ilock(dp);

  // "." 또는 ".."는 금지
  if(namecmp(name, ".") == 0 || namecmp(name, "..") == 0)
    goto bad;

  if((ip = dirlookup(dp, name, &off)) == 0)
    goto bad;
  ilock(ip);

  if(ip->nlink < 1)
    panic("unlink: nlink < 1");
  if(ip->type == T_DIR && !isdirempty(ip)){
    iunlockput(ip);
    goto bad;
  }

  memset(&de, 0, sizeof(de));
  if(writei(dp, (char*)&de, off, sizeof(de)) != sizeof(de))
    panic("unlink: writei");
  if(ip->type == T_DIR){
    dp->nlink--;
    iupdate(dp);
  }
  iunlockput(dp);

  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);

  end_op();

  return 0;

bad:
  iunlockput(dp);
  end_op();
  return -1;
}

// 생성 공통 루틴
static struct inode*
create(char *path, short type, short major, short minor)
{
  struct inode *ip, *dp;
  char name[DIRSIZ];

  if((dp = nameiparent(path, name)) == 0)
    return 0;

  // /snapshot 하위 생성 금지 (mkdir/mknod/open(O_CREATE))
  // 상대경로 포함 전부 막기
  if (path_hits_snapshot(path)) {
    iput(dp);
    return 0;
  }

  ilock(dp);

  if((ip = dirlookup(dp, name, 0)) != 0){
    iunlockput(dp);
    ilock(ip);
    if(type == T_FILE && ip->type == T_FILE)
      return ip;
    iunlockput(ip);
    return 0;
  }

  if((ip = ialloc(dp->dev, type)) == 0) {
	  // 아이노드 할당 실패 시
    cprintf("create: ialloc failed (out of inodes)\n"); // (선택) 로그 출력
    iunlockput(dp);  //  중요: 부모 디렉토리(dp) 락을 풀고 참조 해제
    return 0;        // 0(NULL) 반환하여 호출자에게 실패 알림
		    }
//    panic("create: ialloc");

  ilock(ip);
  ip->major = major;
  ip->minor = minor;
  ip->nlink = 1;
  iupdate(ip);

  if(type == T_DIR){  // "." 과 ".." 연결
    dp->nlink++;      // ".."용
    iupdate(dp);
    if(dirlink(ip, ".", ip->inum) < 0 || dirlink(ip, "..", dp->inum) < 0)
      panic("create dots");
  }

  if(dirlink(dp, name, ip->inum) < 0)
    panic("create: dirlink");

  iunlockput(dp);

  return ip;
}
/*
// 열기
int
sys_open(void)
{
  char *path;
  int fd, omode;
  struct file *f;
  struct inode *ip;

  if(argstr(0, &path) < 0 || argint(1, &omode) < 0)
    return -1;

  cprintf("sys_open: path=%s omode=%d\n", path, omode);
  // snapshot 트리 안에 대한 쓰기/생성 금지 (절대·상대경로 모두)
  if ((omode & (O_WRONLY | O_RDWR | O_CREATE)) && path_hits_snapshot(path)) {
	      cprintf("sys_open: deny snapshot path %s\n", path);
    return -1;
  }

  begin_op();

  if(omode & O_CREATE){
    ip = create(path, T_FILE, 0, 0);
    if(ip == 0){
      end_op();
      return -1;
    }
  } else {
    if((ip = namei(path)) == 0){
      end_op();
      return -1;
    }
    ilock(ip);
    if(ip->type == T_DIR && omode != O_RDONLY){
      iunlockput(ip);
      end_op();
      return -1;
    }
    iunlock(ip);
  }

  if((f = filealloc()) == 0 || (fd = fdalloc(f)) < 0){
    if(f)
      fileclose(f);
    iput(ip);
    end_op();
    return -1;
  }

  end_op();

  f->type = FD_INODE;
  f->ip = ip;
  f->off = 0;

  // /snapshot 하위는 항상 읽기 전용으로 강제
  if (path_hits_snapshot(path)) {
    f->readable = 1;
    f->writable = 0;
  } else {
    f->readable = !(omode & O_WRONLY);
    f->writable = (omode & O_WRONLY) || (omode & O_RDWR);
  }

  return fd;
}
*/

// 열기
int
sys_open(void)
{
  char *path;
  int fd, omode;
  struct file *f;
  struct inode *ip;

  if(argstr(0, &path) < 0 || argint(1, &omode) < 0)
    return -1;

  begin_op();

  // 변경: /snapshot 하위는 쓰기 전용/생성 금지 (읽기만 허용)
  if (path_hits_snapshot(path)) {             // 추가
    int wants_write = (omode & O_CREATE) ||
                      (omode & O_WRONLY) ||
                      (omode & O_RDWR);
    if (wants_write) {
      end_op();
      return -1;
    }
  }

  if(omode & O_CREATE){
    ip = create(path, T_FILE, 0, 0);
    if(ip == 0){
      end_op();
      return -1;
    }
  } else {
    if((ip = namei(path)) == 0){
      end_op();
      return -1;
    }
    ilock(ip);
    if(ip->type == T_DIR && omode != O_RDONLY){
      iunlockput(ip);
      end_op();
      return -1;
    }
  }

  if((f = filealloc()) == 0 || (fd = fdalloc(f)) < 0){
    if(f)
      fileclose(f);
    iunlockput(ip);
    end_op();
    return -1;
  }
  iunlock(ip);
  end_op();

  f->type = FD_INODE;
  f->ip = ip;
  f->off = 0;

  // 변경: /snapshot 하위는 항상 읽기 전용으로 강제
  if (path_hits_snapshot(path)) {     // 추가
    f->readable = 1;
    f->writable = 0;
  } else {
    f->readable = !(omode & O_WRONLY);
    f->writable = (omode & O_WRONLY) || (omode & O_RDWR);
  }

  return fd;
}


// 디렉토리 생성
int
sys_mkdir(void)
{
  char *path;
  struct inode *ip;

  if (argstr(0, &path) < 0)
    return -1;

  // /snapshot 하위 생성 금지 (절대·상대경로 모두)
  if (path_hits_snapshot(path))
    return -1;

  begin_op();
  if((ip = create(path, T_DIR, 0, 0)) == 0){
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

// 특수 파일 생성
int
sys_mknod(void)
{
  struct inode *ip;
  char *path;
  int major, minor;

  if((argstr(0, &path)) < 0 ||
     argint(1, &major) < 0 ||
     argint(2, &minor) < 0)
    return -1;

  // /snapshot 하위 생성 금지
  if (path_hits_snapshot(path))
    return -1;

  begin_op();
  if((ip = create(path, T_DEV, major, minor)) == 0){
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

// 변경: /snapshot 하위로의 chdir 자체를 금지 (상대경로 우회 봉쇄)
int
sys_chdir(void)                               // 수정됨
{
  char *path;
  struct inode *ip;
  struct proc *curproc = myproc();

  // 인자 먼저 파싱
  if (argstr(0, &path) < 0)
    return -1;

  begin_op();
  if ((ip = namei(path)) == 0) {
    end_op();
    return -1;
  }

  ilock(ip);
  if (ip->type != T_DIR) {
    iunlockput(ip);
    end_op();
    return -1;
  }
  iunlock(ip);

  // inode 조상 추적으로 /snapshot 하위 판정
  if (inode_is_under_snapshot(ip)) {       // 추가
    iput(ip);
    end_op();
    return -1;
  }

  // cwd 교체
  iput(curproc->cwd);
  curproc->cwd = ip;
  end_op();
  return 0;
}

int
sys_exec(void)
{
  char *path, *argv[MAXARG];
  int i;
  uint uargv, uarg;

  if(argstr(0, &path) < 0 || argint(1, (int*)&uargv) < 0){
    return -1;
  }
  memset(argv, 0, sizeof(argv));
  for(i=0;; i++){
    if(i >= NELEM(argv))
      return -1;
    if(fetchint(uargv+4*i, (int*)&uarg) < 0)
      return -1;
    if(uarg == 0){
      argv[i] = 0;
      break;
    }
    if(fetchstr(uarg, &argv[i]) < 0)
      return -1;
  }
  return exec(path, argv);
}

int
sys_pipe(void)
{
  int *fd;
  struct file *rf, *wf;
  int fd0, fd1;

  if(argptr(0, (void*)&fd, 2*sizeof(fd[0])) < 0)
    return -1;
  if(pipealloc(&rf, &wf) < 0)
    return -1;
  fd0 = -1;
  if((fd0 = fdalloc(rf)) < 0 || (fd1 = fdalloc(wf)) < 0){
    if(fd0 >= 0)
      myproc()->ofile[fd0] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  fd[0] = fd0;
  fd[1] = fd1;
  return 0;
}

// 스냅샷 syscall 래퍼: 트랜잭션 경계 바깥에서 cowmap 동기화 호출
int
sys_snapshot_create(void)
{
  if (!cowfs_enabled) {
    // 기능 비활성화
    return -1;
  }

  begin_op();
  int id = snapshot_create();
  end_op();

  // 실패 시에도 panic 금지, 그냥 -1 리턴
  if (id < 0)
    return -1;

  // 동기화 실패는 그냥 무시하거나, 실패하면 -1 리턴 정도
  cowfs_sync();
  return id;
}

int
sys_snapshot_delete(void)
{
  int id;
  if (argint(0, &id) < 0)
    return -1;
  if (!cowfs_enabled)
    return -1;

  begin_op();
  int r = snapshot_delete(id);
  end_op();

  if (r < 0)
    return -1;

  cowfs_sync();
  return 0;
}

int
sys_snapshot_rollback(void)
{
  int id;
  if (argint(0, &id) < 0)
    return -1;
  if (!cowfs_enabled)
    return -1;

  begin_op();
  int r = snapshot_rollback(id);
  end_op();

  if (r < 0)
    return -1;

  // rollback은 cow_ref 변경도 하니까 이것도 sync
  cowfs_sync();
  return 0;
}

