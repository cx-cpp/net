# 멀티스레드 비교

측정 시각: 2026-12-10T17:20:19+09:00 · 원본: [raw/threads-20261210-172019.json](raw/threads-20261210-172019.json) · 이 문서는 `bench/threads.py`가 생성합니다.

본 문서는 서버의 스레드 수를 늘렸을 때의 처리량과 지연을 측정한 결과입니다.

서버는 `taskset`으로 vCPU 0..N-1에 고정하고(N은 스레드 수), 부하 생성기는 다른 vCPU에서 실행합니다(HTTP는 vCPU 3-5에서 `wrk -t3`, echo는 vCPU 2-5에서 `bench/go/load`로 64바이트 왕복. echo의 부하 생성기가 CPU를 더 써서 서버를 2스레드까지만 잼). 연결 96개, 서버마다 3회 측정해 중앙값(최소–최대)을 적었습니다. 측정 10초, 준비 2초.

p50과 p99는 응답 시간을 짧은 것부터 줄 세웠을 때 50%와 99% 위치의 값입니다. p99 = 99%의 요청이 이 시간 안에 끝났다는 뜻이고, 느린 1%가 얼마나 느린지는 나타나지 않습니다.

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

# HTTP/1.1

## 처리량 (req/s)

| 서버 | 1스레드 | 2스레드 | 3스레드 | 1스레드 대비 3스레드 |
|---|---|---|---|---|
| itda | 112,207 (111,984–113,118) | 218,136 (212,874–224,650) | 261,157 (257,485–263,058) | 2.33배 |
| Boost.Beast, one io_context shared | 71,711 (71,113–72,663) | 105,958 (105,662–110,649) | 129,931 (128,659–131,040) | 1.81배 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 66,133 (64,838–72,774) | 133,052 (129,389–134,264) | 168,856 (164,256–173,315) | 2.55배 |
| Drogon | 85,247 (84,789–89,496) | 170,703 (168,976–172,438) | 231,551 (225,209–237,079) | 2.72배 |
| Go net/http | 43,013 (42,471–44,814) | 78,653 (77,700–80,006) | 104,893 (103,366–105,862) | 2.44배 |
| Rust hyper | 108,024 (104,524–114,050) | 181,840 (171,730–186,460) | 246,790 (244,584–252,875) | 2.28배 |

부하 생성기 CPU가 최대의 90% 이상이라 한계에 가까운 칸 (이 칸의 서버 처리량은 서버 한계가 아니라 하한입니다): itda 3스레드 (297%), Drogon 3스레드 (280%), Rust hyper 3스레드 (292%)

## p99 지연 (ms)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 1.03 | 0.65 | 1.39 |
| Boost.Beast, one io_context shared | 1.53 | 1.17 | 1.05 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 1.78 | 1.09 | 1.43 |
| Drogon | 2.09 | 1.12 | 1.60 |
| Go net/http | 4.76 | 3.45 | 3.65 |
| Rust hyper | 1.05 | 0.88 | 0.94 |

## 서버 CPU 사용률 (%, 100이 코어 1개)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 100 | 200 | 281 |
| Boost.Beast, one io_context shared | 100 | 199 | 298 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 100 | 200 | 299 |
| Drogon | 100 | 200 | 297 |
| Go net/http | 100 | 199 | 291 |
| Rust hyper | 100 | 197 | 287 |

## 부하 생성기 CPU 사용률 (%, vCPU 3-5, 최대 300)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 144 | 270 | 297 |
| Boost.Beast, one io_context shared | 90 | 132 | 165 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 86 | 158 | 220 |
| Drogon | 107 | 200 | 280 |
| Go net/http | 69 | 122 | 163 |
| Rust hyper | 128 | 237 | 292 |

## 최대 메모리 (MiB)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 4.5 | 4.7 | 4.7 |
| Boost.Beast, one io_context shared | 4.8 | 5.0 | 5.1 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 4.8 | 4.9 | 4.9 |
| Drogon | 13.0 | 13.0 | 13.1 |
| Go net/http | 12.3 | 12.7 | 13.6 |
| Rust hyper | 4.1 | 4.6 | 5.0 |

# TCP echo

## 처리량 (req/s)

