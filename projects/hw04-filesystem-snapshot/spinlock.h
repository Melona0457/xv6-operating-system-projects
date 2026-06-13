#ifndef SPINLOCK_H   // [add] 헤더 가드 추가
#define SPINLOCK_H

// Mutual exclusion lock.
struct spinlock {
  uint locked;       // Is the lock held?

  // For debugging:
  char *name;        // Name of lock.
  struct cpu *cpu;   // The cpu holding the lock.
  uint pcs[10];      // The call stack (program counters) that locked the lock. [change] 주석 표현 정리
};

#endif // SPINLOCK_H   // [add] 헤더 가드 종료

