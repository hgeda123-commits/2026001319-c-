#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <time.h>
#include <DHT.h>

// 1. 와이파이 설정
const char* WIFI_SSID = "403CLASS";
const char* WIFI_PASSWORD = "403CLASS";

// 2. 부품 핀 설정 (부저 = D6, 온습도 DATA = D5)
#define BUZZER_PIN D6      // 부저 신호 핀
#define DHT_PIN D5         // 온습도 센서 데이터 핀
#define DHT_TYPE DHT11     // DHT22이면 DHT22로 변경

LiquidCrystal_I2C lcd(0x27, 16, 2);
ESP8266WebServer server(80);
DHT dht(DHT_PIN, DHT_TYPE);

// 3. 티켓피커 상태 변수
struct SiteInfo {
  const char* name;
  const char* label;
  int offsetMs;
};

SiteInfo sites[] = {
  {"NOL Ticket", "NOL 티켓 (인터파크)", 0},
  {"YES24 Ticket", "YES24 티켓", -15},
  {"Ticketlink", "티켓링크", 10},
  {"Melon Ticket", "멜론티켓", -20}
};
const int SITE_COUNT = sizeof(sites) / sizeof(sites[0]);

int currentSiteIdx = 0;
String alarmTime = "20:00:00";
bool alarmEnabled = true;
bool soundMuted = false;

float tempC = NAN;
float humidityPct = NAN;
String currentTempInfo = "온습도 센서 읽는 중...";

// LCD 임시 오버레이 상태 (0: 기본 시계화면, 1: 선택 사이트 5초, 2: 온습도 5초)
int lcdOverlayMode = 0;
unsigned long lcdOverlayUntilMs = 0;
String lcdOverlayLine1 = "";
String lcdOverlayLine2 = "";

// 밀리초(ms) 정밀 동기화용 변수
bool ntpSynced = false;
time_t syncedSec = 0;
unsigned long syncedMillis = 0;
unsigned long lastSensorMs = 0;
unsigned long manualTestUntilMs = 0;

void updateLcd(const String& line1, const String& line2) {
  String l1 = line1;
  String l2 = line2;
  if (l1.length() > 16) l1 = l1.substring(0, 16);
  if (l2.length() > 16) l2 = l2.substring(0, 16);
  while (l1.length() < 16) l1 += " ";
  while (l2.length() < 16) l2 += " ";

  lcd.setCursor(0, 0);
  lcd.print(l1);
  lcd.setCursor(0, 1);
  lcd.print(l2);
}

void syncNtpWithMillis() {
  time_t now = time(nullptr);
  if (now >= 1700000000) {
    if (!ntpSynced || now != syncedSec) {
      syncedSec = now;
      syncedMillis = millis();
      ntpSynced = true;
    }
  }
}

void getCurrentTimeParts(int& hour, int& minute, int& second, int& msec) {
  syncNtpWithMillis();
  if (!ntpSynced) {
    hour = 0;
    minute = 0;
    second = 0;
    msec = millis() % 1000;
    return;
  }

  unsigned long elapsed = millis() - syncedMillis;
  time_t currentEpoch = syncedSec + (elapsed / 1000);
  msec = elapsed % 1000;

  struct tm timeinfo;
  localtime_r(&currentEpoch, &timeinfo);
  hour = timeinfo.tm_hour;
  minute = timeinfo.tm_min;
  second = timeinfo.tm_sec;
}

String getCurrentClockMsStr() {
  int h, m, s, ms;
  getCurrentTimeParts(h, m, s, ms);
  if (!ntpSynced) {
    char waitBuf[16];
    snprintf(waitBuf, sizeof(waitBuf), "--:--:--.%03d", ms);
    return String(waitBuf);
  }
  char buf[16];
  snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03d", h, m, s, ms);
  return String(buf);
}

String getCurrentClockSecStr() {
  int h, m, s, ms;
  getCurrentTimeParts(h, m, s, ms);
  if (!ntpSynced) return "--:--:--";
  char buf[12];
  snprintf(buf, sizeof(buf), "%02d:%02d:%02d", h, m, s);
  return String(buf);
}

int parseTimeToSeconds(const String& hhmmss) {
  int h = 0, m = 0, s = 0;
  sscanf(hhmmss.c_str(), "%d:%d:%d", &h, &m, &s);
  return h * 3600 + m * 60 + s;
}

