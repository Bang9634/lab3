# Lab3 쓰레드, 소켓 및 GUI 프로그래밍

아래 명령은 모두 레포 최상위 디렉터리에서 실행한다. 실행 파일은 `bin/`, 실습 중 생기는 파일은 `work/`, 메신저 서버 데이터는 `data/`에 생성된다.

## 준비와 빌드

```bash
sudo apt install build-essential gdb git pkg-config libgtk-4-dev libcrypt-dev curl
make -j"$(nproc)"
```

**그림 1** `make` 결과와 `ls bin` 화면.

## 쓰레드 함수

```bash
./bin/thread_demo
```

생성과 결합(인자, 반환값), 분리된 쓰레드, 취소와 정리 핸들러, 뮤텍스 유무에 따른 카운터 결과, 읽기-쓰기 잠금을 차례로 실행한다.

**그림 2** `total = 500500`, `PTHREAD_CANCELED`, 뮤텍스 없는 카운터가 2000000보다 작게 나온 화면.

## 제한 버퍼

```bash
./bin/bounded_buffer -p 3 -c 2 -n 6 -b 4 -d 50
./bin/bounded_buffer -p 8 -c 8 -n 500 -b 3 -d 0 | tail -n 13
```

옵션은 `-p` 생산자 수, `-c` 소비자 수, `-n` 생산자당 항목 수, `-b` 버퍼 크기, `-d` 최대 지연(ms)이다. 버퍼는 뮤텍스 하나와 조건변수 두 개(`not_full`, `not_empty`)로 보호한다. 생산자가 모두 끝나면 버퍼를 닫고 소비자는 남은 항목을 비운 뒤 종료한다. 마지막에 생산·소비 개수와 합계, 최대 점유, 생산자별 순서를 비교한다.

**그림 3** 생산과 소비가 섞인 출력과 `result: PASS`.

## 부모·자식 쓰레드 번갈아 출력

```bash
./bin/hello_turn 3
```

인자는 쓰레드별 출력 횟수이고 0이면 계속 출력한다. 이진 플래그 `turn` 하나를 뮤텍스로 보호하고, 차례가 아닌 쓰레드는 조건변수에서 기다린다.

**그림 4** 1초 간격으로 `hello child`와 `hello parent`가 번갈아 나오는 화면.

## 소켓

터미널 두 개를 사용한다.

```bash
./bin/tcp_echo_server        # 9001
./bin/tcp_echo_client
./bin/udp_echo_server        # 9002
./bin/udp_echo_client
```

TCP 서버는 연결마다 `fork`한 자식이 에코를 처리한다. UDP 서버는 받은 문자열을 대문자로 돌려준다.

**그림 5** TCP, UDP 서버와 클라이언트 화면.

## 다중 클라이언트 채팅

```bash
./bin/chat_server                          # 9003
./bin/chat_client 127.0.0.1 9003 alice     # 터미널마다 이름을 바꿔 2~3개
```

서버는 `epoll`, 클라이언트는 `select`를 사용한다. 명령은 `/nick 이름`, `/who`, `/help`, `/quit`이다.

**그림 6** 세 클라이언트의 대화, `/who`, 퇴장 알림.

## 웹 서버

```bash
./bin/web_server 8080 www
```

브라우저에서 `http://localhost:8080/`의 GET, POST 폼을 사용한다. 터미널에서는 다음과 같이 확인한다.

```bash
curl -i http://localhost:8080/hello.txt
curl "http://localhost:8080/cgi-bin/form.cgi?name=lab3&course=OSS"
curl --data-urlencode "title=Lab3" --data-urlencode "message=a&b" http://localhost:8080/cgi-bin/form.cgi
curl --data "x=1&y=2" "http://localhost:8080/cgi-bin/env.sh?q=1"
```

연결마다 쓰레드 하나가 요청을 처리한다. `/cgi-bin/` 아래 파일은 CGI로 실행하며, POST 본문은 CGI의 표준 입력으로 전달한다. `form.cgi`는 `src/cgi_form.c`를 빌드한 것이다.

**그림 7** POST 결과 페이지와 서버 로그.

## GTK 위젯

```bash
./bin/gtk_demo
```

**그림 8** 이름 입력, 클릭 횟수, 체크 박스, 스위치, 대화상자를 사용한 화면.

## 파일 편집 프로그램

```bash
./bin/text_editor work/sample.txt
```

새 파일(Ctrl+N), 열기(Ctrl+O), 저장(Ctrl+S), 다른 이름으로 저장(Ctrl+Shift+S), 끝내기(Ctrl+Q)를 지원한다. 수정하면 제목에 `*`가 붙고, 저장하지 않고 닫으면 저장 여부를 묻는다.

**그림 9** 파일을 수정한 화면과 저장 확인 대화상자.

## 팀 과제 GUI 메신저

```bash
./bin/messenger_server                 # 9100
./bin/messenger_gui                    # 다른 PC에서는 messenger_gui 서버IP 9100
```

회원가입 후 로그인하면 `lobby` 방에 들어간다. 방 만들기와 이동, 방별 채팅, 파일 보내기와 받기를 지원한다. 사용자 정보는 `data/users.txt`에 비밀번호 해시로 저장되고, 올린 파일은 `data/files/`에 저장된다. 프로토콜은 `src/messenger.h`에 정리했다.

**그림 10** 두 사용자의 채팅과 파일 전송 화면.

## 로컬 커밋과 보고서 반영

```bash
git status --short
git log --oneline
```

**그림 11** 커밋 이력과 작업 트리 상태. 보고서에 제출일, 실행 환경, 결과 사진, 커밋 주소, 팀 분담과 검토 소감을 채운다.
