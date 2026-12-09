# 벤치마크 결과

측정 시각: 2026-12-09T20:17:30+09:00 · 원본: [raw/20261209-201730.json](raw/20261209-201730.json) · 이 문서는 `bench/run.py`가 생성합니다.

## 비교 대상

| 종류 | itda와 비교한 대상 |
|---|---|
| HTTP/1.1 | Boost.Beast, Drogon, Go `net/http`, Rust `hyper` |
| TCP echo | Boost.Asio, Go `net`, Rust `tokio` |

## 측정 방법

- 서버는 `taskset`으로 vCPU 0에 고정하고, 부하 생성기는 vCPU 1-4에서 실행
- 서버는 단일 실행 스레드: Asio/Beast `io_context(1)`, Drogon `setThreadNum(1)`(accept 루프는 별도), Go `GOMAXPROCS=1`, tokio `current_thread`
- 측정마다 서버를 새로 시작, 준비 운전 2초 후 10초 측정, 5회 반복 (서버 순서는 회차마다 순환)
- 값은 중앙값, 처리량의 괄호는 최소–최대
- 동시 연결 64, 512개, 연결마다 응답을 받은 뒤 다음 요청 (pipelining 없음)
- HTTP: `wrk -t4`, `GET /`, keep-alive, 응답 본문 `hello, world\n` 13바이트, Date와 Server 헤더 제거
- TCP echo: `bench/go/load`, 64바이트 왕복, 서버 읽기 버퍼 4096바이트
- 빌드: C++ CMake Release, Go 기본 빌드, Rust release + LTO
- 서버 CPU 100%는 코어 하나를 다 쓴 상태, 부하 CPU는 최대 400%
- 최대 메모리는 서버 프로세스의 VmHWM

## 환경

| 항목 | 값 |
|---|---|
| CPU | Intel(R) Core(TM) i7-9750H CPU @ 2.60GHz |
| vCPU | 6 |
| 메모리 | 7.7 GiB |
| 가상화 | kvm |
| OS | Ubuntu 24.04.5 LTS |
| 커널 | 6.8.0-155-generic |
| GCC | 13.3.0 |
| Go | go1.22.2 |
| Rust | rustc 1.75.0 (82e1608df 2023-12-21) (built from a source tarball) |
| Boost (Asio, Beast) | 1.83.0.1ubuntu2 |
| Drogon | 1.8.7+ds-1.1build1 |
| hyper | 1.5.2 |
| tokio | 1.38.2 |
| wrk | 4.1.0-4build2 |
| itda 소스 해시 (include, src) | de3d6fc08c61 |

## HTTP/1.1, 연결 64개

| 서버 | 처리량 (req/s) | p50 (ms) | p99 (ms) | 서버 CPU | 부하 CPU | 최대 메모리 (MiB) | 오류 |
|---|---|---|---|---|---|---|---|
| itda | 112,062 (108,867–117,390) | 0.56 | 0.67 | 100% | 152% | 4.1 | 0 |
| Rust hyper | 106,364 (105,242–111,444) | 0.59 | 0.68 | 100% | 143% | 3.1 | 0 |
| Drogon | 88,702 (84,155–91,217) | 0.68 | 1.41 | 100% | 112% | 12.6 | 0 |
| Boost.Beast | 71,951 (68,110–76,844) | 0.88 | 1.19 | 100% | 90% | 4.5 | 0 |
| Go net/http | 46,026 (44,394–47,110) | 1.39 | 2.87 | 100% | 75% | 11.9 | 0 |

## HTTP/1.1, 연결 512개

| 서버 | 처리량 (req/s) | p50 (ms) | p99 (ms) | 서버 CPU | 부하 CPU | 최대 메모리 (MiB) | 오류 |
|---|---|---|---|---|---|---|---|
| itda | 114,764 (109,553–115,310) | 4.41 | 5.49 | 100% | 133% | 6.7 | 0 |
| Rust hyper | 108,193 (93,137–109,944) | 4.64 | 5.58 | 100% | 121% | 10.0 | 0 |
| Drogon | 78,269 (71,273–81,920) | 6.55 | 7.47 | 100% | 115% | 16.7 | 0 |
| Boost.Beast | 61,534 (58,051–63,202) | 8.30 | 9.70 | 100% | 98% | 6.6 | 0 |
| Go net/http | 41,412 (39,824–42,296) | 12.15 | 21.08 | 100% | 73% | 23.9 | 0 |

## TCP echo, 연결 64개

| 서버 | 처리량 (req/s) | p50 (ms) | p99 (ms) | 서버 CPU | 부하 CPU | 최대 메모리 (MiB) | 오류 |
|---|---|---|---|---|---|---|---|
| Rust tokio | 145,382 (139,000–150,180) | 0.43 | 0.54 | 99% | 230% | 2.4 | 0 |
| itda | 140,690 (135,968–148,389) | 0.45 | 0.55 | 99% | 222% | 3.6 | 0 |
| Boost.Asio | 131,462 (128,868–133,943) | 0.48 | 0.60 | 99% | 212% | 4.1 | 0 |
| Go net | 107,339 (102,719–108,639) | 0.59 | 1.17 | 99% | 173% | 4.3 | 0 |

## TCP echo, 연결 512개

| 서버 | 처리량 (req/s) | p50 (ms) | p99 (ms) | 서버 CPU | 부하 CPU | 최대 메모리 (MiB) | 오류 |
|---|---|---|---|---|---|---|---|
| Rust tokio | 134,063 (130,627–136,475) | 3.79 | 4.21 | 99% | 229% | 4.5 | 0 |
| itda | 130,663 (129,248–132,469) | 3.85 | 4.50 | 99% | 224% | 5.5 | 0 |
| Boost.Asio | 123,019 (120,502–123,721) | 4.13 | 4.54 | 99% | 206% | 6.5 | 0 |
| Go net | 100,178 (95,666–100,928) | 5.08 | 6.44 | 99% | 169% | 9.0 | 0 |

## HTTP 응답 크기

| 서버 | 응답 전체 바이트 | 헤더 |
|---|---|---|
| itda | 102 | Content-Type, Content-Length, Connection |
| Boost.Beast | 78 | Content-Type, Content-Length |
| Drogon | 93 | content-length, content-type |
| Go net/http | 78 | Content-Type, Content-Length |
| Rust hyper | 78 | content-type, content-length |

## 비교할 때 주의할 점

- 가상 머신의 loopback에서 서버와 부하 생성기를 함께 돌린 **상대 비교**이며 실제 네트워크 성능이 아님
- vCPU가 물리 코어에 고정됐는지는 VM 안에서 확인하지 않음
- 기능 범위가 다름: itda는 라우팅, 스트리밍 응답이 없고 TLS는 이 측정에서 쓰지 않아 처리할 일이 적음
- 타임아웃 설정이 다름: itda HTTP는 기본값, Beast는 읽기 전 30초 설정, Drogon·Go·hyper는 라이브러리 기본값, echo 서버는 모두 없음
- 소켓 옵션(`TCP_NODELAY` 등)은 맞추지 않고 각 라이브러리의 기본값을 사용
- 두 부하 생성기는 closed-loop라 서버 정지 시간이 지연에 적게 반영됨 (coordinated omission)
- 서버 CPU가 100%에 크게 못 미치는 항목은 서버 한계가 아니라 부하 생성기의 영향일 수 있음
- Ubuntu 패키지와 고정한 버전이라 각 라이브러리의 최신 버전 성능과 다를 수 있음

## 재현

```sh
python3 libs/itda/bench/run.py
```
