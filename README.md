# ESP-01S Relay 1.2.1-dev

ESP8266의 GPIO3 릴레이를 REST로 제어하고 SSE로 대시보드를 동기화합니다. ESPAsyncWebServer 3.12.1, ESPAsyncTCP 2.0.0, ArduinoJson 7.4.3을 사용합니다.

## 빌드 및 설치

1. 1MB Flash와 GPIO3 개조 여부를 확인합니다. 부하를 분리하고 실물 검증 전까지 연결하지 마십시오.
2. 프로젝트 루트에서 아래 명령을 실행합니다. 아래 명령은 장치에 쓰지 않습니다.

```powershell
pio run -e esp01_1m
pio run -e esp01_1m -t buildfs
node tests/events.cjs
```

Linux/macOS 또는 Git Bash에서 호스트 C++ 정책 테스트도 실행할 수 있습니다. C++ 컴파일러와 Node.js가 필요합니다.

```bash
bash tests/run.sh
```

3. 펌웨어와 웹 파일을 함께 갱신하는 것을 권장합니다. 1.2.0-dev의 웹 파일은 REST/SSE 경로와 기존 응답 형식이 유지되어 호환될 것으로 예상되지만, 실물 확인은 필요합니다. **uploadfs는 기존 설정과 비밀번호를 덮어씁니다.** 먼저 웹 UI에서 설정을 백업하고 백업에 제외되는 비밀번호는 별도로 준비합니다. 아래 COM7은 예시입니다.

```powershell
pio run -e esp01_1m -t upload --upload-port COM7
pio run -e esp01_1m -t uploadfs --upload-port COM7
pio device monitor --port COM7 --baud 115200
```

4. 초기 AP는 ESP01S-칩ID, 비밀번호는 `esp01s-test`입니다. http://192.168.4.1/ 에서 기본 계정 `admin` / `admin`으로 접속한 뒤 AP와 관리자 비밀번호를 변경합니다.
5. 네트워크 설정에서 공유기 정보를 입력합니다. 비밀번호 공란은 기존 값 유지입니다. AP 설정 변경은 응답 후 약 750ms 뒤 적용합니다.
6. 시스템 탭의 HTTP 관리자 비밀번호 변경에서 현재 비밀번호와 새 비밀번호를 입력합니다. 새 비밀번호는 공백 없는 ASCII 4~32자이며, 저장 후 `admin`과 새 비밀번호로 다시 로그인합니다.

## REST 및 SSE

기존 REST 경로와 메서드를 유지합니다. 조회는 GET /api/status, /api/relay, /api/config, /api/wifi/status, /api/wifi/scan, /api/system/info를 사용합니다. 변경은 POST /api/relay, /api/system/reboot, /api/system/reset 또는 PUT /api/config, /api/system/admin-password를 사용합니다.

- GET /api/events는 동일 출처의 Basic 인증을 거친 EventSource 연결입니다. 최대 2개 스트림과 연결당 최대 4개 대기 메시지를 설정했습니다.
- 최초 연결과 재접속 시 snapshot을 보내며, relay, wifi, configChanged, scanComplete 이벤트도 GET /api/status와 같은 전체 상태를 담습니다. 인칭 재시작과 자동 OFF는 relay로 전달합니다. 동시 변경은 한 메시지로 합쳐질 수 있으며 이력은 보존하지 않습니다.
- 상태 변화가 없으면 15초마다 heartbeat로 전체 상태를 보정합니다. 브라우저는 가동 시간과 인칭 남은 시간을 자체 계산하며 실제 OFF는 장치 상태로 확인합니다.
- 오류 또는 35초 무응답 시 스트림을 닫고 5초마다 REST로 상태를 조회합니다. 15초마다 SSE 연결을 다시 시도합니다. EventSource 미지원 환경은 REST로 동작합니다.
- 일반 REST 요청과 ON은 최대 3개 FIFO로 처리하며, 인증·검증을 마친 OFF에는 독립된 1개 슬롯을 제공합니다. OFF는 다음 메인 루프 처리에서 가장 먼저 실행됩니다. OFF 접수 이전에 본문 수신을 시작한 ON 및 대기 중인 ON은 409(ON superseded by OFF)로 무효화합니다. OFF 대기 중 새로운 ON도 409로 거부하며 OFF 처리 완료 후 새 ON은 허용합니다.
- OFF가 이미 대기하면 추가 OFF에는 503(OFF already pending)을 반환하지만 첫 OFF는 취소되지 않습니다. 접수 완료된 OFF는 요청 연결이 끊어져도 실행됩니다. 다른 일반 요청은 큐가 가득 차면 503을 반환하며 명령은 자동 재전송하지 않습니다. 아직 수신되지 않은 네트워크 요청의 순서나 긴급 정지의 실시간 응답은 보장하지 않습니다.
- 동일 탭에서 ON 직후 OFF 요청은 기존대로 ON 응답 또는 타임아웃 이후 전송합니다. 다른 탭 또는 클라이언트의 OFF는 서버의 독립 슬롯을 사용합니다.
- 시스템 정보의 streams, freeHeap, maxFreeBlock, heapFragmentation 및 새 bodyBytes(본문 버퍼 할당 합계), queuedRequests(대기 요청 수)로 메모리 사용과 포화 상태를 점검합니다.

