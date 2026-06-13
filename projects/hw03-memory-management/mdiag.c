// mdiag.c — 설계 C(소프트 TLB, IPT, 일관성) 검증용 원샷 리포트 도구
// 사용법: mdiag [va(hex or dec)]
// 동작:
//   1) memdiag(va, MODE_VTOPX2 | MODE_PFIND) -> sw_vtop, STLB 히트 패턴, IPT 역참조 확인
//   2) memdiag(va, MODE_FLUSH | MODE_VTOPX2) -> flush 후 MISS->HIT 패턴 확인

#include "types.h"
#include "stat.h"
#include "user.h"

#define MODE_VTOPX2 1   // vtop 두 번(1st/2nd)
#define MODE_FLUSH  2   // stlb_flush_pid + ipt 재구축
#define MODE_PFIND  4   // pfind(ipt 역조회)

// 간단한 16진/10진 파서 (xv6에는 표준 strtol이 없으므로 직접 구현)
static uint parse_uint(const char *s){
  uint v = 0; int base = 10;
  if(s && s[0]=='0' && (s[1]=='x' || s[1]=='X')) { base = 16; s += 2; }
  for(; s && *s; s++){
    int d;
    if('0'<=*s && *s<='9') d = *s - '0';
    else if('a'<=*s && *s<='f') d = *s - 'a' + 10;
    else if('A'<=*s && *s<='F') d = *s - 'A' + 10;
    else break;
    v = v*base + d;
  }
  return v;
}

// IPT 역참조 출력 보조
static void print_refs(const struct memdiag_res *r){
  for(int i=0;i<r->pfind_shown;i++){
    // user.h의 struct pvref 사용 (pid, va_page, flags)
    printf(1, "    [%d] pid=%d va_page=0x%x flags=0x%x\n",
           i, r->refs[i].pid, r->refs[i].va_page, r->refs[i].flags);
  }
  if(r->pfind_total > r->pfind_shown){
    printf(1, "    (truncated.. total=%d shown=%d)\n",
           r->pfind_total, r->pfind_shown);
  }
}

int
main(int argc, char **argv)
{
  uint va = (argc >= 2) ? parse_uint(argv[1]) : 0;

  struct memdiag_res r1, r2;

  // 1차: vtop 두 번(+pfind) -> C-(1)(2)(3) 점검
  if (memdiag(va, MODE_VTOPX2 | MODE_PFIND, 0, &r1) < 0) {
    printf(1, "mdiag#1 failed\n");
    exit();
  }
  // 2차: flush 후 vtop 두 번 -> C-(4) 점검
  if (memdiag(va, MODE_FLUSH | MODE_VTOPX2, 0, &r2) < 0) {
    printf(1, "mdiag#2 failed\n");
    exit();
  }

  // ===== 리포트 =====
  printf(1, "== 설계 C 기능 검증 리포트 ==\n");
  printf(1, "대상 VA: 0x%x\n\n", r1.va);

  // (1) sw_vtop 동작 여부: pa가 0이 아니고 PTE_P가 켜져 있어야 함
  int sw_ok = (r1.pa1 != 0) && ((r1.fl1 & 0x1) != 0); // PTE_P 체크
  printf(1, "1) 소프트웨어 페이지 워커(sw_vtop)\n");
  printf(1, "   - vtop#1: pa=0x%x flags=0x%x (%s)\n",
         r1.pa1, r1.fl1, (r1.hit1==1?"HIT":(r1.hit1==0?"MISS":"ERR")));
  printf(1, "   - 판정: %s (pa 유효 & PTE_P 세트)\n\n", sw_ok? "[PASS]" : "[FAIL]");

  // (2) IPT 역조회 결과: 해당 pa_page에 대한 역참조가 최소 1개 이상이면 OK
  int ipt_ok = (r1.pfind_total >= 1);
  printf(1, "2) 역페이지 테이블(IPT)\n");
  printf(1, "   - pfind: pa_page=0x%x -> total=%d shown=%d\n",
         r1.pfind_pa, r1.pfind_total, r1.pfind_shown);
  print_refs(&r1);
  printf(1, "   - 판정: %s (해당 물리페이지의 역참조가 %s)\n\n",
         ipt_ok? "[PASS]" : "[FAIL]", ipt_ok? "존재함" : "없음");

  // (3) SW TLB: 첫 vtop은 MISS, 두번째는 HIT 패턴을 기대
  int tlb_hits_inc   = (r1.hits_after   == r1.hits_before   + 1);
  int tlb_misses_inc = (r1.misses_after == r1.misses_before + 1);
  int tlb_pattern_ok = (r1.hit1==0 && r1.hit2==1); // MISS->HIT
  int tlb_ok = tlb_pattern_ok && tlb_hits_inc && tlb_misses_inc;
  printf(1, "3) SW 기반 TLB\n");
  printf(1, "   - vtop 패턴: 1st=%s, 2nd=%s (기대: MISS -> HIT)\n",
         (r1.hit1? "HIT":"MISS"), (r1.hit2? "HIT":"MISS"));
  printf(1, "   - 통계: hits %d->%d, misses %d->%d\n",
         r1.hits_before, r1.hits_after, r1.misses_before, r1.misses_after);
  printf(1, "   - 판정: %s (MISS->HIT & 각각 +1)\n\n", tlb_ok? "[PASS]":"[FAIL]");

  // (4) Consistency: flush 직후 vtop은 MISS가 나와야 함
  int flush_ok = (r2.hit1==0);
  printf(1, "4) 일관성(Consistency)\n");
  printf(1, "   - flush 후 vtop#1: %s (기대: MISS)\n", (r2.hit1? "HIT":"MISS"));
  printf(1, "   - flush 후 vtop#2: %s (기대: HIT)\n",  (r2.hit2? "HIT":"MISS"));
  printf(1, "   - 판정: %s (flush -> STLB 비움 확인)\n\n", flush_ok? "[PASS]":"[FAIL]");

  // (5) COW 시나리오 안내(별도 cowdemo와 함께 사용)
  printf(1, "5) COW 시나리오\n");
  printf(1, "   - cowdemo를 --bg로 띄우고 pfind/kill로 변경 전후 상태를 확인하세요.\n");

  int pass_all = sw_ok && ipt_ok && tlb_ok && flush_ok;
  printf(1, "== 종합 판정: %s ==\n\n", pass_all? "[PASS] 모든 필수 항목 충족" : "[CHECK] 일부 항목 재확인 필요");

  exit();
}

