// snapshot.c — xv6 파일시스템 스냅샷 + COW 핵심 로직 (수정본)
//
// 개요
// - /snapshot 디렉토리에 스냅샷들을 디렉토리 형태로 보관 (ex: /snapshot/01, /snapshot/02)
// - snapshot_create(): 현 루트(/) 트리를 /snapshot/<id>로 복제
//     · 파일의 실제 데이터 블록은 복사하지 않고 공유 → cow_ref[] 참조수 증가
//     · 디렉토리는 실제로 새로 만들고, 파일의 addrs[]는 공유
// - snapshot_delete(id): 스냅샷 트리의 블록들 참조수 감소 후, 참조수 0이고
//   현재 활성 트리(루트 기준 탐색)에서도 더 이상 쓰이지 않는 블록을 bfree()
// - snapshot_rollback(id): 루트(/)에서 snapshot 제외하고 비운 뒤, 스냅샷 트리를 다시 복제
//
// 포인트
// - cow_ref[]: 블록별 참조수 테이블(ushort). 스냅샷/롤백/삭제에서 카운팅.
// - cowfs_early_init(): 부트 극초기(프로세스 컨텍스트 전) 단계, 메모리만 준비
// - cowfs_mount_after_boot(): iinit/initlog 이후(superblock 사용 가능) 단계에서
//   /snapshot 디렉토리와 /snapshot/.cowmap 파일 동기화
// - 트랜잭션 분할: 파일/디렉토리 항목 단위로 begin_op()/end_op()를 끊어 로그 초과 방지
//
// 동시성
// - cow_ref[] 접근은 짧게 spinlock(cowlock)으로 보호
// - I/O(bread/writei/dirlink 등)는 잠금 없이 또는 파일락(sleeplock)으로만 수행
//   (spinlock 잡은 채 디스크 I/O 금지)

#include "types.h"
#include "defs.h"
#include "param.h"
#include "sleeplock.h"
#include "fs.h"
#include "buf.h"     // struct buf / bread/brelse
#include "file.h"
#include "spinlock.h"
#include "mmu.h"
#include "proc.h"
#include "stat.h"

// 외부 심볼
extern struct superblock sb;

// cow 상태
struct spinlock cowlock;
ushort *cow_ref;     // 블록별 참조수 (메모리 캐시)
uint cow_nblk;       // = sb.size

// 내부 선언
static int  ensure_snapshot_dir(void);
static int  ensure_cowmap_file(void);
static void inc_block(uint b);
static void dec_block(uint b);
static void clone_tree(struct inode *src_dir, struct inode *dst_dir);
static void clone_one(struct inode *src, struct inode *dst_dir, char *name);
static void purge_root_except_snapshot(void);
static void scan_tree_blocks(struct inode *dir, char *skipname, void (*on_live)(uint));
static int  block_is_live_in_current_fs(uint b);
static int  collect_blocks_to_vec(struct inode *ip, uint *out, int max);

// forward decl
static inline void txn_bump(void);

// helpers for delete
static void dec_ref_cb(uint b);
static void free_if_zero_cb(uint b);
static int  is_block_allocated(uint b);
static int  g_freed_counter = 0;

void cowfs_early_init(void);
void cowfs_mount_after_boot(void);

int cowfs_enabled = 0;   // 1이면 정상, 0이면 스냅샷 기능 비활성화
int cowfs_broken  = 0;   // 초기화 중 에러로 꺼진 경우 표시

// 현재 파일시스템에서 free inode 개수 세기
// (ialloc가 도는 로직과 거의 동일하지만 panic 대신 카운트만 함)
static int
count_free_inodes(void)
{
  int free = 0;
  struct buf *bp;
  struct dinode *dip;

  // inum 1부터 sb.ninodes-1까지 검사
  for (int inum = 1; inum < sb.ninodes; inum++) {
    bp = bread(ROOTDEV, IBLOCK(inum, sb));      // fs.h: IBLOCK 매크로
    dip = (struct dinode*)bp->data + (inum % IPB);
    if (dip->type == 0)
      free++;
    brelse(bp);
  }
  return free;
}

