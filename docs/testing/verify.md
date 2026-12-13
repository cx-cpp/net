# 검증 서버

기능을 켠 서버를 띄우고 다른 프로그램으로 접속해, **보낸 것·받은 것·통과 여부**를 출력합니다. 단위 테스트는 itda끼리 주고받는 부분이 있어 양쪽이 같은 실수를 하면 통과할 수 있으므로, 여기서는 상대를 따로 둡니다.

## 실행

```bash
cmake -S . -B build -DITDA_TLS=ON -DITDA_ZLIB=ON
cmake --build build -j
python3 libs/itda/verify/check.py build/itda_verify_server
```

`curl`과 `openssl` 명령이 필요합니다. 127.0.0.1의 9300–9303 포트를 사용합니다. `--serve`를 붙이면 검사 뒤에 서버를 켜 둡니다.

## 확인하는 것

| 기능 | 상대 |
|---|---|
| 범위 요청(하나, 여러 개), `Cache-Control` | curl |
| 선택적 클라이언트 인증서, CRL | curl, `openssl`로 만든 인증서 |
| HTTP 클라이언트의 gzip 해제, 본문 크기 제한, CRL | 파이썬 HTTP 서버 |
| `shutdown_send` | 파이썬 TCP 서버 |
| WebSocket 서버의 하위 프로토콜, 압축 | 파이썬으로 따로 작성한 클라이언트 |
| WebSocket 클라이언트 | 파이썬 서버, itda의 `wss` 서버 |
| HTTP/2 클라이언트(ALPN, h2c, 업로드·다운로드, 동시 요청, 거부·GOAWAY) | Node의 `http2` 서버 (`node`가 없으면 건너뜀) |
| HTTP/2 위의 WebSocket(h2c, HTTPS), 잘못된 요청의 거절 | Node의 `http2` 클라이언트 |
| kTLS(TLS 1.2·1.3), TLS 위의 `sendfile`, 전송 중 끊김 | curl, 파이썬 TLS, `/proc/net/tls_stat` (커널 `tls` 모듈이 없으면 건너뜀) |
| 이름 조회와 디스크 읽기를 다른 스레드에서 함 | 서버 프로세스의 스레드 수 |

## 확인하지 않는 것

- 느린 DNS나 느린 디스크에서 루프가 멈추지 않는지. 작업이 다른 스레드에서 실행되는 것만 확인합니다.
- 실제 브라우저와의 WebSocket 압축·하위 프로토콜
- 부하·장시간 동작([soak](soak.md))과 잘못된 입력([퍼징](fuzzing.md))
