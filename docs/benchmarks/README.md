# 벤치마크

## 개요

본 문서는 itda의 성능 측정 결과와 방법을 정리합니다. 측정은 vCPU 6개 가상 머신의 loopback에서 수행했습니다. 서버끼리 비교하기 위한 값이며 실제 네트워크 성능을 의미하지 않습니다. itda는 라우터를 거치지 않는 핸들러로 측정했습니다.

## 주요 결과

HTTP/1.1, 서버 스레드 1개, 연결 64개의 처리량입니다. 측정일은 2026-12-10입니다.

| 서버 | 처리량 (req/s) | p99 (ms) |
|---|---|---|
| itda | 106,780 | 0.75 |
| Rust hyper | 104,639 | 0.74 |
| Drogon | 88,588 | 1.39 |
| Boost.Beast | 69,916 | 1.21 |
| Go net/http | 45,712 | 2.91 |

![HTTP 처리량](charts/http-rps.svg)

p99는 요청의 99%가 완료되는 지연 시간을 의미합니다. 조건과 전체 수치는 [단일 스레드 결과](results.md)에 있습니다.

## 문서

| 문서 | 내용 |
|---|---|
| [단일 스레드 결과](results.md) | HTTP, TCP echo의 처리량, 지연, 메모리. 환경과 버전 |
| [2026-12-13 재측정](remeasure-20261213.md) | v0.2.0 코드로 다시 잰 결과와 12-10 비교 |
| [멀티스레드 비교](threads.md) | 서버 스레드 수에 따른 처리량과 지연 |
| [kTLS 파일 전송](ktls.md) | HTTPS에서 kTLS를 켰을 때와 껐을 때 |
| [io_uring](iouring.md) | epoll 빌드와 io_uring 빌드 |
| [성능 기준선](perf-baseline.md) · [분석](perf-findings.md) · [병목](perf-bottlenecks.md) · [io_uring 기본값](perf-iouring.md) | 참조 서버 대비 처리량, 지연, 메모리, 시스템 콜, 할당 |
| `raw/` | 회차별 원본 수치(JSON, A/B 비교는 텍스트) |

개발 중에 수행한 분석 기록은 다음과 같습니다.

| 문서 | 내용 |
|---|---|
| [itda 개선 전후 비교](itda-tuning.md) | epoll 등록 방식 변경의 영향 |
| [p99 지연 분석](p99-analysis.md) | TCP echo의 p99 지연 원인과 수정 |
| [TLS 리팩터링 전후 비교](tls-refactor-check.md) | 평문 경로의 성능 변화 확인 |
| [내부 리팩터링 전후 비교](refactor-check.md) | 2026-12-11 소스 정리 뒤 `exchange()`의 처리량과 할당 횟수 확인 |

## 재현

Ubuntu 24.04에서 확인했습니다. vCPU 5개 이상이 필요하며, 멀티스레드 비교는 6개가 필요합니다.

```sh
sudo apt-get install -y g++ cmake ninja-build libboost-dev libboost-system-dev golang-go cargo wrk libdrogon-dev libjsoncpp-dev uuid-dev zlib1g-dev libssl-dev libc-ares-dev libbrotli-dev libyaml-cpp-dev libpq-dev libsqlite3-dev libmariadb-dev libhiredis-dev
python3 libs/itda/bench/run.py        # 단일 스레드
python3 libs/itda/bench/threads.py    # 멀티스레드, 약 20분
```

| 명령 | 동작 |
|---|---|
| `run.py --resume <원본 JSON>` | 중단한 측정을 이어서 실행합니다. |
| `run.py --report <원본 JSON>` | 원본에서 결과 문서를 다시 생성합니다. |

`results.md`와 `threads.md`는 스크립트가 생성합니다. 직접 수정하지 마세요.

## 측정하지 않은 항목

- 서버와 부하 생성기를 서로 다른 머신에서 실행하는 조건
- 큰 본문
- 연결 생성 비용