void setLcdOverlay(int mode, const String& line1, const String& line2, unsigned long durationMs = 5000) {
  lcdOverlayMode = mode;
  lcdOverlayLine1 = line1;
  lcdOverlayLine2 = line2;
  lcdOverlayUntilMs = millis() + durationMs;
  updateLcd(line1, line2);
}

void readSensor() {
  float h = dht.readHumidity();
  float t = dht.readTemperature();
  if (!isnan(h) && !isnan(t)) {
    humidityPct = h;
    tempC = t;
    currentTempInfo = "온도 " + String(tempC, 1) + "°C / 습도 " + String(humidityPct, 0) + "%";
  }
}

void refreshClockLcd() {
  unsigned long nowMs = millis();
  if (lcdOverlayMode != 0) {
    if ((long)(nowMs - lcdOverlayUntilMs) < 0) {
      updateLcd(lcdOverlayLine1, lcdOverlayLine2);
      return;
    } else {
      lcdOverlayMode = 0;
    }
  }

  String l1 = getCurrentClockMsStr();
  String l2 = String(alarmEnabled ? "T:" : "X:") + alarmTime + (soundMuted ? " M" : "");
  updateLcd(l1, l2);
}

void stopBuzzer() {
  digitalWrite(BUZZER_PIN, LOW);
}

