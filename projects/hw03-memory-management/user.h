#ifndef PTE_P
#define PTE_P 0x001
#endif
#ifndef PTE_W
#define PTE_W 0x002
#endif
#ifndef PTE_U
#define PTE_U 0x004
#endif

struct stat;
struct rtcdate;

// system calls
int fork(void);
int exit(void) __attribute__((noreturn));
int wait(void);
int pipe(int*);
int write(int, const void*, int);
int read(int, void*, int);
int close(int);
int kill(int);
int exec(char*, char**);
int open(const char*, int);
int mknod(const char*, short, short);
int unlink(const char*);
int fstat(int fd, struct stat*);
int link(const char*, const char*);
int mkdir(const char*);
int chdir(const char*);
int dup(int);
int getpid(void);
char* sbrk(int);
int sleep(int);
int uptime(void);

// ulib.c
int stat(const char*, struct stat*);
char* strcpy(char*, const char*);
void *memmove(void*, const void*, int);
char* strchr(const char*, char c);
int strcmp(const char*, const char*);
void printf(int, const char*, ...);
char* gets(char*, int max);
uint strlen(const char*);
void* memset(void*, int, uint);
void* malloc(uint);
void free(void*);
int atoi(const char*);


//설계3
struct physframe_info {
  uint frame_index;
  int  allocated;
  int  pid;
  uint start_tick;
};

#define PFNNUM 60000

struct pvref {      // pfind 결과 1건
  uint pid;         // 매핑 주체 PID
  uint va_page;     // 가상 페이지(하위 12비트 0)
  uint flags;       // PTE 권한 스냅샷
};

struct tlbstat {
  uint hits;
  uint misses;
};

// 시나리오 결과 구조체: 커널에서 한 번에 채워서 돌려준다.
struct memdiag_res {
  uint va;

  uint hits_before;
  uint misses_before;

  // vtop 1회차
  uint pa1;
  uint fl1;
  int  hit1;   // 1=HIT, 0=MISS, -1=실패

  // vtop 2회차 (mode&1 이면 수행)
  uint pa2;
  uint fl2;
  int  hit2;   // 1=HIT, 0=MISS, -1=미수행/실패

  uint hits_after;
  uint misses_after;

  // pfind 결과 (mode&4 이면 수행)
  uint pfind_pa;   // 조회한 물리 페이지(페이지 경계)
  int  pfind_total;
  int  pfind_shown;  // out.refs[]에 실린 개수(최대 8)

  struct pvref refs[8]; // (pid, va_page, flags)
};

int vtop(void *va, uint *pa_out, uint *flags_out);
int phys2virt(uint pa_page, struct pvref *out, int max); // C(2) pfind용
int tlbstat(struct tlbstat *out);                       // C(3) 통계 확인
int dump_physmem_info(void *addr, int max_entries);
int memdiag(uint va, int mode, uint pfind_pa, struct memdiag_res *out);
int pgprot_set(void *va, uint set_mask, uint clear_mask);
int dupmap(void *src_va, void *dst_va, int make_ro);