// 현재 파일시스템에서 free block 개수 세기
static int
count_free_blocks(void)
{
  int free = 0;
  for (uint b = 0; b < sb.size; b++) {
    if (!is_block_allocated(b))
      free++;
  }
  return free;
}

// 루트(/) 트리에서 snapshot 디렉토리를 제외하고
// T_FILE, T_DIR들의 개수(= 새로 만들 inode 수)와,
// 그 중 디렉토리 개수(대략 블록 필요량 추정에 사용)를 센다.
static void
count_tree_inodes_inner(struct inode *dir, char *skipname,
                        int *ninode, int *ndir)
{
  char name[DIRSIZ];
  struct dirent de;
  uint off = 0;

  ilock(dir);
  if (dir->type != T_DIR) {
    iunlock(dir);
    return;
  }
  iunlock(dir);

  while (readi(dir, (char*)&de, off, sizeof(de)) == sizeof(de)) {
    off += sizeof(de);
    if (de.inum == 0)
      continue;

    memmove(name, de.name, DIRSIZ);
    name[DIRSIZ-1] = 0;

    if (namecmp(name, ".") == 0 || namecmp(name, "..") == 0)
      continue;
    if (skipname && namecmp(name, skipname) == 0)
      continue;

    struct inode *ip = iget(dir->dev, de.inum);
    ilock(ip);
    short t = ip->type;
    iunlock(ip);

    if (t == T_DIR) {
      (*ninode)++;
      (*ndir)++;
      // 하위 디렉토리는 skipname 없이 재귀
      count_tree_inodes_inner(ip, 0, ninode, ndir);
    } else if (t == T_FILE) {
      (*ninode)++;
    }
    // T_DEV 등은 무시
    iput(ip);
  }
}

// 이번 스냅샷에서 대략 얼마나 inode/block이 필요할지 추정
static void
estimate_need_resources(int *need_inodes, int *need_blocks)
{
  struct inode *root = namei("/");
  if (!root) {
    *need_inodes = 0;
    *need_blocks = 0;
    return;
  }

  int ninode = 0;
  int ndir   = 0;

  // 루트(/)에서 snapshot 디렉토리는 건너뛰고 전체 트리 검사
  count_tree_inodes_inner(root, "snapshot", &ninode, &ndir);

  iput(root);

  *need_inodes = ninode;

  // 디렉토리마다 최소 1블록 + /snapshot/<id> 디렉토리용 1블록
  // (보수적 추정: 여기에 파일 때문에 약간 더 쓸 수 있지만,
  //  어차피 아래에서 free_blocks와 비교할 때 안전 방향)
  *need_blocks = ndir + 1;

  // 더 안전하게 가고 싶으면:
  // *need_blocks = ninode;   // inode 수만큼 블록을 쓴다고 과대 추정
}


// --- 소도구: 스냅샷 id를 문자열로 변환 (2자리 0패딩 지원) ---
static void
fmt_id(int id, char *out, int outsz)
{
  int i, k;
  if (outsz <= 0) return;
  if (id < 100) {
    if (outsz >= 3) {
      out[0] = (char)('0' + (id/10)%10);
      out[1] = (char)('0' + (id%10));
      out[2] = 0;
    } else {
      out[0] = 0;
    }
    return;
  }
  // 일반 10진수로
  char tmp[16];
  i = 0;
  if (id == 0) tmp[i++] = '0';
  while (id > 0 && i < (int)sizeof(tmp)) {
    tmp[i++] = (char)('0' + (id % 10));
    id /= 10;
  }
  k = 0;
  while (i > 0 && k < outsz-1) {
    out[k++] = tmp[--i];
  }
  out[k] = 0;
}

