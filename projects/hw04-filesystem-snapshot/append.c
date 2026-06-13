// 파일 끝(EOF)로 이동한 뒤 인자로 받은 문자열을 그대로 이어쓰기
// 사용법: append <filename> <string>
//
// 구현 요점
// - open을 O_RDWR|O_CREATE로 열어 쓰기 가능한 파일을 확보
// - read로 1바이트씩 끝까지 읽어 파일 오프셋을 EOF로 이동
//   (xv6에는 lseek이 없으므로 이 방식으로 끝으로 감)
// - write로 문자열을 이어서 기록

#include "types.h"
#include "stat.h"
#include "user.h"
#include "fcntl.h"

int
main(int argc, char *argv[])
{
  int fd;
  char b[1]; // EOF로 이동하기 위한 더미 버퍼

  if(argc != 3){
    printf(2, "Usage: append filename string\n");
    exit();
  }

  // 읽기/쓰기로 열고, 없으면 생성
  fd = open(argv[1], O_RDWR | O_CREATE);
  if(fd < 0){
    printf(2, "append: cannot open %s\n", argv[1]);
    exit();
  }

  // EOF까지 읽어서 파일 오프셋을 끝으로 이동
  // (read가 0을 반환하면 EOF)
  while(read(fd, b, 1) == 1)
    ; // do nothing

  // 문자열 이어쓰기
  if(write(fd, argv[2], strlen(argv[2])) < 0){
    printf(2, "append: write failed\n");
    close(fd);
    exit();
  }

  close(fd);
  exit();
}

