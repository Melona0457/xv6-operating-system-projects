// 지정한 스냅샷 id를 삭제
// 사용법: snap_delete <id>

#include "types.h"
#include "user.h"

int main(int argc, char *argv[]){
  if(argc != 2){
    printf(1, "usage: snap_delete <id>\n");
    exit();
  }
  int id = atoi(argv[1]);
  int r = snapshot_delete(id);
  if(r < 0)
    printf(1, "snap_delete: failed\n");
  exit();
}