// --- 초기화 (Early: 부트 중, FS 작업 금지) ---
void
cowfs_early_init(void)
{
  initlock(&cowlock, "cowlock");

  cow_ref = (ushort*)kalloc();
  if (!cow_ref) {
    // 메모리 부족 → 스냅샷만 끄고 커널은 계속 진행
    cowfs_enabled = 0;
    cowfs_broken  = 1;
    return;
  }

  memset(cow_ref, 0, PGSIZE);
  cow_nblk = 0;
  cowfs_enabled = 1;
  cowfs_broken  = 0;
}

// --- 마운트/동기화 (Late: 프로세스 컨텍스트 확보 후, iinit/initlog 이후) ---
void
cowfs_mount_after_boot(void)
{
  if (!cow_ref) {
    // early_init에서 이미 실패한 상태
    cowfs_enabled = 0;
    cowfs_broken  = 1;
    return;
  }

  cow_nblk = sb.size;
  if (cow_nblk * sizeof(ushort) > PGSIZE) {
    cprintf("cowfs: fs too big for cow_ref, snapshot disabled\n");
    cowfs_enabled = 0;
    cowfs_broken  = 1;
    return;
  }

  if (ensure_snapshot_dir() < 0) {
    cprintf("cowfs: cannot prepare /snapshot, snapshot disabled\n");
    cowfs_enabled = 0;
    cowfs_broken  = 1;
    return;
  }

  if (ensure_cowmap_file() < 0) {
    cprintf("cowfs: cannot open .cowmap, snapshot disabled\n");
    cowfs_enabled = 0;
    cowfs_broken  = 1;
    return;
  }

  cowfs_enabled = 1;
  cowfs_broken  = 0;
}

// /snapshot 디렉토리 없으면 생성
static int
ensure_snapshot_dir(void)
{
  struct inode *root = namei("/");
  if (!root) return -1;

  struct inode *sdir = namei("/snapshot");
  if (sdir) {
    iput(sdir);
    iput(root);
    return 0;
  }

  begin_op();                 // 트랜잭션 시작
  ilock(root);

  struct inode *ip = ialloc(root->dev, T_DIR);
  if (!ip) {
    iunlockput(root);
    end_op();
    return -1;
  }

  ilock(ip);
  ip->nlink = 2;
  iupdate(ip);
  if (dirlink(ip, ".", ip->inum) < 0) {
    iunlockput(ip);
    iunlockput(root);
    end_op();
    return -1;
  }
  if (dirlink(ip, "..", root->inum) < 0){
    iunlockput(ip);
    iunlockput(root);
    end_op();
    return -1;
  }
  iunlock(ip);

  if (dirlink(root, "snapshot", ip->inum) < 0) {
    iunlockput(root);
    iput(ip);
    end_op();
    return -1;
  }

  iunlockput(root);
  iput(ip);
  end_op();                   // 정상 종료
  return 0;
}

// /snapshot/.cowmap 생성/로드 (cow_ref[] ↔ 파일 동기화)
static int
ensure_cowmap_file(void)
{
  struct inode *ip = namei("/snapshot/.cowmap");
  int bytes = sb.size * sizeof(ushort);

  if (!ip) {
    // 파일이 없으면 생성하고 현재 cow_ref를 기록
    begin_op();
    struct inode *sdir = namei("/snapshot");
    if (!sdir) { end_op(); return -1; }
    ilock(sdir);
    struct inode *newi = ialloc(sdir->dev, T_FILE);
    if (!newi) { iunlockput(sdir); end_op(); return -1; }
    ilock(newi);
    newi->nlink = 1;
    iupdate(newi);
    if (dirlink(sdir, ".cowmap", newi->inum) < 0) { iunlockput(newi); iunlockput(sdir); end_op(); return -1; }
    iunlockput(sdir);
    if (bytes > 0) {
      if (writei(newi, (char*)cow_ref, 0, bytes) != bytes) { iunlockput(newi); end_op(); return -1; }
    }
    iunlockput(newi);
    end_op();
    return 0;
  }

  // 있으면 읽어서 메모리에 반영 (부팅 후 재동기화)
  ilock(ip);
  if (bytes > 0) {
    int r = readi(ip, (char*)cow_ref, 0, bytes);
    if (r < 0) { iunlockput(ip); return -1; }
    if (r < bytes) memset(((char*)cow_ref)+r, 0, bytes - r);
  }
  iunlockput(ip);
  return 0;
}

