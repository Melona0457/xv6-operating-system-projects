// 지정 파일의 직접 블록/간접 블록 주소를 출력하여
// 파일 시스템 레이아웃을 눈으로 확인하는 유틸리티
//
// 동작 개요
// 1) fblocks(path, a, NDIRECT+1)로 직접 블록들과 단일 간접 포인터를 받아옴
// 2) a[0..NDIRECT-1]는 직접 블록 번호, a[NDIRECT]는 단일 간접 블록의 블록 번호
// 3) 간접 블록이 존재하면 findirect로 일부 간접 데이터 블록 주소를 덤프
//
// 주의
// - fs 구조체 상수(NDIRECT, NINDIRECT)를 사용하므로 fs.h가 필요
// - MAXIND로 간접 블록 출력 개수를 제한(너무 많이 찍히는 것 방지)

#include "types.h"
#include "stat.h"
#include "user.h"
#include "fcntl.h"
#include "fs.h"    // NDIRECT, NINDIRECT

#define MAXIND 16   // 간접 데이터 블록은 확인 편의상 16개만 출력

int
main(int argc, char *argv[])
{
  if(argc != 2){
    printf(1, "usage: print_addr <filename>\n");
    exit();
  }

  // a[0..NDIRECT-1] = direct, a[NDIRECT] = single indirect pointer
  uint a[NDIRECT + 1];
  int n = fblocks(argv[1], a, NDIRECT + 1);
  if(n < 0){
    printf(1, "print_addr: fblocks failed\n");
    exit();
  }

  // 직접 블록 주소 출력
  for(int i = 0; i < NDIRECT && i < n; i++){
    if(a[i])
      printf(1, "addr[%d] : %x\n", i, a[i]);
  }

  // 간접 포인터 + 일부 간접 데이터 블록 주소 출력
  if(n > NDIRECT && a[NDIRECT]){
    printf(1, "addr[%d] : %x (INDIRECT POINTER)\n", NDIRECT, a[NDIRECT]);

    uint arr[MAXIND];
    int m = findirect(a[NDIRECT], arr, MAXIND);
    if(m > 0){
      for(int j = 0; j < m; j++){
        if(arr[j])
          printf(1, "addr[%d] -> [%d] (bn : %d) : %x\n",
                 NDIRECT, j, NDIRECT + j, arr[j]);
      }
    }
  }

  exit();
}

