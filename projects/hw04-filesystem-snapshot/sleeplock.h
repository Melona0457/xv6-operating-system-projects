#ifndef SLEEPLOCK_H     // [add] 헤더 가드 시작
#define SLEEPLOCK_H

#include "spinlock.h"   // [add] 내부에서 spinlock 사용

// Long-term locks for processes
struct sleeplock {
  uint locked;        // Is the lock held?
  struct spinlock lk; // spinlock protecting this sleep lock
  // For debugging:
  char *name;         // Name of lock.
  int pid;            // Process holding lock
};

#endif // SLEEPLOCK_H    // [add] 헤더 가드 종료