// cow_ref를 잠깐 복사해서 I/O와 분리하여 기록 (spinlock 홀드 시간 최소화)
void
cowfs_sync(void)
{
  int bytes = sb.size * sizeof(ushort);
  if (bytes <= 0 || bytes > PGSIZE)
    return;

  char *tmp = (char*)kalloc();
  if (!tmp)
    return;

  acquire(&cowlock);
  memmove(tmp, (char*)cow_ref, bytes);
  release(&cowlock);

  begin_op();
  struct inode *ip = namei("/snapshot/.cowmap");
  if (ip) {
    ilock(ip);
    (void)writei(ip, tmp, 0, bytes);
    iunlockput(ip);
  }
  end_op();

  kfree(tmp);
}

// refcount 헬퍼 (경계 검사 포함)
static void inc_block(uint b){ if (b < cow_nblk) cow_ref[b]++; }
static void dec_block(uint b){ if (b < cow_nblk && cow_ref[b] > 0) cow_ref[b]--; }

// src_dir의 엔트리를 dst_dir 밑으로 복제 (/snapshot, T_DEV 제외)
static void
clone_tree(struct inode *src_dir, struct inode *dst_dir)
{
  char name[DIRSIZ];
  struct dirent de;
  uint off = 0;

  while (readi(src_dir, (char*)&de, off, sizeof(de)) == sizeof(de)) {
    off += sizeof(de);
    if (de.inum == 0) continue;

    memmove(name, de.name, DIRSIZ);
    name[DIRSIZ-1] = 0;

    if (namecmp(name, ".") == 0 || namecmp(name, "..") == 0) continue;
    if (namecmp(name, "snapshot") == 0) continue;

    // child inode
    struct inode *child = iget(src_dir->dev, de.inum);
    ilock(child);
    short t = child->type;
    iunlock(child);

    if (t == T_DEV) { iput(child); continue; }

    // 항목 하나 복제
    clone_one(child, dst_dir, name);
    iput(child);

    // 큰 트리 복제 시 로그 초과를 막기 위해 항목 단위로 트랜잭션 분할
    txn_bump();
  }
}

// 파일이면 블록 공유 + ref 증가, 디렉토리면 재귀
static void
clone_one(struct inode *src, struct inode *dst_dir, char *name)
{
  if (src->type == T_DIR) {
    ilock(dst_dir);
    struct inode *di = ialloc(dst_dir->dev, T_DIR);
    ilock(di);
    di->nlink = 2;
    iupdate(di);
    dirlink(di, ".", di->inum);
    dirlink(di, "..", dst_dir->inum);
    iunlock(di);
    dirlink(dst_dir, name, di->inum);
    iunlock(dst_dir);

    clone_tree(src, di);
    iput(di);
    return;
  }

  if (src->type == T_FILE) {
    int i;
    uint vec[NDIRECT + 1 + NINDIRECT];
    int vc = 0;

    // 메타데이터 복제 (addrs[]를 공유)
    ilock(dst_dir);
    struct inode *fi = ialloc(dst_dir->dev, T_FILE);
    ilock(fi);
    fi->nlink = 1;
    fi->size  = src->size;

    ilock(src);
    for (i = 0; i < NDIRECT + 1; i++)
      fi->addrs[i] = src->addrs[i];
    iunlock(src);

    iupdate(fi);
    iunlock(fi);
    dirlink(dst_dir, name, fi->inum);
    iunlock(dst_dir);

    // 블록 목록 수집(I/O) → refcount 반영(짧은 락)
    vc = collect_blocks_to_vec(fi, vec, (int)(NDIRECT + 1 + NINDIRECT));

    acquire(&cowlock);
    for (i = 0; i < vc; i++)
      inc_block(vec[i]);
    release(&cowlock);

    iput(fi);
  }
}

