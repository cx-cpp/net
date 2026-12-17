# 5. HTTPS와 공개

[1번](01-first-server.md) 서버를 HTTPS로 바꿉니다. OpenSSL 3 개발 패키지가 필요합니다.

## 준비

```sh
sudo apt-get install -y g++ cmake git libssl-dev   # Ubuntu 기준, 한 번만
mkdir https && cd https
```

이 폴더에 `CMakeLists.txt`를 만드세요.

```cmake
cmake_minimum_required(VERSION 3.22)
project(myserver LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(ieum GIT_REPOSITORY https://github.com/ieum-cpp/ieum.git GIT_TAG v0.4.0)
set(ITDA_TLS ON)
FetchContent_MakeAvailable(ieum)

add_executable(myserver main.cpp)
target_link_libraries(myserver PRIVATE ieum::itda ieum::itda_tls)
```

### 첫 빌드

서버 코드를 쓰기 전에 빈 `main.cpp`로 한 번 빌드합니다. 이때 itda를 내려받아 컴파일하므로 시간이 걸립니다.

```sh
echo 'int main() {}' > main.cpp
cmake -S . -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build -j
```

오류 없이 끝나면 itda의 헤더를 쓸 수 있습니다. `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`은 편집기가 헤더를 찾게 해 줍니다.

## 시험용 인증서

```sh
openssl req -x509 -newkey rsa:2048 -nodes -keyout key.pem -out cert.pem -days 30 \
  -subj /CN=localhost -addext "subjectAltName=DNS:localhost,IP:127.0.0.1"
```

## 코드

`main.cpp`의 내용을 아래 코드로 바꾸세요.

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

## 빌드와 실행

`main.cpp`를 저장한 뒤 다시 빌드합니다. 코드를 고칠 때마다 이 명령만 실행하면 됩니다.

```sh
cmake --build build -j
./build/myserver
```

`cert.pem`, `key.pem`이 있는 폴더에서 실행하세요.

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
- itda를 직접 노출하지 말고 리버스 프록시(nginx 등) 뒤에서 실행하세요. 프록시가 HTTPS를 처리하고 itda는 평문 HTTP로 받으면 됩니다.

## nginx 뒤에서 실행하기

같은 컴퓨터의 nginx와는 TCP 대신 Unix 도메인 소켓(파일로 만드는 연결 통로)으로 연결할 수 있습니다. `.host`를 `"unix:경로"`로 쓰면 포트는 사용하지 않습니다.

```cpp
http::run({.host = "unix:/tmp/myserver.sock"}, router);
```

nginx 설정의 `server` 블록 안에 다음을 넣으세요.

```nginx
location / {
    proxy_pass http://unix:/tmp/myserver.sock;
    proxy_http_version 1.1;
    proxy_set_header Host $host;
    proxy_set_header Upgrade $http_upgrade;       # WebSocket
    proxy_set_header Connection $http_connection;  # WebSocket
}
```

`502 Bad Gateway`가 나오면 nginx에 소켓 파일의 쓰기 권한이 있는지 확인하세요. nginx를 다른 사용자(`www-data`)로 실행한다면, 그 사용자를 서버의 그룹에 넣고 서버를 `umask 0007`로 실행하세요.

```sh
sudo usermod -aG "$(id -gn)" www-data && sudo systemctl restart nginx
(umask 0007 && ./build/myserver)
```

자세한 내용은 [TLS 사용법](../usage/07-tls.md)에 있습니다.

---

- 이전: [4. 파일 업로드](04-file-upload.md)
- 목차: [서버 만들기 가이드](README.md)
- 다음: [6. TCP와 UDP 서버](06-tcp-server.md)
