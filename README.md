# xv6 Operating System Projects

> xv6 커널을 직접 수정하며 시스템 콜, 스케줄링, 메모리 관리, 파일 시스템 기능을 구현한 운영체제 실습 모음입니다.

## Portfolio Focus

이 저장소는 완성형 애플리케이션보다 **운영체제 내부 호출 경로를 읽고 필요한 지점을 함께 수정하는 능력**을 보여주기 위해 정리했습니다. 사용자 프로그램, 시스템 콜 테이블, 커널 함수, 커널 자료구조가 어떻게 연결되는지 과제별 변경 파일 중심으로 확인할 수 있습니다.

## Projects

| Folder | Topic | What I Implemented |
| --- | --- | --- |
| `projects/hw01-process-system-calls` | Process / syscall basics | 프로세스 정보 조회용 시스템 콜과 사용자 프로그램 추가 |
| `projects/hw02-scheduler-debugging` | Scheduler instrumentation | 스케줄러 동작 확인을 위한 커널 수정 및 테스트 흐름 구성 |
| `projects/hw03-memory-management` | Virtual memory | 메모리 상태 조회, inverted page table, COW 관련 실험 코드 정리 |
| `projects/hw04-filesystem-snapshot` | File system snapshot | 스냅샷 생성, 삭제, 롤백을 위한 파일 시스템 계층 수정 |

## Technical Highlights

- `syscall.h`, `syscall.c`, `sysproc.c`, `usys.S`, `user.h`를 함께 수정하며 xv6 시스템 콜 등록 흐름을 구현했습니다.
- `proc.c`, `vm.c`, `kalloc.c` 등 커널 내부 자료구조를 추적해 프로세스와 메모리 상태를 조회했습니다.
- 파일 시스템 과제에서는 `fs.c`, `file.c`, `sysfile.c`, `snapshot.c`를 중심으로 snapshot 관련 동작을 연결했습니다.
- 커널 코드와 사용자 테스트 프로그램을 함께 정리해 기능의 진입점과 검증 지점을 같이 볼 수 있게 했습니다.

## Repository Structure

```text
projects/
  hw01-process-system-calls/
  hw02-scheduler-debugging/
  hw03-memory-management/
  hw04-filesystem-snapshot/
```

각 폴더는 과제별로 수정한 xv6 소스 파일과 사용자 테스트 프로그램을 포함합니다. 원본 xv6 전체 코드가 아니라 **변경 파일 중심의 공개 포트폴리오 버전**입니다.

## How to Run

이 저장소만으로는 단독 빌드하지 않고, xv6 베이스 코드에 과제별 파일을 반영해 실행합니다.

```bash
cd projects/hw01-process-system-calls
make
```

실제 실행에는 xv6 빌드 환경과 QEMU 설정이 필요합니다.

## Public Release Notes

- 공식 답안, 과제 명세, 보고서, 빌드 산출물은 포함하지 않았습니다.
- 공개용으로 개인 식별 정보와 제출 파일명을 제거했습니다.
- 과제별 전체 diff가 아니라 핵심 구현 파일만 보관했습니다.

## Retrospective

가장 어려웠던 부분은 기능 하나를 추가할 때 수정 지점이 한 파일에 머물지 않는다는 점이었습니다. 시스템 콜 하나도 사용자 wrapper, syscall number, dispatch table, 커널 구현을 모두 통과해야 했고, 이 경험 덕분에 OS 코드를 기능 단위가 아니라 **호출 경로 단위로 읽는 습관**을 얻었습니다.