void updateBuzzer() {
  if (soundMuted) {
    stopBuzzer();
    return;
  }

  unsigned long ms = millis();
  if ((long)(ms - manualTestUntilMs) < 0) {
    digitalWrite(BUZZER_PIN, HIGH);
    return;
  }

  if (!alarmEnabled || !ntpSynced) {
    stopBuzzer();
    return;
  }

  int h, m, s, msec;
  getCurrentTimeParts(h, m, s, msec);

  long nowSecOfDay = h * 3600L + m * 60L + s;
  long targetSecOfDay = parseTimeToSeconds(alarmTime);
  long secDiff = targetSecOfDay - nowSecOfDay;

  // 자정 넘김 보정
  if (secDiff < -43200L) secDiff += 86400L;
  if (secDiff > 43200L) secDiff -= 86400L;

  // 현재 시각과 목표 시각의 누적 밀리초 차이 (양수: 남은 시간, 0 이하: 타겟 도달 후 경과 시간)
  long diffMs = secDiff * 1000L - msec;

  // 1) 타겟 시각(0초) 도달 시점부터 2초 동안 쭉 울림 (diffMs: 0 -> -2000ms)
  if (diffMs <= 0 && diffMs > -2000L) {
    digitalWrite(BUZZER_PIN, HIGH);
    return;
  }

  // 2) 10초, 8초, 6초, 4초, 2초 전: 해당 초가 시작될 때(msec < 220ms) 짧게 1번씩 울림
  if (msec < 220 && (secDiff == 10 || secDiff == 8 || secDiff == 6 || secDiff == 4 || secDiff == 2)) {
    digitalWrite(BUZZER_PIN, HIGH);
    return;
  }

  stopBuzzer();
}
const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title>티켓피커</title>
  <style>
    body {
      font-family: 'Malgun Gothic', sans-serif;
      text-align: center;
      padding: 16px 20px 24px;
      background-color: #fae9a9;
      color: #222;
      margin: 0;
      min-height: 100vh;
      box-sizing: border-box;
      display: flex;
      flex-direction: column;
      justify-content: center;
      align-items: center;
    }
    .page-wrap {
      width: 100%;
      max-width: 940px;
      margin: 0 auto;
      transform: translateY(-18px);
    }
    .header {
      width: 100%;
      margin: 0 auto 14px;
      display: flex;
      justify-content: space-between;
      align-items: center;
    }
    .header h2 {
      margin: 0;
      font-size: 23px;
      color: #2b2619;
    }
    .help-btn {
      width: 30px;
      height: 30px;
      padding: 0;
      border-radius: 50%;
      background: #4a4332;
      color: #fff;
      font-size: 15px;
      font-weight: bold;
      border: none;
      cursor: pointer;
    }
    .dashboard-grid {
      width: 100%;
      display: grid;
      grid-template-columns: 280px minmax(340px, 1.35fr);
      column-gap: 28px;
      row-gap: 22px;
      align-items: stretch;
    }
    .left-col {
      display: flex;
      flex-direction: column;
      justify-content: space-between;
      gap: 22px;
    }
    .box {
      background: #ffffff;
      padding: 15px 16px;
      border-radius: 12px;
      box-shadow: 0 2px 8px rgba(0,0,0,0.08);
      box-sizing: border-box;
    }
    .box.extra-box {
      flex: 1;
      display: flex;
      flex-direction: column;
      justify-content: center;
    }
    .box.alarm-box {
      background: #f2d8e2;
      padding: 22px 24px;
      display: flex;
      flex-direction: column;
      justify-content: center;
    }
    h3 {
      margin: 0 0 8px;
      font-size: 16px;
      color: #2d2428;
    }
    .alarm-box h3 {
      font-size: 20px;
      margin-bottom: 10px;
    }
    button.main-btn {
      width: 100%;
      padding: 10px;
      margin: 4px 0;
      font-size: 14.5px;
      font-weight: bold;
      border: none;
      border-radius: 8px;
      cursor: pointer;
    }
    .alarm-box button.main-btn {
      padding: 13px;
      font-size: 15.5px;
      margin: 6px 0;
    }
    button.site-btn {
      background: #b2d575;
      color: #1f2e0d;
    }
    button.site-btn.active {
      outline: 2px solid #2b2619;
      filter: brightness(0.95);
    }
    button.alarm-btn {
      background: #ebbccf;
      color: #2d141e;
      border: 1px solid #d49bb2;
    }
    button.test-btn {
      background: #ffe082;
      color: #3a2b00;
      border: 1px solid #e0be55;
    }
    button.mute {
      background: #d3d3d3;
      color: #2b2b2b;
    }
    button.unmute {
      background: #2980b9;
      color: #fff;
    }
    button.temp {
      background: #ffcd9d;
      color: #3a230e;
    }
    button.luck {
      background: #a0c069;
      color: #1b290a;
    }
    .time-inputs {
      display: flex;
      justify-content: center;
      align-items: center;
      gap: 6px;
      margin: 10px 0;
    }
    .time-inputs input {
      font-size: 20px;
      padding: 8px 6px;
      border: 1px solid #d4a6b8;
      background: #fff;
      border-radius: 8px;
      width: 68px;
      text-align: center;
      font-weight: bold;
    }
    .time-sep {
      font-size: 20px;
      font-weight: bold;
      color: #2d2428;
    }
    .status-text {
      font-size: 13.5px;
      color: #444;
      margin: 3px 0;
    }
    .alarm-box .status-text {
      font-size: 15px;
      margin-bottom: 6px;
    }
    .info-box {
      margin-top: 8px;
      padding: 10px;
      border-radius: 8px;
      font-size: 13.5px;
      font-weight: bold;
      display: none;
    }
    .luck-result {
      background: #eafaf1;
      border: 1px solid #a9dfbf;
      color: #145a32;
    }
    .temp-result {
      background: #fff4e5;
      border: 1px solid #f5cba7;
      color: #6e2c00;
    }
    .modal-overlay {
      display: none;
      position: fixed;
      top: 0; left: 0;
      width: 100%; height: 100%;
      background: rgba(0, 0, 0, 0.45);
      z-index: 999;
      align-items: center;
      justify-content: center;
      padding: 16px;
      box-sizing: border-box;
    }
    .modal-box {
      background: #fff;
      width: 100%;
      max-width: 320px;
      border-radius: 12px;
      padding: 18px;
      text-align: left;
      box-shadow: 0 6px 20px rgba(0,0,0,0.2);
      font-size: 13.5px;
      line-height: 1.55;
      color: #333;
    }
    .modal-title {
      font-size: 15px;
      font-weight: bold;
      color: #2b2619;
      margin-bottom: 12px;
      display: flex;
      justify-content: space-between;
      align-items: center;
      border-bottom: 1px solid #eee;
      padding-bottom: 8px;
    }
    .modal-item { margin-bottom: 14px; }
    .close-btn {
      width: 100%;
      padding: 9px;
      border: none;
      border-radius: 6px;
      background: #4a4332;
      color: #fff;
      font-size: 14px;
      font-weight: bold;
      cursor: pointer;
    }
    @media (max-width: 720px) {
      body {
        justify-content: flex-start;
        padding: 14px 16px 20px;
      }
      .page-wrap {
        transform: none;
      }
      .dashboard-grid {
        grid-template-columns: 1fr;
        row-gap: 18px;
      }
      .left-col {
        gap: 18px;
      }
      .box.alarm-box {
        padding: 18px 16px;
      }
    }
  </style>
