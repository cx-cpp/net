# 벤치마크 결과

측정 시각: 2026-12-10T17:02:02+09:00 · 원본: [raw/20261210-170202.json](raw/20261210-170202.json) · 이 문서는 `bench/run.py`가 생성합니다.

p50과 p99는 응답 시간을 짧은 것부터 줄 세웠을 때 50%와 99% 위치의 값입니다. p99 = 99%의 요청이 이 시간 안에 끝났다는 뜻이고, 느린 1%가 얼마나 느린지는 나타나지 않습니다.

본 문서는 itda와 다른 HTTP 서버, TCP echo 서버를 단일 스레드 조건에서 측정한 결과입니다.

## 비교 대상

| 종류 | itda와 비교한 대상 |
|---|---|
| HTTP/1.1 | Boost.Beast, Drogon, Go `net/http`, Rust `hyper` |
| TCP echo | Boost.Asio, Go `net`, Rust `tokio` |

## 측정 방법

- 서버는 `taskset`으로 vCPU 0에 고정하고, 부하 생성기는 vCPU 1-4에서 실행합니다.
- 서버는 단일 실행 스레드: Asio/Beast `io_context(1)`, Drogon `setThreadNum(1)`(accept 루프는 별도), Go `GOMAXPROCS=1`, tokio `current_thread`를 사용합니다.
- 측정마다 서버를 새로 시작, 준비 운전 2초 후 10초 측정, 5회 반복합니다. 서버 순서는 회차마다 순환합니다.
- 값은 중앙값입니다. 처리량의 괄호는 최소–최대입니다.
- 동시 연결 64, 512개, 연결마다 응답을 받은 뒤 다음 요청 (pipelining 없음)의 조건입니다.
- HTTP: `wrk -t4`, `GET /`, keep-alive, 응답 본문 `hello, world\n` 13바이트, Date와 Server 헤더를 제거합니다.
- TCP echo: `bench/go/load`, 64바이트 왕복, 서버 읽기 버퍼는 4096바이트입니다.
- 빌드: C++ CMake Release, Go 기본 빌드, Rust release + LTO입니다.
- 서버 CPU 100%는 코어 하나를 다 쓴 상태, 부하 CPU의 최댓값은 400%입니다.
- 최대 메모리는 서버 프로세스의 VmHWM입니다.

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
| itda 소스 해시 (include, src) | b265b2b42fee |

## HTTP/1.1, 연결 64개

| 서버 | 처리량 (req/s) | p50 (ms) | p99 (ms) | 서버 CPU | 부하 CPU | 최대 메모리 (MiB) | 오류 |
|---|---|---|---|---|---|---|---|
| itda | 106,780 (104,932–111,824) | 0.58 | 0.75 | 100% | 142% | 4.4 | 0 |
| Rust hyper | 104,639 (101,777–107,908) | 0.60 | 0.74 | 100% | 136% | 3.6 | 0 |
| Drogon | 88,588 (87,101–93,508) | 0.68 | 1.39 | 100% | 113% | 12.7 | 0 |
| Boost.Beast | 69,916 (68,345–75,494) | 0.90 | 1.21 | 100% | 89% | 4.6 | 0 |
| Go net/http | 45,712 (45,045–47,102) | 1.41 | 2.91 | 100% | 73% | 12.0 | 0 |

## HTTP/1.1, 연결 512개

| 서버 | 처리량 (req/s) | p50 (ms) | p99 (ms) | 서버 CPU | 부하 CPU | 최대 메모리 (MiB) | 오류 |
|---|---|---|---|---|---|---|---|
| itda | 110,606 (109,019–113,589) | 4.54 | 5.68 | 100% | 127% | 7.0 | 0 |
| Rust hyper | 107,220 (106,284–108,732) | 4.69 | 5.73 | 100% | 121% | 10.1 | 0 |
| Drogon | 77,346 (73,701–80,878) | 6.52 | 8.77 | 100% | 117% | 16.8 | 0 |
| Boost.Beast | 61,215 (60,315–62,398) | 8.22 | 10.10 | 100% | 98% | 6.8 | 0 |
| Go net/http | 41,404 (40,183–41,728) | 12.18 | 21.29 | 100% | 73% | 24.0 | 0 |

