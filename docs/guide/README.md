# 서버 만들기 가이드

itda로 서버를 처음부터 만드는 문서입니다. 먼저 1번을 따라 하고, 그다음은 필요한 것을 골라 읽으세요. 모든 장은 `CMakeLists.txt` 만들기, 첫 빌드, `main.cpp` 작성, 다시 빌드 순서이며 그 장만 보고 만들 수 있습니다.

| 문서 | 만드는 것 |
|---|---|
| [1. 첫 서버](01-first-server.md) | 프로젝트 설정, 인사하는 서버 |
| [2. REST API](02-rest-api.md) | 할 일 목록 API (조회, 추가, 수정, 삭제) |
| [3. 채팅](03-websocket-chat.md) | WebSocket 채팅과 HTML 페이지 |
| [4. 파일 업로드](04-file-upload.md) | 큰 파일 받기와 내려주기 |
| [5. HTTPS와 공개](05-https.md) | 인증서, HTTP/2, 다른 컴퓨터의 접속 |
| [6. TCP와 UDP 서버](06-tcp-server.md) | HTTP가 아닌 줄 단위 프로토콜, 데이터그램 |
| [7. 합친 서버](07-all-in-one.md) | 2–6번을 프로그램 하나로 |
| [8. 빠르게 만들기](08-performance.md) | 응답 압축, 멀티스레드, 블로킹 작업, io_uring |
| [9. 다른 서버 호출하기](09-client.md) | HTTP와 WebSocket 클라이언트 |
| [10. 서비스에 올리기](10-service.md) | 가입과 로그인, 시도 제한, 업로드 폼, 올리기 전 점검 |
| [11. 개인 파일 서버](11-file-server.md) | 빈 폴더에서 계속 켜 두는 서버까지: 로그인, 파일 올리기와 내려받기, HTTPS |

필요한 것: Linux, C++20 컴파일러(GCC 13 또는 clang 18에서 확인), CMake 3.22 이상, git. 5번과 7번은 OpenSSL 3 개발 패키지가, 7번과 8번은 zlib 개발 패키지가 더 필요합니다. 10번과 11번도 OpenSSL 3이 필요합니다.

함수와 옵션의 자세한 설명은 [사용법](../usage/README.md)에 있습니다.
