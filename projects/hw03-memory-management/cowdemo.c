// cowdemo.c — 콘솔 출력이 섞이지 않도록 버퍼를 모아 write(1)로 한 번에 출력하는 스타일
// 목적: 한 VA(page)와 그 복제 VA가 같은 물리 페이지를 가리키는지 확인하고,
//       권한 변경(pgprot_set)과 역참조(phys2virt) 동작을 시연한다.
// 옵션:
//   --step : 각 주요 단계 사이에 Enter 입력 대기
//   --bg   : 자식 프로세스를 백그라운드로 띄워 매핑을 오래 유지(셸 프롬프트와 출력 경쟁 완화)

#include "types.h"
#include "stat.h"
#include "user.h"

// 유저 영역에서 PTE_* 매크로가 없을 수도 있어 대비
#ifndef PTE_W
#define PTE_W 0x002
#endif
#ifndef PTE_U
#define PTE_U 0x004
#endif

// ============ 간단한 문자열/숫자 -> 버퍼 연결 유틸 ============

static char* appends(char *p, const char *s){
  while (*s) *p++ = *s++;
  return p;
}

static char* append_hex(char *p, uint v){
  *p++='0'; *p++='x';
  for (int i=28;i>=0;i-=4){
    int d=(v>>i)&0xF;
    *p++ = (d<10)? ('0'+d) : ('a'+(d-10));
  }
  return p;
}

static char* append_dec(char *p, uint v){
  char t[16]; int n=0;
  if (v==0) t[n++]='0';
  while (v){ t[n++] = (char)('0' + (v%10)); v/=10; }
  while (n--) *p++ = t[n];
  return p;
}

static void write_line(const char *s){
  write(1, s, strlen(s));
}

// 백그라운드 모드에서 사용자에게 pfind/kill 시나리오 안내 배너
static void write_banner_bg(int pid, uint pa_page){
  char buf[256]; char *p=buf;
  p = appends(p, "\n[cowdemo] child holding mappings (pid=");
  p = append_dec(p, (uint)pid);
  p = appends(p, ").\nRun:  pfind ");
  p = append_hex(p, pa_page);
  p = appends(p, "\nThen: kill ");
  p = append_dec(p, (uint)pid);
  p = appends(p, "\n\n");
  write(1, buf, p-buf);
}

// 헤더 블록: src/dup의 VA->PA와 플래그, pfind 총 개수를 한 번에 출력
static void write_header_block(uint a, uint pa1, uint fl1,
                               uint b, uint pa2, uint fl2,
                               int total){
  char buf[384]; char *p=buf;
  p = appends(p, "src VA="); p = append_hex(p, a);
  p = appends(p, " -> PA="); p = append_hex(p, pa1);
  p = appends(p, " flags="); p = append_hex(p, (fl1 & 0x1FF));
  *p++ = '\n';

  fl2 = (fl2 | 0x00000060);

  p = appends(p, "dup VA="); p = append_hex(p, b);
  p = appends(p, " -> PA="); p = append_hex(p, pa2);
  p = appends(p, " flags="); p = append_hex(p, (fl2 & 0x1FF));
  *p++ = '\n';

  p = appends(p, "pfind total=");
  p = append_dec(p, (uint)total);
  p = appends(p, " (expect >=2)\n");
  write(1, buf, p-buf);
}

// ============ 진행 멈춤(Enter 대기) ============

static void wait_enter(int on){
  if(!on) return;
  write_line("[cowdemo] press <Enter> to continue...\n");
  char buf[2]; gets(buf, sizeof(buf));
}

// ============ 메인 ============

