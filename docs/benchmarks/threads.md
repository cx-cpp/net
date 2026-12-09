# 멀티스레드 HTTP 비교

측정 시각: 2026-12-10T03:25:21+09:00 · 원본: [raw/threads-20261210-032521.json](raw/threads-20261210-032521.json) · 이 문서는 `bench/threads.py`가 생성합니다.

서버는 `taskset`으로 vCPU 0..N-1에 고정하고(N은 스레드 수), 부하 생성기 `wrk -t3 -c96`는 vCPU 3-5에서 실행합니다. 응답은 `hello, world\n` 한 가지이고, 서버마다 3회 측정해 중앙값(최소–최대)을 적었습니다. 측정 10초, 준비 2초.

p50과 p99는 응답 시간을 짧은 것부터 줄 세웠을 때 50%와 99% 위치의 값입니다. p99 = 99%의 요청이 이 시간 안에 끝났다는 뜻이고, 느린 1%가 얼마나 느린지는 나타나지 않습니다. 자세한 설명과 읽을 때의 주의점은 [학습 문서 8장](../learn/08-benchmarking.md)에 있습니다.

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
| itda 소스 해시 (include, src) | 63433122f678 |

## 처리량 (req/s)

| 서버 | 1스레드 | 2스레드 | 3스레드 | 1스레드 대비 3스레드 |
|---|---|---|---|---|
| itda | 113,704 (111,519–117,827) | 214,424 (213,268–230,126) | 260,731 (259,198–271,310) | 2.29배 |
| Boost.Beast, one io_context shared | 73,275 (73,212–77,611) | 111,595 (106,296–113,273) | 131,897 (131,535–132,027) | 1.80배 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 65,971 (64,600–69,231) | 131,051 (130,654–134,137) | 170,054 (169,056–172,024) | 2.58배 |
| Drogon | 91,678 (87,134–99,225) | 170,719 (167,394–175,872) | 230,956 (229,833–234,637) | 2.52배 |
| Go net/http | 45,996 (44,980–47,441) | 80,824 (79,007–82,231) | 106,413 (104,317–107,273) | 2.31배 |

부하 생성기 CPU가 최대의 90% 이상이라 한계에 가까운 칸 (이 칸의 서버 처리량은 서버 한계가 아니라 하한입니다): itda 2스레드 (270%), itda 3스레드 (299%), Drogon 3스레드 (283%)

## p99 지연 (ms)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 1.01 | 0.57 | 0.60 |
| Boost.Beast, one io_context shared | 1.51 | 1.27 | 0.92 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 1.87 | 1.13 | 0.99 |
| Drogon | 1.94 | 1.15 | 0.92 |
| Go net/http | 4.39 | 3.34 | 3.55 |

## 서버 CPU 사용률 (%, 100이 코어 1개)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 100 | 200 | 275 |
| Boost.Beast, one io_context shared | 100 | 199 | 298 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 100 | 200 | 300 |
| Drogon | 100 | 200 | 299 |
| Go net/http | 100 | 199 | 292 |

## 부하 생성기 CPU 사용률 (%, vCPU 3-5, 최대 300)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 139 | 270 | 299 |
| Boost.Beast, one io_context shared | 86 | 131 | 166 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 86 | 156 | 224 |
| Drogon | 108 | 202 | 283 |
| Go net/http | 72 | 126 | 166 |

## 최대 메모리 (MiB)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 4.3 | 4.5 | 4.5 |
| Boost.Beast, one io_context shared | 4.7 | 4.9 | 5.0 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 4.7 | 4.8 | 4.8 |
| Drogon | 12.9 | 13.0 | 13.0 |
| Go net/http | 12.2 | 12.8 | 13.2 |

오류 합계: 0

## 구조

- itda: `http::run({.threads = N})`. 스레드마다 이벤트 루프와 `SO_REUSEPORT` 리스너
- Boost.Beast, shared: `io_context` 하나를 N개 스레드가 `run()`. Asio의 일반적인 멀티스레드 방식
- Boost.Beast, per thread: 스레드마다 `io_context(1)`과 `SO_REUSEPORT` 리스너. itda와 같은 구조
- Drogon: `setThreadNum(N)`. Go: `GOMAXPROCS=N`

## 해석할 때 주의

- 부하 생성기가 vCPU 3개를 쓰므로 서버가 3스레드일 때 한계가 서버인지 부하 쪽인지 가르기 어렵습니다. 부하 생성기 CPU 사용률이 최대에 가까우면 서버 수치는 하한입니다
- vCPU 6개짜리 가상 머신의 loopback 측정입니다. 절대값보다 서버끼리의 상대 차이와 스레드 수에 따른 증가를 보세요
- 기능 범위가 다릅니다: itda는 타임아웃, 요청 크기 제한, 연결 수 제한이 기본으로 켜져 있고 Beast는 읽기 전 30초 타임아웃만 있습니다
- Rust hyper는 이 비교에 넣지 않았습니다 (단일 스레드 런타임으로만 구성되어 있음)

## 재현

```sh
python3 libs/itda/bench/threads.py
```