| 서버 | 1스레드 | 2스레드 | 1스레드 대비 2스레드 |
|---|---|---|---|
| itda | 137,351 (133,970–141,427) | 272,164 (270,271–274,969) | 1.98배 |
| Boost.Asio, one io_context shared | 129,096 (122,773–129,714) | 219,141 (214,982–220,071) | 1.70배 |
| Boost.Asio, io_context per thread + SO_REUSEPORT | 123,123 (120,885–124,142) | 250,468 (248,318–251,451) | 2.03배 |
| Go net | 103,060 (102,888–103,892) | 198,912 (198,122–202,272) | 1.93배 |
| Rust tokio | 142,102 (141,680–143,914) | 260,352 (260,330–262,649) | 1.83배 |

부하 생성기 CPU가 최대의 90% 이상이라 한계에 가까운 칸 (이 칸의 서버 처리량은 서버 한계가 아니라 하한입니다): 없음

## p99 지연 (ms)

| 서버 | 1스레드 | 2스레드 |
|---|---|---|
| itda | 0.83 | 0.61 |
| Boost.Asio, one io_context shared | 0.88 | 0.78 |
| Boost.Asio, io_context per thread + SO_REUSEPORT | 0.92 | 0.76 |
| Go net | 1.84 | 1.29 |
| Rust tokio | 0.79 | 0.69 |

## 서버 CPU 사용률 (%, 100이 코어 1개)

| 서버 | 1스레드 | 2스레드 |
|---|---|---|
| itda | 99 | 196 |
| Boost.Asio, one io_context shared | 99 | 195 |
| Boost.Asio, io_context per thread + SO_REUSEPORT | 99 | 197 |
| Go net | 99 | 194 |
| Rust tokio | 99 | 192 |

## 부하 생성기 CPU 사용률 (%, vCPU 2-5, 최대 400)

| 서버 | 1스레드 | 2스레드 |
|---|---|---|
| itda | 226 | 313 |
| Boost.Asio, one io_context shared | 217 | 276 |
| Boost.Asio, io_context per thread + SO_REUSEPORT | 210 | 301 |
| Go net | 176 | 268 |
| Rust tokio | 232 | 304 |

## 최대 메모리 (MiB)

| 서버 | 1스레드 | 2스레드 |
|---|---|---|
| itda | 3.8 | 4.1 |
| Boost.Asio, one io_context shared | 4.3 | 4.5 |
| Boost.Asio, io_context per thread + SO_REUSEPORT | 4.4 | 4.5 |
| Go net | 4.8 | 4.9 |
| Rust tokio | 3.0 | 3.5 |

오류 합계: 0

## 구조

- itda: HTTP는 `http::run({.threads = N})`, echo는 같은 구조를 직접 구성. 스레드마다 이벤트 루프와 `SO_REUSEPORT` 리스너
- Boost.Beast/Asio, shared: `io_context` 하나를 N개 스레드가 `run()`. Asio의 일반적인 멀티스레드 방식
- Boost.Beast/Asio, per thread: 스레드마다 `io_context(1)`과 `SO_REUSEPORT` 리스너. itda와 같은 구조
- Drogon: `setThreadNum(N)`. Go: `GOMAXPROCS=N`(고루틴 스케줄러)
- Rust hyper, tokio: `worker_threads(N)`인 멀티스레드 런타임. 작업을 훔쳐 가는(work-stealing) 스케줄러이고 `SO_REUSEPORT` 리스너를 따로 두지 않았습니다 (그렇게 하려면 `socket2` 의존성이 필요함). 1스레드는 `current_thread` 런타임

## 해석할 때 주의

- 부하 생성기가 쓸 수 있는 vCPU가 한정되어 있어서 서버가 빠르면 한계가 서버인지 부하 쪽인지 가르기 어렵습니다. 부하 생성기 CPU 사용률이 최대에 가까운 칸은 위에 표시했고, 그 칸의 서버 수치는 하한입니다
- vCPU 6개짜리 가상 머신의 loopback 측정입니다. 절대값보다 서버끼리의 상대 차이와 스레드 수에 따른 증가를 보세요
- 기능 범위가 다릅니다: itda HTTP는 타임아웃, 요청 크기 제한, 연결 수 제한이 기본으로 켜져 있고 Beast는 읽기 전 30초 타임아웃만 있습니다. echo 서버는 모두 타임아웃이 없습니다
- 서버끼리 스레드 모델이 달라서(고정 스레드 대 작업 훔치기) 같은 스레드 수여도 같은 일을 하는 것은 아닙니다

## 재현

```sh
python3 libs/itda/bench/threads.py
```