// 루트(/)에서 snapshot 폴더 제외하고 엔트리 제거 
static void
purge_root_except_snapshot(void)
{
  struct inode *root = namei("/");
  struct dirent de, zero;
  char name[DIRSIZ];
  uint off = 0;

  memset(&zero, 0, sizeof(zero));

  while (readi(root, (char*)&de, off, sizeof(de)) == sizeof(de)) {
    if (de.inum != 0) {
      memmove(name, de.name, DIRSIZ); name[DIRSIZ-1] = 0;
      if (namecmp(name, ".") != 0 && namecmp(name, "..") != 0 && namecmp(name, "snapshot") != 0) {
        // 부모 엔트리만 0으로 
        writei(root, (char*)&zero, off, sizeof(zero));

        // 엔트리 하나 비울 때마다 트랜잭션 분할
        txn_bump();
      }
    }
    off += sizeof(de);
  }
}

// 라이브 블록 판정용 전역(중첩함수 회피)
static uint scan_target;
static int  scan_found;

static void
mark_if_target(uint bb)
{
  if (bb == scan_target) scan_found = 1;
}

static int
block_is_live_in_current_fs(uint b)
{
  struct inode *root = namei("/");
  scan_target = b;
  scan_found  = 0;
  scan_tree_blocks(root, "snapshot", mark_if_target);
  iput(root);
  return scan_found;
}

// 디렉토리 트리 순회: skipname 디렉토리는 건너뛰고 파일 블록에 on_live 콜백 호출
static void
scan_tree_blocks(struct inode *dir, char *skipname, void (*on_live)(uint))
{
  char name[DIRSIZ];
  struct dirent de;
  uint off = 0;

  ilock(dir);
  if (dir->type != T_DIR) { iunlock(dir); return; }
  iunlock(dir);

  while (readi(dir, (char*)&de, off, sizeof(de)) == sizeof(de)) {
    off += sizeof(de);
    if (de.inum == 0) continue;

    memmove(name, de.name, DIRSIZ); name[DIRSIZ-1] = 0;
    if (namecmp(name, ".") == 0 || namecmp(name, "..") == 0) continue;
    if (skipname && namecmp(name, skipname) == 0) continue;

    struct inode *ip = iget(dir->dev, de.inum);
    ilock(ip);
    short t = ip->type;
    iunlock(ip);

    if (t == T_DIR) {
      scan_tree_blocks(ip, 0, on_live);
    } else if (t == T_FILE) {
      uint i, n, ind;
      struct buf *bp;
      uint *a;

      ilock(ip);
      for (i = 0; i < NDIRECT; i++) if (ip->addrs[i]) on_live(ip->addrs[i]);
      ind = ip->addrs[NDIRECT];
      if (ind) {
        on_live(ind);
        n = (ip->size + BSIZE - 1) / BSIZE;
        if (n > NDIRECT) {
          bp = bread(ip->dev, ind);
          a  = (uint*)bp->data;
          for (i = 0; i < n - NDIRECT && i < NINDIRECT; i++) if (a[i]) on_live(a[i]);
          brelse(bp);
        }
      }
      iunlock(ip);
    }
    iput(ip);
  }
}

// --- 공개 API: 스냅샷 생성/삭제/롤백 ---

