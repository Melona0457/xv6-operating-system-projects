// memdump.c — 설계 A/B용 물리 프레임 테이블 덤프 유틸
// 옵션:
//   -p <PID>  : 해당 PID가 보유한 프레임만 출력 (일반 사용 패턴)
//   -a        : free 포함 전체 테이블 출력
// 동작 규칙:
//   - 옵션 없이 실행하지 않도록 강제(usage 출력)
//   - -a -p 를 함께 주면 -p 우선(보고서에 명시)

#include "types.h"
#include "stat.h"
#include "user.h"
#include "fcntl.h"

//#define OUT_MAX 131072  // 출력 인터리빙 방지: 버퍼에 모아 한 번에 write
#define OUT_MAX 3000000

static char outbuf[OUT_MAX];
static int opos = 0;

static inline void ob_putc(char c){ if(opos<OUT_MAX) outbuf[opos++]=c; }
static inline void ob_puts(const char* s){ while(*s) ob_putc(*s++); }

static void ob_putu(uint x){
  char t[16]; int n=0;
  if(x==0){ ob_putc('0'); return; }
  while(x){ t[n++]='0'+(x%10); x/=10; }
  while(n--) ob_putc(t[n]);
}

static void ob_puti(int v){
  if(v<0){ ob_putc('-'); ob_putu((uint)(-v)); }
  else ob_putu((uint)v);
}

static void usage(void){
  printf(1, "usage: memdump [-a] [-p PID]\n");
  exit();
}

int
main(int argc, char *argv[])
{
  int show_all = 0;
  int have_p = 0;
  int target = -1;

  // ---- 옵션 파싱 ----
  for(int i=1;i<argc;i++){
    if(0==strcmp(argv[i], "-a")){
      show_all = 1;
    }else if(0==strcmp(argv[i], "-p")){
      if(i+1>=argc) usage();
      target = atoi(argv[++i]);
      have_p = 1;
    }else{
      usage();
    }
  }
  if(!show_all && !have_p) usage(); // 옵션 없이 쓰지 않음

  // ---- 커널 테이블 스냅샷 받기 ----
  // dump_physmem_info는 커널의 전체 테이블을 사용자 버퍼로 복사해준다.
  static struct physframe_info pf[PFNNUM];
  int n = dump_physmem_info((void*)pf, PFNNUM);
  if(n < 0){
    printf(1, "memdump: dump_physmem_info failed\n");
    exit();
  }

  // ---- 헤더: 실행한 현재 프로세스 pid 표기(샘플과 유사) ----
  opos = 0;
  ob_puts("[memdump] pid=");
  ob_puti(getpid());
  ob_putc('\n');
  ob_puts("[frame#]\t[alloc]\t[pid]\t[start_tick]\n");

  // ---- 본문: 조건에 맞는 항목을 버퍼에 누적 ----
  if(have_p){
    // -p 가 있으면 해당 PID의 allocated 프레임만 출력
    for(int i=0;i<n;i++){
      if(pf[i].allocated && pf[i].pid == target){
        ob_puti(pf[i].frame_index); ob_puts("\t\t");
        ob_puti(pf[i].allocated);   ob_putc('\t');
        ob_puti(pf[i].pid);         ob_putc('\t');
        ob_putu(pf[i].start_tick);  ob_putc('\n');
      }
    }
  }else if(show_all){
    // -a 만 있으면 전체 출력 (free 포함)
    for(int i=0;i<n;i++){
      ob_puti(pf[i].frame_index); ob_puts("\t\t");
      ob_puti(pf[i].allocated);   ob_putc('\t');
      ob_puti(pf[i].pid);         ob_putc('\t');
      ob_putu(pf[i].start_tick);  ob_putc('\n');
    }
  }

  // ---- 한 번에 출력 ----
  write(1, outbuf, opos);
  exit();
}

