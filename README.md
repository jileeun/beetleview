# BeetleView (비틀뷰)

<img src="assets/beetleview.png" width="96" alt="BeetleView 아이콘">

**현재 버전: 0.6.0** · 변경 내역은 [CHANGELOG.md](CHANGELOG.md)

Windows용 가벼운 미디어 뷰어 + 화면 캡처 도구입니다. C++로 작성했고, 외부 라이브러리 없이 Windows 기본 API(Win32, Direct2D, WIC, Media Foundation)만 사용합니다.

## 설치

`BeetleView-<버전>.msi`를 실행하면 설치됩니다(관리자 권한 확인 창이 한 번 뜹니다).

- 설치 위치: `C:\Program Files\BeetleView`
- 시작 메뉴에 **BeetleView (비틀뷰)** 바로 가기 → Windows 검색에서 `beetle` 또는 `비틀`로 찾을 수 있습니다
- 새 버전 MSI를 실행하면 기존 버전을 자동으로 업그레이드합니다 (트레이에서 실행 중이면 닫았다가 다시 시작)
- 제거: 설정 → 앱 → 설치된 앱 → BeetleView (비틀뷰) → 제거

## 지금 되는 기능

- **이미지**: JPG, PNG, BMP, TIFF, ICO, WebP, HEIC/AVIF(Windows 코덱이 설치된 경우), JXR, DDS
  - EXIF 회전 정보 자동 적용, 투명도 지원
  - 마우스 휠 확대/축소(커서 위치 기준), 드래그로 이동, 창 맞춤 / 원본 크기
- **GIF**: 애니메이션 재생(프레임 합성·disposal 처리), 일시정지, 프레임 단위 이동
  - 아래 진행 바: 재생/일시정지 버튼, 클릭·드래그로 원하는 위치로 이동, 경과 시간과 프레임 번호 표시
- **동영상**: MP4, MOV, MKV, WMV, AVI, WebM 등 Media Foundation이 지원하는 형식
  - 재생/일시정지, 진행 바 클릭·드래그로 탐색, 볼륨/음소거
- 같은 폴더의 파일을 이름순(자연 정렬)으로 넘겨보기
- 파일 끌어다 놓기, 열기 대화상자, 명령줄 인자로 열기
- 전체 화면, 고해상도(DPI) 대응
- **화면 캡처** (PicPick 기본 단축키와 동일)
  - 전체 화면, 활성 창, 창 선택, 영역, 고정 영역, 창 컨트롤, 자유형, 마지막 캡처 반복
  - 선택 화면: 화면 정지 + 바깥 어둡게, 6배 돋보기(격자·좌표·색상), 크기 표시
  - 캡처 후: `그림\BeetleView`에 PNG 자동 저장(예: `2026-12-11 23 05 03.png`), 클립보드 복사, 뷰어에 표시
  - 옵션(우클릭 → 캡처 옵션): 지연 시간, 마우스 커서 포함, 캡처 전 창 숨기기, 자동 저장, 클립보드 복사, 고정 영역 크기, 저장 폴더
- **트레이 상주**
  - 창을 닫아도 알림 영역(트레이)에 남아서, 다른 프로그램을 쓰는 중에도 캡처 단축키(PrtSc 등)가 동작
  - 트레이 아이콘 클릭: 창 열기 · 우클릭: 캡처, 녹화, 옵션, 종료
  - Windows 시작 시 자동 실행(트레이로 시작) 옵션 — 우클릭 → 프로그램 설정
- **화면 녹화** (MP4 H.264 / GIF 애니메이션)
  - 녹화 영역: 전체 화면(마우스가 있는 모니터), 영역(드래그·클릭하면 창), 창 선택, 고정 영역
  - 3-2-1 카운트다운, 영역 테두리, 컨트롤 바(경과 시간 · 일시정지 · 중지) — 테두리와 바는 녹화에 찍히지 않음
  - 마우스 커서 포함, 클릭 강조(왼쪽 노란 원 · 오른쪽 파란 원), 프레임 속도 MP4 10~60fps · GIF 10~30fps (기본 MP4 30 · GIF 15)
  - 녹화가 끝나면 `동영상\BeetleView`에 저장하고 바로 뷰어에서 재생

## 단축키

