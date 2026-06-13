// 현재 파일 시스템 상태를 /snapshot/<id>로 스냅샷 생성
// 성공 시 생성된 스냅샷 id를 출력

#include "types.h"
#include "user.h"

int main(void){
  int id = snapshot_create();
  if(id < 0) {
    printf(1, "snap_create: failed\n");
  } else {
    printf(1, "snapshot id = %d\n", id);
  }
  exit();
}

