# 1.2.1-dev 검증 보고서

## 실행 결과

| 검증 | 결과 |
| --- | --- |
| `bash tests/run.sh` | PASS: C++ 정책, JavaScript 문법 및 기존 Node SSE/REST 테스트 |
| C++11, -Wall -Wextra -Werror -pedantic | PASS |
| AddressSanitizer + UndefinedBehaviorSanitizer | PASS (호스트의 ptrace 제약으로 LeakSanitizer만 비활성화) |
| Node SSE/REST 모의 | PASS: snapshot, stale REST, relay, fallback, reconnect, ON/OFF order, heartbeat timeout, no SSE, HTTP conflict detail |
| 실제 ESP8266 컴파일, Flash 크기, buildfs | 미실행: PlatformIO 및 ESP8266 툴체인이 설치되어 있지 않으며 pip 설치 시도도 패키지 미확보로 실패 |
| 실물 통합 및 하드웨어 검증 | 미실행 |

`tests/policies.cpp`는 실제 펌웨어의 RequestPolicy.h, ConfigPolicy.h, JsonBudget.h를 호출합니다. ArduinoJson은 할당자 인터페이스만 호스트 스텁으로 사용하며 LittleFS는 파일 map으로 모의합니다. 따라서 실제 ESPAsyncWebServer 콜백 수명, LittleFS의 원자적 교체, ArduinoJson 파싱 및 Xtensa 빌드를 검증한 것이 아닙니다.

## 재현 방법

```sh
bash tests/run.sh
pio run -e esp01_1m
pio run -e esp01_1m -t buildfs
```

Windows에서는 Node 테스트를 직접 실행할 수 있으며 C++ 정책 테스트는 Git Bash/WSL 또는 C++11 컴파일러 환경의 실행 스크립트를 사용합니다.

## 장치 승인 기준

반드시 부하를 분리한 상태로 작업합니다. 측정 결과를 기록하고 합격하기 전 실제 부하에 적용하지 않습니다.

| ID | 절차 | 기대 결과 |
| --- | --- | --- |
| D01 | 부팅, 리셋, UART 업로드 구간 GPIO3 파형 및 접점 관측 | 의도한 초기화 정책 및 부팅 전 오동작 여부 확인 |
| D02 | 일반 큐 포화 중 OFF, 예약 ON 3개 또는 늦게 이어지는 이전 ON 본문 | OFF 우선, 이전 ON 409, 출력 재활성화 없음 |
| D03 | OFF 접수 직후 TCP 끊기, 반복 OFF, 새 ON | 첫 OFF 실행, 추가 OFF 503 가능, 처리 후 명시적 ON 정상 |
| D04 | 일반 본문, 릴레이 전용 본문 동시 수신과 중도 종료/8초 만료 | 과부하 503, 4096 초과 413, bodyBytes 회수 및 Heap 회복 |
| D05 | 올바르지 않은 인증/Origin/Content-Type/JSON | 적절한 HTTP 오류, 출력 변동 없음 |
| D06 | ON 상태에서 OFF/ON 부팅 모드에서 RESTORE로 변경하고 재부팅 | 저장 당시 상태 복원 |
| D07 | 인칭 ON 중 인칭 해제 + RESTORE 설정 후 재부팅 | OFF 유지 |
| D08 | RESTORE에서 ON/OFF 직후 정상 reboot, 저장 실패 모의 | 재부팅 직전 논리 상태 복원; 실패 시 재부팅 취소 및 OFF |
| D09 | 초기화 백업 삭제/rename 실패, 전원 차단 주입 | 실패 응답 및 기존 기본 설정 유지 또는 부팅 복구, 성공 시 기본 설정 및 웹 파일 유지 |
| D10 | 2개 SSE, 3번째 탭, 비밀번호 변경 및 재연결 | 상태 동기화 및 스트림 제한, 기존 스트림 종료 |
| D11 | 100ms/1초/1시간 인칭 및 Wi-Fi/Flash 동시 부하 | 실제 펄스 폭, 최악 OFF 응답 지연 기록 및 사용 요건 판단 |
| D12 | 24~72시간 반복 제어/설정/Wi-Fi 검색 | Heap, maxFreeBlock, bodyBytes, queuedRequests 추세 및 재부팅 확인 |
| D13 | UART 로그 확인, 기존 설정 API/backup 검사 | 비밀번호 로그 없음, 비밀번호 공개 API 응답에서 제외 |
| D14 | 빌드 크기와 LittleFS 이미지, 1MB 실물 업로드 전 검토 | 보드 설정 한계 이내의 이미지 크기 확인 |

호스트 시험만으로 장치 안전성을 보증할 수 없습니다. OFF는 소프트웨어 요청이며 기계적 비상 정지나 독립적인 안전 회로를 대체하지 않습니다.
