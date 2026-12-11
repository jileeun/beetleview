# BeetleView (비틀뷰)

Windows용 가벼운 미디어 뷰어입니다. C++로 작성했고, 외부 라이브러리 없이 Windows 기본 API(Win32, Direct2D, WIC, Media Foundation)만 사용합니다.

## 지금 되는 기능

- **이미지**: JPG, PNG, BMP, TIFF, ICO, WebP, HEIC/AVIF(Windows 코덱이 설치된 경우), JXR, DDS
  - EXIF 회전 정보 자동 적용, 투명도 지원
  - 마우스 휠 확대/축소(커서 위치 기준), 드래그로 이동, 창 맞춤 / 원본 크기
- **GIF**: 애니메이션 재생(프레임 합성·disposal 처리), 일시정지, 프레임 단위 이동
- **동영상**: MP4, MOV, MKV, WMV, AVI, WebM 등 Media Foundation이 지원하는 형식
  - 재생/일시정지, 진행 바 클릭·드래그로 탐색, 볼륨/음소거
- 같은 폴더의 파일을 이름순(자연 정렬)으로 넘겨보기
- 파일 끌어다 놓기, 열기 대화상자, 명령줄 인자로 열기
- 전체 화면, 고해상도(DPI) 대응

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
| 동영상 탐색 (5초) | `←` / `→` |
| 볼륨 / 음소거 | `↑` / `↓`, 마우스 휠 / `M` |
| 전체 화면 | `F`, `F11`, `Alt+Enter`, 더블클릭 (`Esc`로 나가기) |
| 도움말 | `F1` |

## 빌드

Visual Studio 2022의 **"C++를 사용한 데스크톱 개발"** 워크로드가 필요합니다.

```powershell
.\build.bat          # 릴리스 빌드 → build\BeetleView.exe
.\build.bat debug    # 디버그 빌드
```

CMake를 쓸 경우:

```powershell
cmake -B out -G "Visual Studio 17 2022"
cmake --build out --config Release
```

## 로드맵

- [ ] 화면 캡처 (전체 화면 / 창 / 영역)
- [ ] 화면 녹화 (MP4, GIF)
- [ ] 이미지 회전·저장, 클립보드 복사
- [ ] 썸네일 목록
- [ ] 앱 아이콘 및 파일 연결

## 구조

```
src/main.cpp      앱 전체 (창, 렌더링, 이미지/GIF/동영상 로더)
build.bat         MSVC 빌드 스크립트
CMakeLists.txt    CMake 빌드 설정
```
