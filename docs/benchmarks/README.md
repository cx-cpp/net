# 벤치마크

- [itda 개선 전후 비교](itda-tuning.md)
- [p99 지연 분석](p99-analysis.md)
- [TLS 리팩터링 전후 비교](tls-refactor-check.md)
- [결과](results.md): 비교 대상, 측정 방법, 환경과 버전, 수치 (`bench/run.py`가 생성)
- [itda는 왜 Beast보다 빠른가](itda-vs-beast.md): 요청당 CPU, 호출 수, 표본으로 원인을 가른 기록 (`bench/investigate.py`)
- [멀티스레드 비교](threads.md): HTTP는 스레드 1~3개로 itda, Boost.Beast(두 가지 구조), Drogon, Go, hyper를, TCP echo는 스레드 1~2개로 itda, Boost.Asio(두 가지 구조), Go, tokio를 비교 (`bench/threads.py`가 생성)
- `raw/`: 회차별 원본 수치(JSON)
- [벤치마크 코드 설명](../files/bench.md)
- [지표와 함정](../learn/08-benchmarking.md)

## 재현

Ubuntu 24.04에서 확인했습니다. vCPU 5개 이상이 필요합니다.

```sh
sudo apt-get install -y g++ cmake ninja-build libboost-dev libboost-system-dev golang-go cargo wrk libdrogon-dev libjsoncpp-dev uuid-dev zlib1g-dev libssl-dev libc-ares-dev libbrotli-dev libyaml-cpp-dev libpq-dev libsqlite3-dev libmariadb-dev libhiredis-dev
python3 libs/itda/bench/run.py
# 멀티스레드 비교 (HTTP 스레드 1~3개, echo 1~2개, 약 20분, vCPU 6개 필요)
python3 libs/itda/bench/threads.py
# 중단되면 원본 JSON을 지정해 이어서 실행
python3 libs/itda/bench/run.py --resume libs/itda/docs/benchmarks/raw/<파일>.json
# 원본 JSON에서 결과 문서만 다시 생성
python3 libs/itda/bench/run.py --report libs/itda/docs/benchmarks/raw/<파일>.json
```

## 원칙

- 뒤지는 항목도 그대로 게시
- 결과 문서에는 비교 대상, 방법, 조건, 버전을 반드시 포함
- `results.md`는 손으로 고치지 않고 다시 측정해 생성

## 아직 하지 않은 것

서버와 부하 생성기를 다른 머신에서 돌리는 측정, 멀티스레드 비교, 큰 본문, 연결 생성 비용 측정