</head>
<body>
  <div class="page-wrap">
    <div class="header">
      <h2>티켓피커</h2>
      <button class="help-btn" onclick="openHelp()" title="도움말">?</button>
    </div>

    <div id="helpModal" class="modal-overlay" onclick="closeHelp()">
      <div class="modal-box" onclick="event.stopPropagation()">
        <div class="modal-title">
          <span>사용 도움말</span>
          <span style="cursor:pointer; color:#888;" onclick="closeHelp()">✕</span>
        </div>
        <div class="modal-item">- 화면에 표시되는 시간은 각 사이트의 표준 시간으로, 티켓팅을 하는 사이트를 선택하셔야만 보다 명확한 시간이 나타납니다.</div>
        <div class="modal-item">- 목표 시각 10, 8, 6, 4, 2초 전에 알림음이 울린 뒤, 목표 시각(0초)에 2초간 울리고 자동으로 꺼집니다. 조용한 환경을 원하실 경우 소리 끄기를 선택해 주세요.</div>
        <div class="modal-item" style="margin-bottom:16px;">- 티켓팅 시간 설정 후 오랜 시간 뒤에 작동할 경우 시간에 오차가 발생할 수 있으니 꼭 시작 5분 전에 사이트 새로고침을 권장합니다.</div>
        <button class="close-btn" onclick="closeHelp()">확인</button>
      </div>
    </div>

    <div class="dashboard-grid">
      <div class="left-col">
        <div class="box">
          <h3>티켓팅 사이트 선택</h3>
          <p class="status-text">현재 모드: <b id="currentMode">NOL Ticket</b></p>
          <p class="status-text">오차 보정: <b id="offsetMs">0 ms</b></p>
          <button class="main-btn site-btn" id="site-0" onclick="selectSite(0)">NOL 티켓 (인터파크)</button>
          <button class="main-btn site-btn" id="site-1" onclick="selectSite(1)">YES24 티켓</button>
          <button class="main-btn site-btn" id="site-2" onclick="selectSite(2)">티켓링크</button>
          <button class="main-btn site-btn" id="site-3" onclick="selectSite(3)">멜론티켓</button>
        </div>

        <div class="box extra-box">
          <button class="main-btn temp" onclick="showTemp()">오늘의 기온</button>
          <button class="main-btn luck" onclick="showLuck()">🍀 행운의 메세지</button>
          <div id="tempBox" class="info-box temp-result"></div>
          <div id="luckBox" class="info-box luck-result"></div>
        </div>
      </div>

      <div class="box alarm-box">
        <h3>티켓팅 목표 시각 설정</h3>
        <p class="status-text">현재 시각: <b id="nowClock">--:--:--.000</b></p>
        <p class="status-text">알람: <b id="alarmState">ON (20:00:00)</b> / 소리: <b id="soundState">켜짐</b></p>
        <form onsubmit="saveAlarm(event)">
          <div class="time-inputs">
            <input type="number" id="hhInput" min="0" max="23" value="20" required>
            <span class="time-sep">:</span>
            <input type="number" id="mmInput" min="0" max="59" value="00" required>
            <span class="time-sep">:</span>
            <input type="number" id="ssInput" min="0" max="59" value="00" required>
          </div>
          <button class="main-btn alarm-btn" type="submit">목표 시각 저장 및 알람 켜기</button>
        </form>
        <button class="main-btn test-btn" onclick="testBuzzer()">부저 소리 테스트 (2초)</button>
        <button class="main-btn mute" id="muteBtn" onclick="toggleMute()">소리 끄기</button>
      </div>
    </div>
  </div>

  <script>
    const luckMessages = [
      "당신은 오늘 포도알 천국에 빠지실 거에요🍇",
      "당신은 오늘 대기번호 1자리 수를 받을 거에요1️⃣",
      "우와〜 콘서트 1열은 당신의 것❤️",
      "당신은 오늘 올콘 티켓을 잡을 거에요!",
      "가장 큰 행운의 신이 당신에게 깃들길🪽"
    ];

    let isEditingTime = false;

    function pad2(v) {
      return String(Math.max(0, parseInt(v || 0, 10))).padStart(2, '0');
    }

    function renderState(data) {
      document.getElementById('currentMode').innerText = data.siteName;
      document.getElementById('offsetMs').innerText = data.offsetMs + ' ms';
      document.getElementById('nowClock').innerText = data.nowClockMs;
      document.getElementById('alarmState').innerText = (data.alarmEnabled ? 'ON' : 'OFF') + ' (' + data.alarmTime + ')';
      document.getElementById('soundState').innerText = data.soundMuted ? '꺼짐' : '켜짐';

      const hhEl = document.getElementById('hhInput');
      const mmEl = document.getElementById('mmInput');
      const ssEl = document.getElementById('ssInput');
      const anyFocused = (document.activeElement === hhEl || document.activeElement === mmEl || document.activeElement === ssEl);

      if (!isEditingTime && !anyFocused) {
        const parts = (data.alarmTime || '20:00:00').split(':');
        hhEl.value = pad2(parts[0] || 20);
        mmEl.value = pad2(parts[1] || 0);
        ssEl.value = pad2(parts[2] || 0);
      }

      const muteBtn = document.getElementById('muteBtn');
      if (data.soundMuted) {
        muteBtn.innerText = '소리 켜기';
        muteBtn.className = 'main-btn unmute';
      } else {
        muteBtn.innerText = '소리 끄기';
        muteBtn.className = 'main-btn mute';
      }

      for (let i = 0; i < 4; i++) {
        const btn = document.getElementById('site-' + i);
        if (btn) {
          if (i === data.siteIdx) btn.classList.add('active');
          else btn.classList.remove('active');
        }
      }
    }

    async function loadState() {
      const res = await fetch('/api/state');
      const data = await res.json();
      renderState(data);
    }

    async function selectSite(idx) {
      const res = await fetch('/api/site?idx=' + idx, { method: 'POST' });
      const data = await res.json();
      renderState(data);
    }

    async function saveAlarm(e) {
      e.preventDefault();
      isEditingTime = false;
      const h = Math.min(23, Math.max(0, parseInt(document.getElementById('hhInput').value || 0, 10)));
      const m = Math.min(59, Math.max(0, parseInt(document.getElementById('mmInput').value || 0, 10)));
      const s = Math.min(59, Math.max(0, parseInt(document.getElementById('ssInput').value || 0, 10)));
      const t = pad2(h) + ':' + pad2(m) + ':' + pad2(s);

      const res = await fetch('/api/alarm?time=' + encodeURIComponent(t), { method: 'POST' });
      const data = await res.json();
      renderState(data);
      alert('목표 시각 저장됨 (' + t + ')');
    }

    async function testBuzzer() {
      await fetch('/api/buzzer-test', { method: 'POST' });
    }

    async function toggleMute() {
      const res = await fetch('/api/mute', { method: 'POST' });
      const data = await res.json();
      renderState(data);
    }

    async function showTemp() {
      const res = await fetch('/api/temp');
      const data = await res.json();
      const box = document.getElementById('tempBox');
      box.innerText = data.temp;
      box.style.display = 'block';
    }

    function showLuck() {
      const idx = Math.floor(Math.random() * luckMessages.length);
      const box = document.getElementById('luckBox');
      box.innerText = luckMessages[idx];
      box.style.display = 'block';
    }

    function openHelp() {
      document.getElementById('helpModal').style.display = 'flex';
    }
    function closeHelp() {
      document.getElementById('helpModal').style.display = 'none';
    }

    window.addEventListener('DOMContentLoaded', () => {
      ['hhInput', 'mmInput', 'ssInput'].forEach(id => {
        const el = document.getElementById(id);
        el.addEventListener('focus', () => { isEditingTime = true; });
        el.addEventListener('input', () => { isEditingTime = true; });
        el.addEventListener('blur', () => { isEditingTime = false; });
      });
      loadState();
      setInterval(loadState, 1000);
    });
  </script>
