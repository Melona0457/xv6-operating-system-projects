// 테스트용 파일을 만들고 512바이트 블록 12개 + "hello\n"을 기록
// 사용법: mk_test_file <filename>
//
// 구현 요점
// - xv6의 파일 시스템 블록 크기는 512B(BSIZE)
// - 각 블록의 buf[0]에 '0'~'9' 문자로 구분자만 기록해
//   블록 순서를 눈으로 확인할 수 있게 함
// - 마지막에 "hello\n" 꼬리를 붙여 파일 끝 영역도 확인

#include "types.h"
#include "stat.h"
#include "user.h"
#include "fcntl.h"

int
main(int argc, char *argv[])
{
  int fd, i;
  char buf[512];

  if(argc < 2){
    printf(1, "need argv[1]\n");
    exit();
  }

  // 쓰기 전용 + 없으면 생성
  fd = open(argv[1], O_CREATE | O_WRONLY);
  if(fd < 0){
    printf(1, "open error for %s\n", argv[1]);
    exit();
  }

  // 512바이트 버퍼를 0으로 초기화
  for(i = 0; i < 512; i++)
    buf[i] = 0;

  // 12개의 512B 블록 기록 (buf[0]으로 블록 식별 문자 표시)
  for(i = 0; i < 12; i++){
    buf[0] = '0' + (i % 10);
    if(write(fd, buf, 512) != 512){
      printf(1, "write error\n");
      close(fd);
      exit();
    }
  }

  // 꼬리 데이터 추가 (직접 읽어 검사하기 쉽게)
  if(write(fd, "hello\n", 6) != 6){
    printf(1, "write error (tail)\n");
    close(fd);
    exit();
  }

  close(fd);
  exit();
}

