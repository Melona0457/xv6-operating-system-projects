// memstress.c
// 목적: 지정한 개수의 페이지를 sbrk로 확보하고, 일정 시간(ticks) 동안 유지하여
//       물리 프레임 테이블이 채워지는 모습을 관찰한다.
// 옵션:
//   -n pages   : 확보할 페이지 개수 (기본 31; memtest가 전달하는 값과 동일)
//   -t ticks   : 유지할 ticks 시간 (기본 500; memtest가 전달하는 값과 동일)
//   -w         : 확보 직후 각 페이지의 첫 바이트를 실제로 쓰기(터치)하여
//                지연 할당을 방지하고 실제 물리 프레임을 잡도록 유도
//
// 출력은 한 줄 단위로 버퍼를 만들어 write(1, ...)로 한 번에 내보내
// 콘솔 인터리빙을 줄인다.

#include "types.h"
#include "stat.h"
#include "user.h"
#include "fcntl.h"

static void usage(void){
  printf(1, "usage: memstress [-n pages] [-t ticks] [-w]\n");
  exit();
}

// 간단한 문자열/정수 -> 버퍼 접착 유틸
static void append_str(char *buf, int *len, const char *s){
  while(*s) buf[(*len)++] = *s++;
}
static void append_ch(char *buf, int *len, char c){ buf[(*len)++] = c; }
static void append_uint(char *buf, int *len, uint x){
  char tmp[16]; int i=0;
  do { tmp[i++] = '0' + (x % 10); x/=10; } while(x);
  while(i--) buf[(*len)++] = tmp[i];
}
static void append_int(char *buf, int *len, int x){
  if(x<0){ append_ch(buf,len,'-'); x=-x; }
  append_uint(buf,len,(uint)x);
}

int main(int argc, char *argv[])
{
  int pages = 31;        // 기본값 (memtest가 -n 31을 넘겨줌)
  int hold_ticks = 500;  // 기본값 (memtest가 -t 500을 넘겨줌)
  int do_write = 0;      // -w 사용 시 1

  // 옵션 파싱
  for (int i=1;i<argc;i++){
    if (argv[i][0] != '-') usage();
    if (argv[i][1]=='n' && argv[i][2]==0){
      if (i+1>=argc) usage();
      int v=atoi(argv[++i]); if(v>0) pages=v;
    } else if (argv[i][1]=='t' && argv[i][2]==0){
      if (i+1>=argc) usage();
      int v=atoi(argv[++i]); if(v>0) hold_ticks=v;
    } else if (argv[i][1]=='w' && argv[i][2]==0){
      do_write=1;
    } else {
      usage();
    }
  }

  // 시작 라인을 한 방에 출력
  {
    char line[128]; int L=0;
    append_str(line,&L,"[memstress] pid=");
    append_int(line,&L,getpid());
    append_str(line,&L," pages=");
    append_int(line,&L,pages);
    append_str(line,&L," hold=");
    append_int(line,&L,hold_ticks);
    append_str(line,&L," ticks write=");
    append_int(line,&L,do_write);
    append_ch(line,&L,'\n');
    write(1, line, L);
  }

  // sbrk로 pages * PGSIZE 바이트 확보
  int inc = pages * 4096;
  char *base = sbrk(inc);
  if (base == (char*)-1) {
    char line[64]; int L=0;
    append_str(line,&L,"[memstress] sbrk failed\n");
    write(1, line, L);
    exit();
  }

  // -w 옵션이면 각 페이지의 첫 바이트를 터치하여 실제 프레임 확보를 유도
  if (do_write) {
    for (int p = 0; p < pages; p++) base[p*4096] = (char)(p & 0xff);
  }

  // 지정 ticks 동안 유지
  sleep(hold_ticks);

  // 종료 라인을 한 방에 출력
  {
    char line[40]; int L=0;
    append_str(line,&L,"[memstress] pid=");
    append_int(line,&L,getpid());
    append_str(line,&L," done\n");
    write(1, line, L);
  }
  exit();
}

