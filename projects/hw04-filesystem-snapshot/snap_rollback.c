// 지정한 스냅샷 id 상태로 루트 파일 시스템을 되돌림
// 사용법: snap_rollback <id>

#include "types.h"
#include "user.h"

int
main(int argc, char *argv[]){
  if(argc != 2){
    printf(1, "usage: snap_rollback <id>\n");
    exit();
  }
  int id = atoi(argv[1]);
  int r = snapshot_rollback(id);
  if(r < 0)
    printf(1, "snap_rollback: failed\n");
  exit();
}