int
snapshot_create(void)
{
  int maxid = 0;
  struct inode *sdir, *root, *dst;
  struct dirent de;
  uint off = 0;
  char nm[DIRSIZ];
  int id;
  char idname[8];

  // 0) 스냅샷 기능 꺼져 있으면 바로 실패
  if (!cowfs_enabled)
    return -1;

  // 1) /snapshot 디렉토리 열기
  sdir = namei("/snapshot");
  if (!sdir)
    return -2;   // snapshot 디렉토리 자체가 없으면 에러

  // 2) /snapshot 아래를 스캔해서 "숫자로만 된 이름"의 최대값 찾기
  ilock(sdir);   // 읽기 전에 락 잡기 (예전 코드와 동일)
  while (readi(sdir, (char*)&de, off, sizeof(de)) == sizeof(de)) {
    off += sizeof(de);
    if (de.inum == 0)
      continue;

    memmove(nm, de.name, DIRSIZ);
    nm[DIRSIZ-1] = 0;

    if (namecmp(nm, ".") == 0 || namecmp(nm, "..") == 0)
      continue;
    if (namecmp(nm, ".cowmap") == 0)
      continue;

    int ok = 1, v = 0;
    for (int i = 0; nm[i] != 0; i++) {
      if (nm[i] < '0' || nm[i] > '9') { ok = 0; break; }
      v = v * 10 + (nm[i] - '0');
    }
    if (ok && v > maxid)
      maxid = v;
  }
  iunlock(sdir);

  // 3) 새 id = maxid + 1 (예전과 동일)
  id = maxid + 1;
  fmt_id(id, idname, sizeof(idname));  // "01", "02" 같은 문자열 생성

  // 4) "자원 프리체크" (우리가 새로 추가한 부분)
  int need_inodes = 0, need_blocks = 0;
  int free_inodes = 0, free_blocks = 0;

  estimate_need_resources(&need_inodes, &need_blocks);
  free_inodes = count_free_inodes();
  free_blocks = count_free_blocks();

  if (need_inodes > free_inodes || need_blocks > free_blocks) {
    cprintf("snapshot_create: no space (need_i=%d free_i=%d need_b=%d free_b=%d)\n",
            need_inodes, free_inodes, need_blocks, free_blocks);
    iput(sdir);        // sdir 참조 해제
    return -1;         // panic 대신 "실패"로만 처리
  }

  // 5) 루트(/)와 새 디렉토리 inode 준비 (예전 코드 그대로)
  root = namei("/");
  if (!root) {
    iput(sdir);
    return -3;
  }

  dst = ialloc(sdir->dev, T_DIR);
  if (!dst) {
    iput(root);
    iput(sdir);
    return -4;
  }

  // 6) 새 디렉토리 "." / ".." 세팅
  ilock(dst);
  dst->nlink = 2;
  iupdate(dst);
  dirlink(dst, ".", dst->inum);
  dirlink(dst, "..", sdir->inum);
  iunlock(dst);

  // 7) /snapshot/<idname> 엔트리 추가
  ilock(sdir);
  if (dirlink(sdir, idname, dst->inum) < 0) {
    iunlock(sdir);
    iput(dst);
    iput(root);
    iput(sdir);
    return -5;   // 이름 충돌 등
  }
  iunlock(sdir);

  // 8) 루트 트리를 새 디렉토리 밑으로 복제 (COW 기반)
  clone_tree(root, dst);

  // 9) 참조 정리
  iput(dst);
  iput(root);
  iput(sdir);

  return id;
}

// 스냅샷 삭제 (2-패스: refcount 감소 → 조건부 bfree)
int
snapshot_delete(int snap_id)
{
  char path[32];
  struct inode *dir, *sdir;
  struct dirent de;
  uint off;

  if (snap_id < 0) return -1;
  fmt_id(snap_id, path, sizeof(path));

  // "/snapshot/<id>"
  char full[40];
  safestrcpy(full, "/snapshot/", sizeof(full));
  safestrcpy(full + strlen(full), path, sizeof(full) - strlen(full));

  dir = namei(full);
  if (!dir) { return -1; }

  // PASS 1: 스냅샷 트리의 모든 파일 블록에 대해 refcount 감소
  scan_tree_blocks(dir, 0 /* skipname */, dec_ref_cb);

  // 부모(/snapshot)에서 엔트리 제거 (간단화)
  sdir = namei("/snapshot");
  if (sdir) {
    ilock(sdir);
    off = 0;
    while (readi(sdir, (char*)&de, off, sizeof(de)) == sizeof(de)) {
      if (de.inum && de.inum == dir->inum) {
        struct dirent zero;
        memset(&zero, 0, sizeof(zero));
        writei(sdir, (char*)&zero, off, sizeof(zero));
        break;
      }
      off += sizeof(de);
    }
    iunlockput(sdir);
  }

  // PASS 2: 다시 훑으면서 조건 만족 블록 해제
  g_freed_counter = 0;
  scan_tree_blocks(dir, 0 /* skipname */, free_if_zero_cb);

  iput(dir);
  return 0;
}

