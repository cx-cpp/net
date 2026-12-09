# bench/

itda를 다른 라이브러리와 비교하는 서버, 부하 생성기, 측정 스크립트입니다. 방법과 결과는 [벤치마크 문서](../benchmarks/README.md)와 [결과](../benchmarks/results.md)에 있고, 배경은 [learn/08](../learn/08-benchmarking.md)입니다.

## 파일

| 파일 | 내용 |
|---|---|
| `run.py` | 전체 빌드 → 측정 → 원본 JSON 저장 → `docs/benchmarks/results.md` 생성 |
| `CMakeLists.txt` | C++ 서버 5개 빌드 (itda는 `add_subdirectory(..)`로 가져옴). Boost와 Drogon이 필요 |
| `cpp/itda_http.cpp`, `cpp/itda_echo.cpp` | itda 서버. 예제와 같은 구조에 포트를 `argv[1]`로 받음 |
| `cpp/beast_http.cpp` | Boost.Beast 코루틴 HTTP 서버 |
| `threads.py` | 멀티스레드 비교(HTTP와 TCP echo). 서버를 스레드 1~3개(echo는 1~2개)로 돌려 `docs/benchmarks/threads.md`를 생성. `run.py`의 부하 스크립트와 측정 함수를 가져다 씀. 종류마다 부하 생성기 vCPU가 다름(HTTP 3~5, echo 2~5) |
| `investigate.py` | 한 서버가 다른 서버보다 왜 빠른지 가르는 도구. 서버를 vCPU 0에 고정해 요청당 사용자/커널 CPU, 호출 수, 표본 추출 프로파일을 냄. 결과 해석은 [itda-vs-beast.md](../benchmarks/itda-vs-beast.md) |
| `profile/count.c` | `investigate.py`가 `LD_PRELOAD`로 끼우는 계측 라이브러리(단일 스레드 서버용). `SIGUSR1`로 호출 수(`recv`, `send`, `epoll_*`, `malloc`, `clock_gettime` 등)와 할당 크기별 횟수(`size_<바이트>`)를 쓰고, `SIGUSR2`로 CPU 시간 1ms마다 프로그램 카운터 표본을 켜고 끔 |
| `cpp/asio_http_raw.cpp`, `cpp/beast_http_notimer.cpp` | 변수를 하나씩 바꾼 비교용 서버. 전자는 Asio만 쓰고 HTTP를 직접 처리, 후자는 `beast_http.cpp`에서 요청별 `expires_after`만 뺀 것 |
| `cpp/itda_echo_mt.cpp`, `cpp/asio_echo_mt.cpp` | 멀티스레드 echo 서버. 인자와 구조는 `itda_http_mt.cpp`, `beast_http_mt.cpp`와 같음 |
| `rust/src/bin/hyper_http.rs`, `tokio_echo.rs` | 선택 인자 `<포트> [스레드]`. 1(기본)이면 `current_thread` 런타임, 더 크면 `worker_threads(N)`인 멀티스레드 런타임 |
| `cpp/itda_http_mt.cpp` | itda HTTP 서버, `argv`가 `<포트> <스레드>`. `http::run({.threads = N})` |
| `cpp/beast_http_mt.cpp` | Beast HTTP 서버, `argv`가 `<포트> <스레드> shared\|reuseport`. `shared`는 `io_context` 하나를 N스레드가 실행, `reuseport`는 스레드마다 `io_context`와 `SO_REUSEPORT` 리스너 |
| `cpp/asio_echo.cpp` | Boost.Asio 코루틴 echo 서버 |
| `cpp/drogon_http.cpp` | Drogon HTTP 서버. 선택 인자 `<포트> [스레드]`(기본 1) |
| `go/http/main.go`, `go/echo/main.go` | Go 표준 라이브러리(`net/http`, `net`) 서버 |
| `go/load/main.go` | echo 부하 생성기 (closed-loop). 결과를 JSON 한 줄로 출력 |
| `rust/src/bin/hyper_http.rs`, `rust/src/bin/tokio_echo.rs` | hyper HTTP 서버, tokio echo 서버 |
| `rust/Cargo.toml`, `rust/Cargo.lock` | 의존성 고정. Cargo 1.75(Ubuntu 24.04)에서 빌드되도록 `tokio ~1.38`, `hyper ~1.5`, `hyper-util =0.1.10`, `http-body-util =0.1.2` |

모든 서버는 같은 응답(`hello, world\n`, 13바이트)을 돌려주고 `Date`와 `Server` 헤더를 붙이지 않게 맞췄습니다. echo 서버는 받은 바이트를 그대로 돌려줍니다.