## 정책 및 제한
- 릴레이는 GPIO3(UART0 RX)의 Active Low 출력으로 제어합니다. 정상 동작에서는 UART TX로 로그만 출력합니다. UART 업로드 중에는 GPIO3에서 릴레이 입력을 분리하고, 정상 부팅 전에 FTDI TX도 GPIO3에서 분리합니다. 부트로더 구간의 릴레이 동작은 실물에서 확인해야 합니다.
- 인칭 활성/비활성 전환 시 OFF, 실행 중 시간 변경은 다음 ON부터 적용합니다. RESTORE 상태는 일반 ON/OFF 후 2초 지연 저장하므로 갑작스러운 전원 차단 시 오차가 있습니다. RESTORE 설정 저장 시 실제 출력 상태를 즉시 저장합니다(인칭 전환 시 OFF). 정상 재부팅은 물리 출력 OFF 후 재부팅 직전의 논리 상태를 먼저 저장하며, 저장 실패 시 재부팅을 취소합니다. 재부팅 저장 중 OFF가 접수되면 재부팅을 취소합니다.
- Wi-Fi 검색은 비동기입니다. 완료 이벤트 또는 2초 간격 조회로 결과를 자동 표시합니다. 캐시는 30초이며 최대 24개입니다.
- AP는 STA 연결 상태와 관계없이 활성화합니다. AP 시작에 실패하면 1초 간격으로 재시도하며, 이전 설정이나 백업의 AP 활성화 값은 무시합니다.
- 관리자 인증은 내부 설정에 비밀번호를 저장하는 HTTP Basic 방식입니다. 웹에서 변경하려면 현재 비밀번호를 입력해야 합니다. HTTP는 암호화되지 않습니다. 1.2.1-dev부터 HTTP/AP 비밀번호를 시리얼에 출력하지 않습니다. LittleFS 내 비밀번호는 평문이며 과거 버전 로그나 저장 백업은 별도로 보호해야 합니다. 신뢰 가능한 내부망에서만 사용하십시오.
- JSON 본문 및 UI 복원 파일은 4,096바이트 이하로 제한합니다. Content-Length와 application/json이 필요하며 청크 전송은 지원하지 않습니다. 본문 버퍼는 공용 최대 4,096바이트 1개와 릴레이 전용 최대 256바이트 2개(큰 릴레이 본문은 공용 슬롯)를 분리합니다. NUL 포함 최대 4,611바이트이며 수신/보류 시작 후 8초 경과, 연결 종료 또는 파싱 시 반환합니다. 포화 시 503, 길이 초과 시 413입니다. ArduinoJson 입력 파싱 할당은 문서당 최대 8KiB(자체 헤더 포함)로 제한합니다. TCP 및 응답 버퍼, 설정 복사 등 전체 힙을 보장하지 않습니다.
- LittleFS 자동 포맷 금지. 파일 누락 또는 마운트 실패 시 안전 모드(ON 거부) 및 최소 복구 페이지. 복구는 UART 업로드를 사용합니다. 설정 초기화는 웹 파일을 유지합니다. 검증된 임시 파일을 만들어 기존 백업 삭제에 성공한 뒤 LittleFS rename으로 설정을 교체합니다. 백업만 정상인 경우에는 먼저 복구해야 합니다. 커밋 전 실패 시 RAM/기존 기본 설정을 유지하되, 백업이 이미 삭제되었을 수 있습니다. 실패해도 릴레이는 OFF로 유지되며 이전 ON 대기 요청은 별도의 OFF 명령으로 무효화해야 합니다. 저장 복구 실패 시 안전 모드로 전환합니다.
- 설정 스키마 v1만 지원하며 이전 autoOff 설정 마이그레이션은 미구현입니다. 확장 toggle/connect/disconnect API는 미구현입니다.
- OFF 전용 슬롯도 TCP 연결 또는 릴레이 본문 슬롯 포화, Flash 작업, 재부팅 상태 등의 제약을 받습니다. 안전 회로나 비상 정지 회로를 대체하지 않습니다. 100ms 동작 정확도와 최악 OFF 지연은 실측해야 합니다.

