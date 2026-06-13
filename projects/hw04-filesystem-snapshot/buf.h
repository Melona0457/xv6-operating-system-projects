#ifndef BUF_H
#define BUF_H

#include "sleeplock.h"   // sleeplock 사용
#include "fs.h"          // BSIZE 사용

// 변경: 구조체 정의를 헤더로 이동
// 이유: 여러 파일에서 struct buf를 참조하므로 중복 정의를 피함
struct buf {
  int flags;
  uint dev;
  uint blockno;
  struct sleeplock lock;
  uint refcnt;
  struct buf *prev;   // LRU 연결
  struct buf *next;
  struct buf *qnext;  // 디스크 큐
  uchar data[BSIZE];
};

// 변경: 매크로도 함께 이동 (외부 파일에서 필요)
#define B_VALID 0x2   // 디스크에서 읽혀온 상태
#define B_DIRTY 0x4   // 디스크에 써야 하는 상태

#endif // BUF_H

