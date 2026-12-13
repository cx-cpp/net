# 5. HTTPS와 공개

[1번](01-first-server.md) 서버를 HTTPS로 바꿉니다. OpenSSL 3 개발 패키지가 필요합니다.

```sh
sudo apt-get install -y libssl-dev
```

## 빌드 설정

`CMakeLists.txt`에서 `FetchContent_MakeAvailable` 위에 옵션을 켜고 `ieum::itda_tls`를 링크하세요.

```cmake
cmake_minimum_required(VERSION 3.22)
project(myserver LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(ieum GIT_REPOSITORY https://github.com/dvdsvds/ieum.git GIT_TAG main)
set(ITDA_TLS ON)
FetchContent_MakeAvailable(ieum)

add_executable(myserver main.cpp)
target_link_libraries(myserver PRIVATE ieum::itda ieum::itda_tls)
```

## 시험용 인증서

```sh
openssl req -x509 -newkey rsa:2048 -nodes -keyout key.pem -out cert.pem -days 30 \
  -subj /CN=localhost -addext "subjectAltName=DNS:localhost,IP:127.0.0.1"
```

## 코드

`main.cpp`:

```cpp
#include <ieum/itda/http.hpp>
#include <ieum/itda/tls.hpp>

namespace http = ieum::itda::http;

http::Response hello() { return http::Response::text("hello\n"); }

int main() {
    http::Router router;
    router.get("/", hello);
    http::run({.port = 8443, .certificate = "cert.pem", .private_key = "key.pem"}, router);
}
```

## 확인

```console
$ curl --cacert cert.pem https://localhost:8443/
hello
```

브라우저로 열면 시험용 인증서라 경고가 뜹니다. HTTP/2는 따로 할 일 없이 사용합니다.

## 다른 컴퓨터에서 접속하기

기본은 이 컴퓨터에서만 접속됩니다. `.host = "0.0.0.0"`을 맨 앞에 지정하세요.

```cpp
http::run({.host = "0.0.0.0", .port = 8443, .certificate = "cert.pem", .private_key = "key.pem"}, router);
```

인터넷에 공개할 때는 다음을 지키세요.

- 인증 기관이 발급한 인증서를 사용하세요.
- itda를 직접 노출하지 말고 리버스 프록시(nginx 등) 뒤에서 실행하세요. 프록시 뒤에서는 itda를 `127.0.0.1`의 평문 HTTP로 두고 프록시가 HTTPS를 처리하면 됩니다.

자세한 내용은 [TLS 사용법](../usage/07-tls.md)에 있습니다.

---

- 이전: [4. 파일 업로드](04-file-upload.md)
- 목차: [서버 만들기 가이드](README.md)
- 다음: [6. TCP 서버](06-tcp-server.md)