| 동작 | 키 |
|---|---|
| 열기 | `Ctrl+O`, 파일을 창에 끌어다 놓기 |
| 이전 / 다음 파일 | `←` / `→` (동영상에서는 `PgUp` / `PgDn`) |
| 처음 / 마지막 파일 | `Home` / `End` |
| 확대 / 축소 | 마우스 휠, `+` / `-` |
| 창에 맞춤 / 원본 크기 | `0` / `1` |
| 재생 / 일시정지 (GIF, 동영상) | `Space`, 영상 클릭 |
| GIF 프레임 이동 | `,` / `.` |
| GIF·동영상 위치 이동 | 아래 진행 바 클릭 · 드래그 |
| 동영상 탐색 (5초) | `←` / `→` |
| 볼륨 / 음소거 | `↑` / `↓`, 마우스 휠 / `M` |
| 전체 화면 | `F`, `F11`, `Alt+Enter`, 더블클릭 (`Esc`로 나가기) |
| 처음 화면으로 | `Ctrl+N` |
| 클립보드에 복사 / 다른 이름으로 저장 | `Ctrl+C` / `Ctrl+S` |
| 메뉴 (캡처, 옵션, 저장, 정보) | 우클릭 |
| 도움말 | `F1` |

### 화면 캡처 (BeetleView가 실행 중이거나 트레이에 있으면 어디서나 동작)

| 캡처 | 키 |
|---|---|
| 전체 화면 | `PrtSc` |
| 활성 창 | `Alt+PrtSc` |
| 영역 (드래그, 클릭하면 창) | `Shift+PrtSc` |
| 고정 영역 | `Ctrl+Shift+PrtSc` |
| 창 컨트롤 | `Ctrl+PrtSc` |
| 자유형 | `Ctrl+Shift+Alt+PrtSc` |
| 창 선택 / 마지막 캡처 반복 | 우클릭 → 화면 캡처 |

### 화면 녹화

| 동작 | 키 |
|---|---|
| 영역 녹화 시작 (BeetleView 창에서) | `Ctrl+R` |
| 전체 화면 / 창 / 고정 영역 녹화 | 우클릭 → 화면 녹화 |
| 녹화 중지 (카운트다운 중에는 취소) | `F9`, 컨트롤 바의 중지 |
| 일시정지 / 계속 | `Shift+F9`, 컨트롤 바의 일시정지 |

녹화 중에만 `F9`를 사용합니다. MP4는 한 변 4096px 이하, 전체 4096 × 2304 픽셀 이하까지 녹화할 수 있고, 소리는 아직 녹음하지 않습니다.

선택 중: 방향키 1px 이동(`Shift`와 함께 10px), `Enter` 확인, `Esc`·우클릭 취소.
다른 프로그램(캡처 도구, OneDrive 등)이 `PrtSc`를 쓰고 있으면 단축키 등록에 실패했다는 알림이 뜹니다. 이때는 우클릭 메뉴로 캡처하거나 Windows 설정 → 접근성 → 키보드의 "Print Screen 키를 사용하여 화면 캡처 열기"를 끄세요.

## 빌드

Visual Studio 2022의 **"C++를 사용한 데스크톱 개발"** 워크로드가 필요합니다.

```powershell
.\build.bat          # 릴리스 빌드 → build\BeetleView.exe
.\build.bat debug    # 디버그 빌드
```

설치 파일(MSI) 만들기 — .NET SDK가 필요합니다(WiX Toolset 5는 빌드할 때 NuGet에서 자동으로 받습니다):

```powershell
.\installer\build-msi.bat   # → build\installer\BeetleView-<버전>.msi
```

CMake를 쓸 경우:

```powershell
cmake -B out -G "Visual Studio 17 2022"
cmake --build out --config Release
```

## 로드맵

- [x] 화면 캡처 (전체 화면 / 창 / 영역 / 고정 영역 / 창 컨트롤 / 자유형) — 0.2.0
- [ ] 스크롤 캡처
- [x] 화면 녹화 (MP4, GIF) — 0.3.0
- [ ] 녹화 소리 (시스템 소리, 마이크)
- [ ] 캡처 이미지 편집 (자르기, 도형, 텍스트)
- [x] 트레이 아이콘 상주 — 0.5.0
- [ ] 이미지 회전
- [ ] 썸네일 목록
- [x] 앱 아이콘 — 0.4.1
- [ ] 파일 연결

## 구조

```
src/main.cpp      창, 렌더링, 이미지/GIF/동영상 로더, 메뉴, 설정, 저장/클립보드
src/capture.*     화면 캡처 (화면 grab, 선택 오버레이, 돋보기)
src/recorder.*    화면 녹화 (MP4/GIF 인코딩 스레드, 카운트다운, 테두리, 컨트롤 바)
src/version.h     버전 번호 (기능/변경마다 올림)
src/beetleview.rc exe 버전 정보 리소스
assets/           앱 아이콘 (make_icon.py로 생성 → beetleview.ico, beetleview.png)
build.bat         MSVC 빌드 스크립트
installer/        MSI 설치 파일 (WiX: Package.wxs, BeetleView.Installer.wixproj, build-msi.bat)
CMakeLists.txt    CMake 빌드 설정
```
