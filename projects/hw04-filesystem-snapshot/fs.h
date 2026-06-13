#ifndef FS_H
#define FS_H

// 디스크 상의 파일시스템 포맷
// 커널과 유저 프로그램이 함께 사용한다.

#define ROOTINO 1  // 루트 i-number
#define BSIZE 512  // 블록 크기 (filewrite에서 BSIZE 참조)

// 디스크 레이아웃:
// [ boot block | super block | log | inode blocks | free bit map | data blocks ]
// mkfs가 superblock을 채우고 초기 파일시스템을 만든다.
struct superblock {
  uint size;         // 전체 블록 수
  uint nblocks;      // 데이터 블록 수
  uint ninodes;      // 아이노드 수
  uint nlog;         // 로그 블록 수
  uint logstart;     // 로그 시작 블록 번호
  uint inodestart;   // 아이노드 영역 시작 블록 번호
  uint bmapstart;    // 비트맵 시작 블록 번호
};

#define NDIRECT   12
#define NINDIRECT (BSIZE / sizeof(uint))
#define MAXFILE   (NDIRECT + NINDIRECT)  // 최대 데이터 블록 수

// 디스크 아이노드 구조
struct dinode {
  short type;              // 타입
  short major;             // T_DEV일 때 주 번호
  short minor;             // T_DEV일 때 부 번호
  short nlink;             // 링크 개수
  uint  size;              // 파일 크기(바이트)
  uint  addrs[NDIRECT+1];  // 데이터 블록 주소 (12 + 간접 1)
};

// 블록 당 아이노드 개수
#define IPB           (BSIZE / sizeof(struct dinode))

// 아이노드 i가 들어있는 블록 번호
#define IBLOCK(i, sb) ((i) / IPB + sb.inodestart)

// 블록 당 비트맵 비트 수
#define BPB           (BSIZE*8)

// 데이터 블록 b의 비트가 들어있는 비트맵 블록 번호
#define BBLOCK(b, sb) (b/BPB + sb.bmapstart)

// 디렉터리는 dirent들의 배열
#define DIRSIZ 14

struct dirent {
  ushort inum;
  char name[DIRSIZ];
};

#endif // FS_H