</body>
</html>
)rawliteral";

String buildStateJson() {
  String json = "{";
  json += "\"siteIdx\":" + String(currentSiteIdx) + ",";
  json += "\"siteName\":\"" + String(sites[currentSiteIdx].name) + "\",";
  json += "\"offsetMs\":" + String(sites[currentSiteIdx].offsetMs) + ",";
  json += "\"nowClockMs\":\"" + getCurrentClockMsStr() + "\",";
  json += "\"nowClock\":\"" + getCurrentClockSecStr() + "\",";
  json += "\"alarmTime\":\"" + alarmTime + "\",";
  json += "\"alarmEnabled\":" + String(alarmEnabled ? "true" : "false") + ",";
  json += "\"soundMuted\":" + String(soundMuted ? "true" : "false");
  json += "}";
  return json;
}

void handleRoot() {
  server.send_P(200, "text/html", INDEX_HTML);
}

void handleApiState() {
  server.send(200, "application/json", buildStateJson());
}

void handleApiSite() {
  if (server.hasArg("idx")) {
    int idx = server.arg("idx").toInt();
    if (idx >= 0 && idx < SITE_COUNT) {
      currentSiteIdx = idx;
      setLcdOverlay(1, "SITE SELECTED", sites[currentSiteIdx].name, 5000);
    }
  }
  server.send(200, "application/json", buildStateJson());
}

