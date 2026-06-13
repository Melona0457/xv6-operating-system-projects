#ifndef FILE_H
#define FILE_H

#include "sleeplock.h"   // [추가] struct sleeplock 사용
#include "fs.h"          // [추가] NDIRECT, BSIZE 등 매크로/타입 사용

// 열린 파일을 나타내는 구조
struct file {
  enum { FD_NONE, FD_PIPE, FD_INODE } type;
  int ref;            // 참조 수
  char readable;      // 읽기 가능 여부
  char writable;      // 쓰기 가능 여부
  struct pipe *pipe;  // 파이프일 때
  struct inode *ip;   // 아이노드 파일일 때
  uint off;           // 파일 오프셋
};

// 메모리 상의 아이노드
struct inode {
  uint dev;                 // 디바이스 번호
  uint inum;                // 아이노드 번호
  int ref;                  // 참조 수
  struct sleeplock lock;    // 아래 필드 보호
  int valid;                // 디스크에서 읽혀왔는지 여부

  short type;               // 디스크 아이노드의 타입 복사본
  short major;
  short minor;
  short nlink;
  uint size;
  uint addrs[NDIRECT+1];    // 직접 12개 + 간접 1개
};

// 디바이스 드라이버 점프 테이블
struct devsw {
  int (*read)(struct inode*, char*, int);
  int (*write)(struct inode*, char*, int);
};

extern struct devsw devsw[];

#define CONSOLE 1

#endif // FILE_H

