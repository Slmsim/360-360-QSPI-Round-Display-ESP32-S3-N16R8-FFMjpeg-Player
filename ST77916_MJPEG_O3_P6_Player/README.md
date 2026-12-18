# ST77916 MJPEG O3 P6 Player

ESP32-S3 N16R8과 360×360 ST77916 원형 QSPI LCD용 반복 재생 스케치입니다. 전원을 켜면 자동으로 재생합니다. 프로필 선택이나 시리얼 명령은 필요 없습니다.

## 업로드

1. 폴더 전체를 유지한 채 `ST77916_MJPEG_O3_P6_Player.ino`를 Arduino IDE에서 엽니다. JPEGDEC 수정본은 포함돼 있습니다. 라이브러리 관리자에서 **GFX Library for Arduino**를 설치하세요.
2. 보드를 **ESP32S3 Dev Module**로 선택합니다. CPU 240 MHz, Flash Size 16 MB, PSRAM OPI PSRAM, USB CDC On Boot Enabled를 사용합니다. 현재 ESP32 코어와 LittleFS 업로더는 스케치 옆의 `partitions.csv`를 우선 사용하므로 Partition Scheme은 그대로 둬도 됩니다. `build_opt.h`도 스케치 옆에 두세요.
3. **Erase All Flash Before Sketch Upload**를 Disabled로 두고 스케치를 업로드합니다. 이전 P6 실험판과 같은 파티션 및 영상이 보드에 남아 있으면 여기까지 하면 됩니다.
4. 새 보드이거나 영상 또는 파티션을 바꿨다면 시리얼 모니터를 닫고 명령 팔레트에서 **Upload LittleFS to Pico/ESP8266/ESP32**로 `data/`를 업로드합니다. LittleFS 업로더 확장이 필요합니다. 파일시스템 이미지를 교체하므로 기존 파일을 먼저 확인하세요.

### Arduino CLI 프리셋

`sketch.yaml`에 N16R8 보드 설정이 들어 있습니다. ESP32 코어와 **GFX Library for Arduino**가 설치된 Arduino CLI에서 스케치 폴더를 열고 아래 명령을 실행하면 보드 옵션이 자동 적용됩니다.

```sh
arduino-cli compile .
```

Arduino IDE의 Tools 메뉴 설정은 IDE가 스케치 경로별로 따로 기억합니다. 다른 경로에서 열면 다시 선택해야 할 수 있습니다.

## 영상과 재생

- `data/video.mjpeg`에 360×360 baseline JPEG 프레임을 이어 붙인 영상을 넣습니다. 각 프레임은 최대 128 KiB입니다. 부분 전송에는 4:2:0을 사용하세요.
- 기본 `VIDEO_FPS`는 60입니다. 원하는 속도에 맞게 변환 FPS와 같은 값으로 설정하세요. 실제 처리 속도는 영상에 따라 달라집니다.
- LittleFS 파티션은 14.75 MiB이고 파일시스템 관리 공간도 포함합니다. PSRAM에는 최대 7.2 MiB까지 전체 영상을 캐시합니다. 전체 캐시가 어려우면 앞부분을 캐시하고 나머지는 LittleFS에서 읽습니다.
- 첫 바퀴에는 전체 화면을 표시하며 연속된 RGB565 프레임을 비교합니다. 마지막에서 처음으로 돌아가는 구간까지 프레임당 4바이트로 기록합니다. 전원을 다시 켜면 새로 계산합니다.
- 이후에는 변경된 픽셀을 감싸는 8픽셀 격자 직사각형 하나를 보냅니다. 영역이 화면의 90% 이상이면 해당 프레임 전체를 보내고, 동일한 프레임은 LCD 전송을 생략합니다. JPEG 디코딩은 계속합니다.
- 변경 영역 표를 할당할 수 없거나 4:2:0이 아닌 프레임이 있거나 기록된 좌표가 유효하지 않으면 전체 전송으로 재생합니다.

## 시리얼 모니터

115200 baud에서 `LEARN_DONE`의 `ready=1`과 `includes_wrap=1`을 확인하세요. 전체 전송으로 고정되면 `LCD_FALLBACK`에 이유가 표시됩니다. `PLAYBACK_STATS`의 `full`, `partial`, `skip`은 각각 전체 전송, 부분 전송, 전송 생략 횟수입니다. `saved_pct`는 전체 전송 대비 절약한 픽셀 데이터 비율입니다. 약 2초마다 나오는 통계를 끄려면 `REPORT_FRAME_STATS`를 false로 바꾸세요.

## 배선

| LCD | ESP32-S3 GPIO |
|---|---|
| SCL | 17 |
| SDA / IO0 | 4 |
| IO1 / IO2 / IO3 | 5 / 6 / 7 |
| RST | 9 |
| CS | 10 |
| BL | 11 |
| TE | 미연결 |

라이브러리 라이선스는 `licenses/`에 있습니다.