void handleApiAlarm() {
  if (server.hasArg("time")) {
    String t = server.arg("time");
    t.trim();
    int h = 0, m = 0, s = 0;
    if (sscanf(t.c_str(), "%d:%d:%d", &h, &m, &s) >= 2) {
      if (h >= 0 && h < 24 && m >= 0 && m < 60 && s >= 0 && s < 60) {
        char buf[12];
        snprintf(buf, sizeof(buf), "%02d:%02d:%02d", h, m, s);
        alarmTime = String(buf);
        alarmEnabled = true;
        Serial.println("[ALARM SET] " + alarmTime);
        lcdOverlayMode = 0;
        refreshClockLcd();
      }
    }
  }
  server.send(200, "application/json", buildStateJson());
}

void handleApiMute() {
  soundMuted = !soundMuted;
  if (soundMuted) {
    manualTestUntilMs = 0;
    stopBuzzer();
  }
  refreshClockLcd();
  server.send(200, "application/json", buildStateJson());
}

void handleApiBuzzerTest() {
  if (!soundMuted) {
    manualTestUntilMs = millis() + 2000;
  }
  server.send(200, "application/json", buildStateJson());
}

void handleApiTemp() {
  readSensor();
  String json = "{\"temp\":\"" + currentTempInfo + "\"}";
  server.send(200, "application/json", json);

  String tStr = isnan(tempC) ? "--.-C" : (String(tempC, 1) + "C");
  String hStr = isnan(humidityPct) ? "--%" : (String(humidityPct, 0) + "%");
  setLcdOverlay(2, "TEMP & HUMIDITY", "T:" + tStr + " H:" + hStr, 5000);
}

void setup() {
  Serial.begin(115200);
  pinMode(BUZZER_PIN, OUTPUT);
  stopBuzzer();

  dht.begin();
  Wire.begin(D2, D1); // SDA = D2, SCL = D1

  lcd.init();
  lcd.backlight();
  updateLcd("WiFi Connecting", WIFI_SSID);

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  unsigned long startAttempt = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 20000) {
    delay(500);
    Serial.print(".");
  }

  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    configTime(9 * 3600, 0, "pool.ntp.org", "time.nist.gov");
    String ipStr = WiFi.localIP().toString();
    Serial.println("Connected! IP: " + ipStr);
    updateLcd("WiFi Connected!", ipStr);
    delay(2000);
    readSensor();
    refreshClockLcd();
  } else {
    Serial.println("WiFi Failed");
    updateLcd("WiFi Failed!", "Check SSID/PW");
  }

  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/state", HTTP_GET, handleApiState);
  server.on("/api/site", HTTP_POST, handleApiSite);
  server.on("/api/alarm", HTTP_POST, handleApiAlarm);
  server.on("/api/mute", HTTP_POST, handleApiMute);
  server.on("/api/buzzer-test", HTTP_POST, handleApiBuzzerTest);
  server.on("/api/temp", HTTP_GET, handleApiTemp);

  server.begin();
  Serial.println("HTTP server started");
}

void loop() {
  server.handleClient();

  unsigned long nowMs = millis();
  if (nowMs - lastSensorMs >= 3000) {
    lastSensorMs = nowMs;
    readSensor();
  }

  refreshClockLcd();
  updateBuzzer();
}