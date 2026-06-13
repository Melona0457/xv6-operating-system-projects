#include "types.h"
#include "stat.h"
#include "user.h"

int main(int argc, char *argv[]) {
	//hello_number 시스템 콜에 인자 5를 전달하여 호출
	//커널은 Hello, xv6! Your number is 5를 출력하고 5 * 2 = 10을 반환
	int res = hello_number(5);
	printf(1, "hello_number(5) returned %d\n", res);

	//hello_number 시스템 콜에 인자 -7을 전달하여 호출
	//커널은 Hello, xv6! Your number is -7을 출력하고 -7 * 2 = -14를 반환
	int res2 = hello_number(-7);
	printf(1, "hello_number(-7) returned %d\n", res2);
	exit();
}