// 롤백 (루트 비우기/복원; 내부에서 엔트리마다 txn_bump)
int
snapshot_rollback(int snap_id)
{
  char idbuf[16], full[40];
  if (snap_id < 0) return -1;

  fmt_id(snap_id, idbuf, sizeof(idbuf));
  safestrcpy(full, "/snapshot/", sizeof(full));
  safestrcpy(full + strlen(full), idbuf, sizeof(full) - strlen(full));

  struct inode *snap = namei(full);
  if (!snap) { return -1; }

  purge_root_except_snapshot();

  struct inode *root = namei("/");
  clone_tree(snap, root);
  iput(root);
  iput(snap);

  return 0;
}

// inode의 데이터/간접블록을 out[]에 담아 반환
static int
collect_blocks_to_vec(struct inode *ip, uint *out, int max)
{
  int cnt = 0;
  uint i, n, ind;
  struct buf *bp;
  uint *a;

  ilock(ip);
  if (ip->type != T_FILE) {
    iunlock(ip);
    return 0;
  }

  for (i = 0; i < NDIRECT && cnt < max; i++)
    if (ip->addrs[i]) out[cnt++] = ip->addrs[i];

  ind = ip->addrs[NDIRECT];
  if (ind && cnt < max) out[cnt++] = ind;

  n = (ip->size + BSIZE - 1) / BSIZE;
  if (n > NDIRECT && ind) {
    bp = bread(ip->dev, ind);
    a  = (uint*)bp->data;
    for (i = 0; i < n - NDIRECT && i < NINDIRECT && cnt < max; i++)
      if (a[i]) out[cnt++] = a[i];
    brelse(bp);
  }

  iunlock(ip);
  return cnt;
}

// 트랜잭션 분할 유틸 (락/슬립락/버퍼락이 해제된 시점에서만 호출!)
static inline void
txn_bump(void)
{
  end_op();    // 지금까지의 변경 커밋
  begin_op();  // 다음 묶음 시작
}

// [PASS 1] 참조수 감소 콜백
static void
dec_ref_cb(uint b)
{
  acquire(&cowlock);
  dec_block(b);
  release(&cowlock);
}

// [PASS 2] 해제 콜백: ref==0 && live 아님 && 비트맵상 할당 → bfree
static void
free_if_zero_cb(uint b)
{
  int zero = 0;

  acquire(&cowlock);
  if (b < cow_nblk && cow_ref[b] == 0)
    zero = 1;
  release(&cowlock);

  if (!zero)
    return;

  if (!block_is_live_in_current_fs(b)) {
    if (is_block_allocated(b)) {
      bfree(ROOTDEV, b);
      g_freed_counter++;
      if ((g_freed_counter & 31) == 0) {
        txn_bump(); // 로그 분할 (너무 큰 커밋 방지)
      }
    }
  }
}


// 비트맵에서 블록이 '할당'되어 있는지 확인
static int
is_block_allocated(uint b)
{
  if (b >= sb.size)
    return 0;

  uint bmap_bn = BBLOCK(b, sb);   // fs.h 매크로
  struct buf *bp = bread(ROOTDEV, bmap_bn);

  int bi = b % BPB;               // 비트 인덱스
  int m  = 1 << (bi % 8);
  int allocated = (bp->data[bi/8] & m) != 0;

  brelse(bp);
  return allocated;
}

