// memtest.c
// 목적: memstress 두 개를 순차로 띄우고, 각각에 대해 memdump -p <pid>를 호출해
//       특정 PID가 점유 중인 물리 프레임 목록을 확인한다.
// 흐름(대략):
//   1) memstress A 실행 -> 조금 대기
//   2) memstress B 실행 -> 조금 대기
//   3) memdump -p <pidA>
//   4) memdump -p <pidB>
//   5) 네 자식(wait x4) 종료 대기
//   6) memdump -p <pidB> (이미 종료됐다면 출력 없음이 정상)
//
// 주의: xv6에서는 실제 PID 값과 주석의 "~=" 예시는 다를 수 있다.

#include "types.h"
#include "stat.h"
#include "user.h"

// uint를 10진 문자열로 변환 (간단 유틸)
static void u32_to_dec(uint v, char *out)
{
  char t[16];
  int n=0;
  do { t[n++]='0'+(v%10); v/=10; } while(v);
  for(int i=0;i<n;i++) out[i]=t[n-1-i];
  out[n]=0;
}

int
main(int argc, char *argv[])
{
  int pid, pid2, pid3, pid4, pid5;

  // memstress (pid ~= a)
  pid = fork();
  if(pid < 0){
    printf(1, "fork failed\n");
    exit();
  }
  if(pid == 0){
    char *args[] = { "memstress", "-n", "31", "-t", "500", 0 };
    exec("memstress", args);
    printf(1, "exec memstress failed\n");
    exit();
  }
  sleep(100); // 조금 대기하여 프레임이 채워지게 함

  // memstress (pid ~= b)
  pid2 = fork();
  if(pid2 < 0){
    printf(1, "fork failed\n");
    exit();
  }
  if(pid2 == 0){
    char *args2[] = { "memstress", "-n", "31", "-t", "500", 0 };
    exec("memstress", args2);
    printf(1, "exec memstress failed\n");
    exit();
  }
  sleep(100);

  // memdump -p pid
  pid3 = fork();
  if(pid3 < 0){
    printf(1, "fork failed\n");
    exit();
  }
  if(pid3 == 0){
    char pbuf1[16]; u32_to_dec((uint)pid, pbuf1);
    char *args3[] = { "memdump", "-p", pbuf1, 0 };
    exec("memdump", args3);
    printf(1, "exec memdump failed\n");
    exit();
  }
  sleep(100);

  // memdump -p pid2
  pid4 = fork();
  if(pid4 < 0){
    printf(1, "fork failed\n");
    exit();
  }
  if(pid4 == 0){
    char pbuf2[16]; u32_to_dec((uint)pid2, pbuf2);
    char *args4[] = { "memdump", "-p", pbuf2, 0 };
    exec("memdump", args4);
    printf(1, "exec memdump failed\n");
    exit();
  }

  // 두 memstress, 두 memdump 종료 대기
  wait();
  wait();
  wait();
  wait();

  sleep(100);

  // 이미 종료된 pid2에 대해 다시 memdump 시도 -> 정상이라면 출력이 없거나 매우 적음
  pid5 = fork();
  if(pid5 < 0){
    printf(1, "fork failed\n");
    exit();
  }
  if(pid5 == 0){
    char pbuf3[16]; u32_to_dec((uint)pid2, pbuf3);
    char *args5[] = { "memdump", "-p", pbuf3, 0 };
    exec("memdump", args5);
    printf(1, "exec memdump failed\n");
    exit();
  }
  wait();

  exit();
}

