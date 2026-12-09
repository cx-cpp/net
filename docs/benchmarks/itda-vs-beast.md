# itda는 왜 Beast보다 빠른가

단일 스레드 HTTP 서버에서 itda(요청당 8.5µs)가 Boost.Beast(13.9µs)보다 약 1.6배 빠른 이유를 찾은 기록입니다. 방법은 변수를 하나씩 바꾼 서버를 만들어 같은 조건으로 재는 것입니다. 원본: [raw/profile-20261210-040844.json](raw/profile-20261210-040844.json)

## 결론

1. **시스템 호출 수는 같습니다.** 요청당 읽기 1회, 쓰기 1회입니다. 원인이 아닙니다.
2. **Asio가 느린 것이 아닙니다.** Beast 없이 Asio만 쓰고 HTTP를 직접 처리한 서버는 **itda보다 빠릅니다**(요청당 7.0µs, 143k req/s).
3. **차이의 대부분은 Beast의 HTTP 계층이 쓰는 사용자 CPU입니다.** 요청당 사용자 CPU가 Beast 6.7µs, 직접 처리한 Asio 1.5µs, itda 2.6µs입니다.
4. **Beast의 요청별 타임아웃(`expires_after`)은 약 0.9µs, 처리량 약 8%입니다.**
5. **itda가 Asio를 직접 쓴 서버보다 느린 것도 사실입니다.** 요청당 메모리 할당이 12회(Asio 직접 0회, Beast 6회)이고 `clock_gettime`이 4회입니다. 개선할 여지가 있습니다.

## 측정

`bench/investigate.py`로 서버를 vCPU 0에 고정하고 `wrk -t4 -c64`(vCPU 1~4)로 5초씩 쟀습니다. 사용자와 커널 CPU는 `/proc/<pid>/stat`의 차이를 요청 수로 나눈 값(3회 중앙값)입니다. 호출 수와 표본은 `LD_PRELOAD`로 끼운 `bench/profile/count.c`가 셉니다(같은 서버를 따로 한 번 더 실행). 표본은 `ITIMER_PROF`로 CPU 시간 1ms마다 프로그램 카운터를 기록한 것이며 사용자와 커널 시간이 모두 들어갑니다. 커널 안에서 쓴 시간은 그 시스템 호출을 부른 libc 함수(`send`, `recv`)에 잡힙니다.

| 서버 | 처리량 (req/s) | 사용자 CPU (µs/요청) | 커널 CPU (µs/요청) | 합계 | 읽기, 쓰기 | `epoll_wait` | 할당(`malloc`) | `clock_gettime` |
|---|---|---|---|---|---|---|---|---|
| Asio, HTTP 직접 처리 | 143,423 | 1.48 | 5.52 | 7.00 | `recv` 1.02, `send` 1 | 0.04 | 0.001 | 0 |
| **itda** | 117,128 | 2.63 | 5.90 | 8.53 | `recv` 1, `send` 1 | 0.017 | 12.0 | 4.0 |
| Beast, 요청별 타임아웃 없음 | 80,065 | 5.87 | 6.84 | 12.71 | `recvmsg` 1, `sendmsg` 1 | 0.031 | 6.0 | 0 |
| Beast (`bench/cpp/beast_http.cpp`) | 73,652 | 6.73 | 7.14 | 13.88 | `recvmsg` 1, `sendmsg` 1 | 0.031 | 6.0 | 2.0 |

(`호출/요청`. 계측 라이브러리를 끼운 실행에서 센 값이고, 처리량과 CPU는 끼우지 않은 실행의 값입니다.)

## 무엇이 차이를 만드는가

**커널 시간은 비슷합니다(5.5~7.1µs).** 요청 하나가 커널에서 쓰는 시간은 서버마다 크게 다르지 않고, itda 표본의 85%가 libc, 즉 시스템 호출입니다(`send` 61%, `recv` 17%). itda와 Beast의 커널 시간 차이 1.2µs는 설명하지 못했습니다. Beast는 `recvmsg`/`sendmsg`로 여러 버퍼를 한 번에 넘기는 형태(Asio는 버퍼가 하나면 `recv`/`send`를 씀)로 보이는데, 이것이 원인이라는 것까지는 확인하지 않았습니다.

**사용자 시간이 Beast의 4~5µs를 설명합니다.** Beast의 표본 36%가 서버 코드에 있고(itda는 10%, 직접 처리한 Asio는 9%), 상위 함수에서 가장 큰 덩어리는 버퍼 시퀀스(`buffers_cat_view`, `buffers_prefix_view`, `buffers_suffix`) 처리로 약 10~13%입니다. 응답을 머리와 본문 여러 조각의 버퍼 시퀀스로 조립해 쓰는 비용으로 보입니다. 그다음이 실행자 타입 소거(`any_executor`) 복사와 파괴, 읽기·쓰기 합성 연산입니다. 나머지는 작은 템플릿 함수가 길게 이어져 있어서 상위 25개에는 서버 코드 표본의 절반만 들어 있습니다. **이 설명은 표본에서 읽은 가설이고, 버퍼 시퀀스만 따로 바꿔 보는 실험으로 확인하지는 않았습니다.** 확인된 것은 "Asio를 그대로 두고 Beast를 빼면 사용자 시간이 6.7µs에서 1.5µs로 줄어든다"까지입니다.

**itda가 직접 처리한 Asio보다 느린 이유는 두 가지가 겹칩니다.**
- 하는 일이 다릅니다. 직접 처리한 서버는 `\r\n\r\n`만 찾고 고정 응답을 씁니다. itda는 요청 줄과 헤더를 해석하고, 크기 제한과 타임아웃을 적용하고, `Response`를 직렬화합니다. 같은 기능이 아니라서 이 차이는 공정한 비교가 아닙니다.
- 구현에 낭비가 있습니다. 요청당 `malloc`이 12회이고 `clock_gettime`이 4회입니다. 직접 처리한 Asio는 코루틴 프레임을 재활용하는 할당기를 써서 할당이 사실상 0회입니다.

## 한계

- **Beast 서버는 문서의 흔한 사용법대로 짰습니다.** 요청마다 `http::request<string_body>`와 `http::response<string_body>`를 새로 만듭니다. 객체를 재사용하거나 `buffer_body`를 쓰는 등 튜닝하면 더 빨라질 수 있습니다. "itda가 Beast보다 빠르다"는 이 사용법에서의 결과이고 Beast의 한계값이 아닙니다.
- 단일 스레드, 연결 64개, 응답 13바이트, 연결 유지 요청만 잰 결과입니다. 요청이 크거나 헤더가 많으면 달라질 수 있습니다.
- 커널 시간에는 같은 머신에서 도는 부하 생성기의 수신 처리(loopback)가 일부 들어갑니다.
- 호출 수는 libc를 거치는 호출만 셉니다. 사용자 공간에서 직접 시스템 호출을 하는 코드는 빠집니다 (이 서버들에는 없음).

## 다음에 할 수 있는 일

itda의 요청당 할당 12회와 `clock_gettime` 4회는 표본과 호출 수로 확인된 개선 대상입니다. 어디서 할당하는지는 아직 찾지 않았습니다.

## 재현

```sh
cmake -S libs/itda/bench -B libs/itda/build-bench/cpp -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build libs/itda/build-bench/cpp
python3 libs/itda/bench/investigate.py --build-dir libs/itda/build-bench --servers itda Boost.Beast "Beast without the per-request timeout" "Asio with hand-written HTTP"
```
