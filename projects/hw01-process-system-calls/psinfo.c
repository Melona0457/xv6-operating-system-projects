#include "types.h"
#include "stat.h"
#include "user.h"

//정수 형태의 프로세스 상태 값을 사람이 읽을 수 있는 문자열로 변환해주는 헬퍼 함수
static char* s2str(int s) {
	switch(s) {
		case 0: return "UNUSED"; //사용되지 않음
		case 1: return "EMBRYO"; //생성 중
		case 2: return "SLEEPING"; //대기 상태
		case 3: return "RUNNABLE"; //실행 가능
		case 4: return "RUNNING"; //실행 중
		case 5: return "ZOMBIE"; //좀비 상태
	} return "UNKNOWN"; 
}

int main(int argc, char *argv[]) 
	{
    struct procinfo info;
    int pid;

    // 인자가 없으면 자신의 pid를 사용, 있으면 첫 번째 인자를 pid로 사용
    if (argc < 2) {
        pid = getpid();
    } else {
        pid = atoi(argv[1]);
    }

    // get_procinfo 시스템 콜을 호출하여 pid에 해당하는 프로세스 정보 가져옴
    if(get_procinfo(pid, &info) == 0){
        printf(1, "PID=%d PPID=%d STATE=%s SZ=%d NAME=%s\n",
               info.pid, info.ppid, s2str(info.state), info.sz, info.name);
    } else {
        printf(1, "psinfo: failed (pid=%d)\n", pid);
    }

    exit();
}
