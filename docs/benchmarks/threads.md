# 멀티스레드 비교

측정 시각: 2026-12-10T05:09:02+09:00 · 원본: [raw/threads-20261210-050902.json](raw/threads-20261210-050902.json) · 이 문서는 `bench/threads.py`가 생성합니다.

서버는 `taskset`으로 vCPU 0..N-1에 고정하고(N은 스레드 수), 부하 생성기는 다른 vCPU에서 실행합니다(HTTP는 vCPU 3-5에서 `wrk -t3`, echo는 vCPU 2-5에서 `bench/go/load`로 64바이트 왕복. echo의 부하 생성기가 CPU를 더 써서 서버를 2스레드까지만 잼). 연결 96개, 서버마다 3회 측정해 중앙값(최소–최대)을 적었습니다. 측정 10초, 준비 2초.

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
| itda 소스 해시 (include, src) | 9cc04c64814b |

# HTTP/1.1

## 처리량 (req/s)

| 서버 | 1스레드 | 2스레드 | 3스레드 | 1스레드 대비 3스레드 |
|---|---|---|---|---|
| itda | 120,473 (115,438–121,374) | 230,943 (222,982–249,877) | 260,992 (258,391–261,010) | 2.17배 |
| Boost.Beast, one io_context shared | 71,097 (67,416–74,933) | 108,892 (107,830–114,033) | 131,166 (128,640–131,473) | 1.84배 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 67,923 (66,113–70,876) | 129,356 (126,912–133,098) | 167,142 (166,497–173,122) | 2.46배 |
| Drogon | 89,378 (89,241–93,945) | 167,433 (152,458–174,215) | 230,972 (229,760–233,108) | 2.58배 |
| Go net/http | 45,514 (44,710–46,360) | 80,316 (71,698–80,610) | 104,347 (103,420–105,953) | 2.29배 |
| Rust hyper | 111,373 (108,002–111,618) | 184,493 (177,809–185,617) | 243,240 (228,604–249,863) | 2.18배 |

부하 생성기 CPU가 최대의 90% 이상이라 한계에 가까운 칸 (이 칸의 서버 처리량은 서버 한계가 아니라 하한입니다): itda 2스레드 (281%), itda 3스레드 (297%), Drogon 3스레드 (286%), Rust hyper 3스레드 (293%)

## p99 지연 (ms)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 0.94 | 0.62 | 1.07 |
| Boost.Beast, one io_context shared | 1.57 | 1.15 | 1.08 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 1.69 | 1.15 | 1.51 |
| Drogon | 2.05 | 1.20 | 1.32 |
| Go net/http | 4.37 | 3.38 | 3.68 |
| Rust hyper | 1.03 | 0.82 | 0.97 |

## 서버 CPU 사용률 (%, 100이 코어 1개)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 100 | 200 | 273 |
| Boost.Beast, one io_context shared | 100 | 199 | 298 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 100 | 200 | 299 |
| Drogon | 100 | 200 | 298 |
| Go net/http | 100 | 198 | 291 |
| Rust hyper | 100 | 197 | 287 |

## 부하 생성기 CPU 사용률 (%, vCPU 3-5, 최대 300)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 153 | 281 | 297 |
| Boost.Beast, one io_context shared | 92 | 132 | 166 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 89 | 156 | 227 |
| Drogon | 110 | 203 | 286 |
| Go net/http | 72 | 127 | 166 |
| Rust hyper | 135 | 239 | 293 |

## 최대 메모리 (MiB)

| 서버 | 1스레드 | 2스레드 | 3스레드 |
|---|---|---|---|
| itda | 4.4 | 4.5 | 4.5 |
| Boost.Beast, one io_context shared | 4.7 | 4.9 | 5.0 |
| Boost.Beast, io_context per thread + SO_REUSEPORT | 4.7 | 4.8 | 4.8 |
| Drogon | 12.9 | 13.0 | 13.1 |
| Go net/http | 12.2 | 12.7 | 13.6 |
| Rust hyper | 3.9 | 4.4 | 4.7 |

# TCP echo

## 처리량 (req/s)

| 서버 | 1스레드 | 2스레드 | 1스레드 대비 2스레드 |
|---|---|---|---|
| itda | 140,795 (140,551–143,563) | 275,300 (273,415–275,327) | 1.96배 |
| Boost.Asio, one io_context shared | 127,123 (123,247–128,037) | 215,271 (212,239–218,224) | 1.69배 |
| Boost.Asio, io_context per thread + SO_REUSEPORT | 120,685 (116,894–124,223) | 246,097 (245,876–248,216) | 2.04배 |
| Go net | 101,119 (98,923–102,473) | 199,414 (198,407–203,742) | 1.97배 |
| Rust tokio | 138,869 (135,806–141,667) | 260,314 (256,118–260,797) | 1.87배 |

부하 생성기 CPU가 최대의 90% 이상이라 한계에 가까운 칸 (이 칸의 서버 처리량은 서버 한계가 아니라 하한입니다): 없음

## p99 지연 (ms)

| 서버 | 1스레드 | 2스레드 |
|---|---|---|
| itda | 0.81 | 0.60 |
| Boost.Asio, one io_context shared | 0.94 | 0.80 |
| Boost.Asio, io_context per thread + SO_REUSEPORT | 1.02 | 0.79 |
| Go net | 1.92 | 1.28 |
| Rust tokio | 0.77 | 0.71 |

## 서버 CPU 사용률 (%, 100이 코어 1개)

| 서버 | 1스레드 | 2스레드 |
|---|---|---|
| itda | 99 | 196 |
| Boost.Asio, one io_context shared | 99 | 195 |
| Boost.Asio, io_context per thread + SO_REUSEPORT | 99 | 196 |
| Go net | 99 | 195 |
| Rust tokio | 99 | 192 |

## 부하 생성기 CPU 사용률 (%, vCPU 2-5, 최대 400)

| 서버 | 1스레드 | 2스레드 |
|---|---|---|
| itda | 231 | 314 |
| Boost.Asio, one io_context shared | 217 | 275 |
| Boost.Asio, io_context per thread + SO_REUSEPORT | 210 | 295 |
| Go net | 173 | 270 |
| Rust tokio | 228 | 304 |

## 최대 메모리 (MiB)

| 서버 | 1스레드 | 2스레드 |
|---|---|---|
| itda | 3.7 | 4.0 |
| Boost.Asio, one io_context shared | 4.3 | 4.3 |
| Boost.Asio, io_context per thread + SO_REUSEPORT | 4.3 | 4.3 |
| Go net | 4.7 | 4.9 |
| Rust tokio | 2.9 | 3.2 |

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