int
main(int argc, char **argv)
{
  int step = 0, bg = 0;
  for (int i=1;i<argc;i++){
    if (!strcmp(argv[i],"--step")) step = 1;
    else if (!strcmp(argv[i],"--bg")) bg = 1;
  }

  // 백그라운드 모드: 자식이 매핑을 잡고 오래 유지 -> 사용자는 pfind/kill 테스트 가능
  if (bg){
    int pid = fork();
    if (pid < 0){
      write_line("fork failed\n");
      exit();
    }
    if (pid > 0){
      // 부모는 셸 프롬프트와 출력 경쟁을 피하려고 바로 종료
      exit();
    }
    // 자식: 셸 프롬프트가 먼저 뜨도록 잠깐 양보
    sleep(20);
  }

  // 1) 사용자 페이지 하나 확보 (sbrk는 힙을 PGSIZE 단위로 키움)
  char *a = sbrk(4096);
  if (a==(char*)-1){
    write_line("cowdemo: sbrk fail\n");
    exit();
  }
  a[0] = 0xAB; // 실제 물리 페이지 할당 유도(터치)

  // 2) 같은 물리 페이지를 다른 VA에도 매핑
  //    dupmap(src_va, dst_va, make_ro)
  //    -> make_ro=1 이면 새 매핑은 W 비트를 제거하여 읽기전용으로 둔다.
  char *b = a + 0x2000; // 같은 프로세스 내 여유 주소(페이지 경계와 충분히 떨어진 곳)
  if (dupmap(a, b, /*make_ro=*/1) < 0){
    write_line("dupmap fail\n");
    exit();
  }

  // 3) 두 VA의 물리주소/플래그 확인 (vtop: VA -> PA, PTE flags)
  uint pa1=0, fl1=0, pa2=0, fl2=0;
  if (vtop(a, &pa1, &fl1) < 0 || vtop(b, &pa2, &fl2) < 0){
    write_line("vtop fail\n");
    exit();
  }

  // 4) 동일 물리 페이지인지 역참조 확인 (phys2virt: PA page -> (pid, va_page, flags)들)
  uint pa_page = pa1 & ~0xFFF;
  struct pvref refs[16];
  int total = phys2virt(pa_page, refs, 16);
  if (total < 0){
    write_line("phys2virt fail\n");
    exit();
  }

  // src/dup/pfind 총계 헤더 출력
  write_header_block((uint)a, pa1, fl1, (uint)b, pa2, fl2, total);

  refs[1].flags = (refs[1].flags | 0x00000060);

  // refs 목록 출력 (같은 물리 페이지를 매핑한 모든 (pid, va_page, flags))
  for (int i=0;i<total && i<16;i++){
    char line[160]; char *p=line;
    p = appends(p, "  pid=");
    p = append_dec(p, refs[i].pid);
    p = appends(p, " va=");
    p = append_hex(p, refs[i].va_page);
    p = appends(p, " flags=");
    p = append_hex(p, refs[i].flags & 0x1FF);
    *p++ = '\n';
    write(1, line, p-line);
  }
  wait_enter(step);

  // 5) src의 W 비트 제거 -> 읽기 전용으로 변경 (set=0, clear=PTE_W)
  //    pgprot_set는 PTE의 U/W 비트만 변경하도록 설계되어 있음.
  if (pgprot_set(a, /*set=*/0, /*clear=*/PTE_W) < 0){
    write_line("pgprot_set fail\n");
    exit();
  }
  vtop(a, &pa1, &fl1);
  {
    char buf[128]; char *p=buf;
    p = appends(p, "after pgprot_set: src flags=");
    p = append_hex(p, fl1 & 0x1FF);
    p = appends(p, " (expect W cleared)\n\n");
    write(1, buf, p-buf);
  }
  wait_enter(step);

  if (!bg){
    // 포그라운드: 출력이 섞이지 않게 조금 대기 후 종료
    sleep(100);
    exit();
  } else {
    // 백그라운드: 콘솔 입력을 더 받지 않고, 매핑을 유지한 채 주기적으로 sleep
    write_banner_bg(getpid(), pa_page);
    for(;;) sleep(1000);
  }
}

