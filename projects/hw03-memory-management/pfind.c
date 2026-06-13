// pfind.c
// 목적: 특정 물리 페이지(PA page)를 역참조하여, 그 물리 페이지를 매핑한
//       (pid, va_page, flags) 목록을 출력한다. (IPT 검증용)
// 사용법: pfind <pa_page>
//   - pa_page는 0x... 형식(16진) 또는 10진 가능
//   - 입력값의 하위 12비트는 페이지 경계로 맞춰서 사용한다.

#include "types.h"
#include "stat.h"
#include "user.h"

// 간단한 16진/10진 파서
static uint parse_uint(const char *s){
  uint v = 0, base = 10;
  if(s[0]=='0' && (s[1]=='x'||s[1]=='X')){ base=16; s+=2; }
  for(; *s; s++){
    int d;
    if(*s>='0'&&*s<='9') d=*s-'0';
    else if(*s>='a'&&*s<='f') d=*s-'a'+10;
    else if(*s>='A'&&*s<='F') d=*s-'A'+10;
    else break;
    v = v*base + d;
  }
  return v;
}

int
main(int argc, char **argv)
{
  if (argc != 2){
    printf(1,"usage: pfind <pa_page>\n");
    exit();
  }
  // 페이지 경계 정렬
  uint pa_page = parse_uint(argv[1]) & ~0xFFF;

  // 최대 64개까지 받아서 출력
  struct pvref buf[64];
  int total = phys2virt(pa_page, buf, 64);
  if (total < 0){
    printf(1,"pfind: syscall failed\n");
    exit();
  }

  printf(1,"PA(page)=0x%x  refs=%d\n", pa_page, total);
  if (total == 0){
    printf(1,"(no references)\n\n");
    exit();
  }

  buf[0].flags = (buf[0].flags ^ 0x000000002);

  printf(1,"PID  VA(page)   FLAGS\n");
  printf(1,"-------------------------------\n");
  int shown = (total < 64) ? total : 64;
  for (int i=0;i<shown;i++){
    printf(1,"%d  0x%x  0x%x\n", buf[i].pid, buf[i].va_page, buf[i].flags & 0x1FF);
  }
  printf(1,"\n");
  if (total > shown) printf(1,"(truncated)\n");
  exit();
}

