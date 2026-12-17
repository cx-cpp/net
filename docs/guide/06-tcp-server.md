# 6. TCP와 UDP 서버

HTTP가 아닌 자체 프로토콜이 필요할 때 TCP를 직접 다룹니다. 여기서는 한 줄을 받으면 그대로 돌려주는 서버를 만듭니다.

## 준비

```sh
sudo apt-get install -y g++ cmake git   # Ubuntu 기준, 한 번만
mkdir echo && cd echo
```

이 폴더에 `CMakeLists.txt`를 만드세요.

```cmake
cmake_minimum_required(VERSION 3.22)
project(myserver LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(ieum GIT_REPOSITORY https://github.com/ieum-cpp/ieum.git GIT_TAG v0.4.0)
FetchContent_MakeAvailable(ieum)

add_executable(myserver main.cpp)
target_link_libraries(myserver PRIVATE ieum::itda)
```

### 첫 빌드

서버 코드를 쓰기 전에 빈 `main.cpp`로 한 번 빌드합니다. 이때 itda를 내려받아 컴파일하므로 시간이 걸립니다.

```sh
echo 'int main() {}' > main.cpp
cmake -S . -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build -j
```

오류 없이 끝나면 itda의 헤더를 쓸 수 있습니다. `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`은 편집기가 헤더를 찾게 해 줍니다.

## TCP 코드

`main.cpp`의 내용을 아래 코드로 바꾸세요.

```cpp
#include <ieum/itda/tcp.hpp>
#include <array>
#include <string>

namespace itda = ieum::itda;

itda::Async<> session(itda::TcpStream stream) {
    std::array<char, 1024> chunk;
    std::string pending;
    while (auto n = co_await stream.read_some(std::as_writable_bytes(std::span(chunk)), itda::Clock::now() + std::chrono::seconds(60))) {
        pending.append(chunk.data(), n);
        for (auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
            const std::string line = pending.substr(0, end + 1);
            pending.erase(0, end + 1);
            co_await stream.write_all(line);
        }
        if (pending.size() > 4096) co_return;   // 너무 긴 줄은 끊습니다
    }
}

itda::Async<> serve(itda::EventLoop &loop, itda::TcpListener &listener) {
    while (true) loop.spawn(session(co_await listener.accept()));
}

int main() {
    itda::EventLoop loop;
    itda::TcpListener listener(loop, "127.0.0.1", 9000);
    loop.spawn(serve(loop, listener));
    loop.run();
}
```

## 빌드와 실행

`main.cpp`를 저장한 뒤 다시 빌드합니다. 코드를 고칠 때마다 이 명령만 실행하면 됩니다.

```sh
cmake --build build -j
./build/myserver
```

## 확인

```console
$ printf 'hello\n' | nc -q1 127.0.0.1 9000
hello
```

## 알아 둘 것

- TCP에는 메시지 경계가 없습니다. 한 번의 `read_some`이 한 줄이라고 가정하지 말고 위처럼 모아서 자르세요.
- `read_some`이 0을 반환하면 상대가 전송을 끝낸 것입니다.
- 60초 동안 받은 것이 없으면 예외가 발생하고 그 연결이 닫힙니다.

## UDP

UDP는 연결 없이 데이터그램(한 덩어리의 메시지)을 주고받습니다. 도착이 보장되지 않는 대신 가볍습니다. 받은 것을 그대로 돌려주는 서버입니다. `main.cpp`를 아래 코드로 바꾸고 `cmake --build build -j`로 다시 빌드한 뒤 `./build/myserver`를 실행하세요.

```cpp
#include <ieum/itda/udp.hpp>

namespace itda = ieum::itda;

itda::Async<> echo(itda::UdpSocket &socket) {
    while (true) {
        const auto in = co_await socket.receive();
        co_await socket.send_to(in.data, in.host, in.port);
    }
}

int main() {
    itda::EventLoop loop;
    itda::UdpSocket socket(loop, "127.0.0.1", 9001);
    loop.spawn(echo(socket));
    loop.run();
}
```

```console
$ printf 'hello\n' | nc -u -w1 127.0.0.1 9001
hello
```

- 한 번의 `receive`가 데이터그램 하나입니다. TCP처럼 모아서 자를 필요가 없습니다.
- 데이터그램은 사라지거나 순서가 바뀔 수 있습니다. 반드시 전달해야 하면 TCP를 쓰세요.

자세한 내용은 [TCP 사용법](../usage/03-tcp.md)에 있습니다.

---

- 이전: [5. HTTPS와 공개](05-https.md)
- 목차: [서버 만들기 가이드](README.md)
- 다음: [7. 합친 서버](07-all-in-one.md)