## 시험 체크리스트

- [x] Node 모의 SSE/REST 전환 및 명령 순서 시험 (1.2.1-dev)
- [x] 호스트 C++ OFF 접수 정책, FIFO, 본문 버퍼, 타임아웃, RESTORE 계산, 초기화 실패 모의 및 JSON 할당 제한 시험
- [ ] 1.2.1-dev ESP8266 펌웨어 및 LittleFS 재빌드 (제작 환경에 PlatformIO/ESP8266 툴체인 없음)
- [ ] 두 탭에서 릴레이 상태 동기화, 세 번째 탭의 REST 전환과 스트림 복귀
- [ ] 비밀번호 변경 시 스트림 종료와 재인증, AP 단절 및 재접속 후 최신 상태 확인
- [ ] 실행 중 힙 여유 및 인칭 펄스 폭 측정

- [ ] T-01~T-06: 부팅 OFF, STA 장애/AP, 재접속, 저장/복구, 파일 장애
- [ ] T-07~T-10: 인증/잘못된 JSON, 설정 파일 차단, 초기화, 장시간 반복
- [ ] T-11~T-12: 100ms/1초/1시간, restart/ignore, OFF, Wi-Fi 단절, 재부팅, millis wrap
- [ ] T-13~T-15: 4개 UI 탭, 동시 요청, CSRF, 백업/복원, 배포


## 1.2.1-dev 변경 및 추가 실물 검증

자세한 변경 내역과 검증 결과는 [CHANGELOG.md](CHANGELOG.md), [TEST_REPORT.md](TEST_REPORT.md)를 참조하십시오.

- [ ] 일반 FIFO 3개 포화에서 OFF 접수 및 오래된 ON 409, OFF 완료 직후 새 ON 허용
- [ ] 부분 본문 수신 중 OFF, OFF 접수 후 연결 단절, 잘못된 인증/JSON, 느린 업로드 및 동시 본문 포화 시 반환 확인
- [ ] RESTORE 전환 즉시 재부팅, 인칭 전환 OFF, 재부팅 직전 ON/OFF 저장 및 저장 실패 시 재부팅 취소
- [ ] 초기화 임시 파일 쓰기/검증 실패, 백업 삭제 실패, rename 실패 및 각 단계에서 전원 중단 후 RAM·Flash/부팅 상태 확인
- [ ] GPIO3 전원 인가·리셋·UART 업로드 순간의 파형, 실제 릴레이 접점과 안전 모드 확인 (부하 분리)
- [ ] 2개 SSE 연결 유지, 세 번째 연결 REST 전환, 비밀번호 변경 시 SSE 종료 및 재인증
- [ ] 24~72시간 여러 탭/동시 요청과 Wi-Fi 검색 반복, freeHeap/maxFreeBlock/bodyBytes 및 최악 OFF 지연 추적