![HTTP/1.1 처리량](charts/http-rps.svg)

![HTTP/1.1 p99 지연](charts/http-p99.svg)

## TCP echo, 연결 64개

| 서버 | 처리량 (req/s) | p50 (ms) | p99 (ms) | 서버 CPU | 부하 CPU | 최대 메모리 (MiB) | 오류 |
|---|---|---|---|---|---|---|---|
| Rust tokio | 147,116 (143,452–151,125) | 0.43 | 0.53 | 99% | 229% | 2.9 | 0 |
| itda | 145,530 (141,826–148,308) | 0.43 | 0.53 | 99% | 226% | 3.7 | 0 |
| Boost.Asio | 133,664 (132,765–139,877) | 0.47 | 0.56 | 99% | 215% | 4.1 | 0 |
| Go net | 106,484 (104,359–109,299) | 0.60 | 1.20 | 99% | 170% | 4.4 | 0 |

## TCP echo, 연결 512개

| 서버 | 처리량 (req/s) | p50 (ms) | p99 (ms) | 서버 CPU | 부하 CPU | 최대 메모리 (MiB) | 오류 |
|---|---|---|---|---|---|---|---|
| Rust tokio | 133,196 (130,520–135,850) | 3.78 | 4.82 | 99% | 227% | 4.9 | 0 |
| itda | 128,343 (124,470–132,655) | 3.92 | 4.91 | 99% | 223% | 5.6 | 0 |
| Boost.Asio | 121,024 (118,439–121,387) | 4.19 | 5.16 | 99% | 199% | 6.5 | 0 |
| Go net | 98,008 (96,896–100,296) | 5.19 | 6.97 | 99% | 166% | 9.1 | 0 |

![TCP echo 처리량](charts/echo-rps.svg)

![TCP echo p99 지연](charts/echo-p99.svg)

## HTTP 응답 크기

| 서버 | 응답 전체 바이트 | 헤더 |
|---|---|---|
| itda | 102 | Content-Type, Content-Length, Connection |
| Boost.Beast | 78 | Content-Type, Content-Length |
| Drogon | 93 | content-length, content-type |
| Go net/http | 78 | Content-Type, Content-Length |
| Rust hyper | 78 | content-type, content-length |

## 비교할 때 주의할 점

- 가상 머신의 loopback에서 서버와 부하 생성기를 함께 돌린 **상대 비교**이며 실제 네트워크 성능이 아닙니다.
- vCPU가 물리 코어에 고정됐는지는 VM 안에서 확인하지 않았습니다.
- 기능 범위가 다름: itda HTTP는 라우터를 거치지 않는 `serve` 핸들러로 측정하며, TLS는 사용하지 않습니다.
- 타임아웃 설정이 다름: itda HTTP는 기본값, Beast는 읽기 전 30초 설정, Drogon·Go·hyper는 라이브러리 기본값, echo 서버는 모두 설정하지 않았습니다.
- 소켓 옵션(`TCP_NODELAY` 등)은 맞추지 않고 각 라이브러리의 기본값을 사용합니다.
- 두 부하 생성기는 closed-loop라 서버 정지 시간이 지연에 적게 반영됩니다(coordinated omission).
- 서버 CPU가 100%에 크게 못 미치는 항목은 서버 한계가 아니라 부하 생성기의 영향일 수 있습니다.
- Ubuntu 패키지와 고정한 버전이라 각 라이브러리의 최신 버전 성능과 다를 수 있습니다.

## 재현

```sh
python3 libs/itda/bench/run.py
```
