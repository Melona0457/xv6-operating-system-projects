// vtop.c
// 목적: 주어진 VA를 커널 제공 vtop() 시스템콜로 변환하여
//       (PA, PTE flags)와 STLB hit/miss 여부를 확인한다.
// 옵션:
//   --twice : vtop을 두 번 연속 호출하여 MISS -> HIT 패턴 확인
//   --step  : 각 단계 사이 Enter 대기
// 인자:
//   [va]    : 변환할 가상주소(없으면 기본으로 &main을 사용)

#include "types.h"
#include "stat.h"
#include "user.h"

// 간단한 16진/10진 파서
static uint parse_uint(const char *s){
  uint v=0, base=10;
  if(s[0]=='0' && (s[1]=='x'||s[1]=='X')) { base=16; s+=2; }
  for(; *s; s++){
    int d;
    if(*s>='0'&&*s<='9') d=*s-'0';
    else if(*s>='a'&&*s<='f') d=*s-'a'+10;
    else if(*s>='A'&&*s<='F') d=*s-'A'+10;
    else break;
    v=v*base+d;
  }
  return v;
}

static void wait_enter(int on){
  if(!on) return;
  printf(1,"[vtop] press <Enter> to continue...\n");
  char buf[2]; gets(buf, sizeof(buf));
}

int main(int argc, char **argv){
  int twice=0, step=0;
  void *va = 0;

  // 옵션/인자 파싱
  for (int i=1;i<argc;i++){
    if(!strcmp(argv[i],"--twice")) twice=1;
    else if(!strcmp(argv[i],"--step")) step=1;
    else va=(void*)parse_uint(argv[i]);
  }
  // va가 없으면 함수 main의 주소를 기본값으로 사용
  if(!va){ extern int main(int,char**); va = (void*)&main; }

  struct tlbstat sb, sa;
  uint pa, fl;

  // 1회차
  tlbstat(&sb);
  if (vtop(va, &pa, &fl) < 0) {
    printf(1,"vtop failed (va=0x%x)\n",(uint)va);
    exit();
  }
  tlbstat(&sa);
  int hit1 = (sa.hits > sb.hits);
  printf(1, "VA=0x%x -> PA=0x%x flags=0x%x %s\n",
         (uint)va, pa, fl & 0x1FF, hit1 ? "(HIT)" : "(MISS)");
  wait_enter(step);

  // 2회차(옵션)
  if (twice){
    tlbstat(&sb);
    if (vtop(va, &pa, &fl) < 0) {
      printf(1,"vtop failed(2)\n");
      exit();
    }
    tlbstat(&sa);
    int hit2 = (sa.hits > sb.hits);
    printf(1, "VA=0x%x -> PA=0x%x flags=0x%x %s\n",
           (uint)va, pa, fl & 0x1FF, hit2 ? "(HIT)" : "(MISS)");
    wait_enter(step);
  }
  exit();
}