## 측정 방법 (`run.py`)

| 단계 | 내용 |
|---|---|
| 1. 빌드 | CMake Release로 C++ 서버, `go build`로 Go 서버와 부하 생성기, `cargo build --release --locked`로 Rust 서버 |
| 2. 환경 기록 | CPU, vCPU 수, 메모리, 가상화, OS, 커널, GCC/Go/Rust/Boost/Drogon/hyper/tokio/wrk 버전, itda 소스 해시를 읽어 JSON에 저장 |
| 3. 응답 확인 | 각 HTTP 서버에 요청을 한 번 보내 실제 응답 바이트와 헤더를 저장 (공정성 확인용) |
| 4. 측정 | 아래 반복 |
| 5. 보고서 | 원본 JSON으로 `results.md`를 생성 |

측정 한 번(`measure`):
1. 서버를 `taskset -c 0`(vCPU 0)으로 새로 시작합니다. `GOMAXPROCS=1`을 환경 변수로 줍니다. 서버 포트가 열릴 때까지 최대 5초 기다립니다.
2. 준비 운전: 같은 부하를 `--warmup`초(기본 2) 실행하고 결과는 버립니다.
3. 측정: `--seconds`초(기본 10) 동안 `taskset -c 1-4`로 부하를 걸고 결과를 받습니다.
4. 서버 CPU 사용률(`/proc/<pid>/stat`), 부하 생성기 CPU 사용률(자식 프로세스 `rusage`), 서버의 최대 메모리(`VmHWM`)를 기록합니다.
5. 서버를 종료합니다. 서버가 측정 중 죽었으면 오류로 중단합니다.

반복 순서: `--repeats`회(기본 5) × 종류(http, echo) × 연결 수(기본 64, 512) × 서버. **서버 순서는 회차마다 한 칸씩 돌려서** 항상 같은 서버가 먼저 재는 편향을 줄입니다. 한 번 재고 나서 원본 JSON을 바로 저장하므로 중단돼도 그때까지의 결과가 남습니다.

부하 생성기:
- HTTP: `wrk -t4 -c<연결> -d<초>s`, `GET /`, keep-alive. Lua의 `done` 콜백이 처리량, p50, p99, 오류 수를 JSON으로 출력합니다.
- echo: `go/load`. 연결마다 64바이트를 보내고 같은 크기를 돌려받은 뒤 다음 메시지를 보냅니다(closed-loop). 처리량, p50/p90/p99/p99.9/최대 지연, 연결별 평균 지연의 최소와 최대를 출력합니다.

## 옵션

| 옵션 | 기본값 | 의미 |
|---|---|---|
| `--build-dir` | `build-bench` | 빌드 산출물 폴더 |
| `--out` | `docs/benchmarks` | 결과 문서와 `raw/` 폴더 위치 |
| `--seconds`, `--warmup`, `--repeats` | 10, 2, 5 | 측정 시간, 준비 운전, 반복 횟수 |
| `--connections` | 64 512 | 동시 연결 수 목록 |
| `--resume 원본.json` | | 중단된 측정을 이어서 실행. 이미 끝난 (회차, 종류, 연결 수, 서버)는 건너뛰고, 결과 문서에 재개 횟수를 기록 |
| `--report 원본.json` | | 측정 없이 원본에서 `results.md`만 다시 생성 |

## 실행 조건

- Linux (`taskset`, `/proc`), Ubuntu/Debian 계열 (`dpkg-query`로 패키지 버전을 읽음)
- `cmake`, `ninja`, `g++`, `go`, `cargo`, `wrk`, Boost(`libboost-dev`), Drogon(`libdrogon-dev`)
- vCPU 5개 이상 (서버 1개, 부하 생성기 4개)
- 서버를 코어 1개에 고정하고 비교하므로 **멀티스레드 성능은 비교하지 않습니다.**

```sh
python3 libs/itda/bench/run.py                       # 전체 측정 (약 20분)
python3 libs/itda/bench/run.py --seconds 2 --warmup 1 --repeats 1 --out /tmp/trial   # 동작 확인용 짧은 실행
```

측정하는 동안에는 같은 머신에서 다른 무거운 작업을 하지 마세요. 결과가 흔들립니다.

## 한계

[results.md의 "비교할 때 주의할 점"](../benchmarks/results.md)을 읽고 해석하세요. 가상 머신 loopback의 상대 비교이고, 기능 범위와 타임아웃 설정이 서버마다 다릅니다.
