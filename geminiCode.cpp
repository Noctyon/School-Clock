// ============ CONST ============
#define DHT_PIN D5
#define BUZ_PIN D6
#define LED_PIN D7
#define LED_IN_SEGMENT 3          //  WS2811 - 1,  WS2812 - 3

#include <Arduino.h>
#include <Adafruit_NeoPixel.h>
#include "DHT.h"
#include <GyverDS3231.h>
#include <LittleFS.h>
#include <GyverDBFile.h>
#include <FileData.h>
#include <SettingsGyver.h>
#include <ESP8266WiFi.h>
#include <WiFiUdp.h>
#include <DNSServer.h>

GyverDS3231 rtc(1);

DHT dht(DHT_PIN, DHT11);

Adafruit_NeoPixel CL(29 * LED_IN_SEGMENT, LED_PIN, NEO_GRB + NEO_KHZ800);

GyverDBFile db(&LittleFS, "/WiFi.set", 1000);

SettingsGyver sett("Розумний шкільний годинник", &db);

DNSServer dnsServer;

// ============ DATA ============
DB_KEYS(sta, ssid, pass, apPass, webPass);

struct {
  uint32_t workStartTime = 8 * 3600;
  uint32_t workEndTime = 18 * 3600;
  uint32_t lessons[20] = {0};
  uint8_t bright = 10;
  uint8_t numberOfLessons = 4;
  bool buzzerStatus = 1;
  float buzzerLength = 4;
  bool activeDays[7] = {1, 1, 1, 1, 1, 0, 0};
  uint32_t colorTime = 0x0000ff;
  uint32_t colorLesson = 0xff0000;
  uint32_t colorBreak = 0x00ff00;
  uint32_t colorDht = 0xff7a00;
  uint8_t timeZome = 0;           // 0 - зимовий, 1 - літній (+1 год)
  bool power = 1;
  uint8_t DS3231Length = 1;
  uint8_t lesLength = 2;
  bool nineNotBuz = 0;
} set;

FileData set_f(&LittleFS, "/Settings.set", 'a', &set, sizeof(set), 1000);

int8_t snakeStep = -1;
uint32_t snakePrevMillis, dataTime = 1772352000, BuzOnTime, restartTimer;
bool ntpSynced, update = 1, buzTest, needRestart = false, needNtpSync = false;

uint8_t digits[10] = {             //  BYTE MASKS OF DIGITS
  0b00111111, // 0
  0b00100001, // 1
  0b01110110, // 2
  0b01110011, // 3
  0b01101001, // 4
  0b01011011, // 5
  0b01011111, // 6
  0b00110001, // 7
  0b01111111, // 8
  0b01111011  // 9
};

// ============ DISPLAYING DIGITS ON INDICATORS ============
void drawDigit(uint8_t digit, uint8_t offsetDigit, uint32_t color) {
  digit = constrain(digit, 0, 9);

  CL.fill(color, offsetDigit, 7 * LED_IN_SEGMENT);
  for (uint8_t i = 0; i < 7; i++) {
    if (!(digits[digit] & (1 << (6 - i)))) {
      CL.fill(0, offsetDigit + i * LED_IN_SEGMENT, LED_IN_SEGMENT);
    }
  }
}

// ============ DISPLAYING 2-DIGITAL NUMBERS ON INDICATORS ============
void drawNumber(uint8_t number, uint8_t offsetNumber, uint32_t color) {
  number = constrain(number, 0, 99);

  drawDigit(number / 10, offsetNumber, color);
  drawDigit(number % 10, offsetNumber + 7 * LED_IN_SEGMENT, color);
}

// ============ SNAKE ============
void snake() {
  if (snakeStep == -1 || millis() - snakePrevMillis < 50) return;
  snakePrevMillis = millis();

  randomSeed(millis());

  CL.fill(CL.Color(random(0, 11) * 25, random(0, 11) * 25, random(0, 11) * 25), snakeStep * LED_IN_SEGMENT, LED_IN_SEGMENT);
  CL.fill(0, (snakeStep - 3) * LED_IN_SEGMENT, LED_IN_SEGMENT);
  CL.show();

  snakeStep++;
  if (snakeStep > 32) snakeStep = -1;
}

// ============ THERMOMETER ============
void Temp(uint8_t temp) {
  drawNumber(temp, 0, set.colorDht);
  CL.fill(set.colorDht, 15 * LED_IN_SEGMENT, 4 * LED_IN_SEGMENT);
  CL.fill(set.colorDht, 24 * LED_IN_SEGMENT, 4 * LED_IN_SEGMENT);
}

// ============ COLON ============
void blinc(uint32_t color) {
  if ((millis() / 500) % 2 == 0) CL.fill(color, 14 * LED_IN_SEGMENT, LED_IN_SEGMENT);
  else CL.fill(0, 14 * LED_IN_SEGMENT, LED_IN_SEGMENT);
  if (LED_IN_SEGMENT == 3) CL.setPixelColor(43, 0);
}

// ============ CLOCK ============
void DS3231() {
  Datime now(rtc);

  drawNumber(now.hour + set.timeZome, 0, set.colorTime);
  drawNumber(now.minute, 15 * LED_IN_SEGMENT, set.colorTime);

  blinc(set.colorTime);
}

// ============ CHECKING LESSON/BREAK DURATION ============
void lessonsTest() {
  set.numberOfLessons = constrain(set.numberOfLessons, 0, 9);
  for (int i = 0; i <= set.numberOfLessons * 2; i++) {
    if (((set.lessons[i + 1] - set.lessons[i]) / 60) > 99) {
      set.lessons[i + 1] = set.lessons[i] + 5940;
    }
  }
  set_f.update();
}

// ============ LESSONS/BREAKS ============
void Lessons() {
  Datime now(rtc);
  uint16_t timeNow = now.hour * 60 + now.minute + 60 * set.timeZome;
  uint8_t lessonNumber = 0, breakNumber = 0;

  if (timeNow < (set.lessons[0] / 60) || timeNow >= (set.lessons[set.numberOfLessons * 2 + 1] / 60)) {
    DS3231();
    return;
  }

  for (int i = 0; i <= set.numberOfLessons; i++) {
    if (timeNow >= (set.lessons[i * 2] / 60) && timeNow < (set.lessons[i * 2 + 1] / 60)) {
      lessonNumber = i + 1;
      break;
    } else {
      lessonNumber = 0;
    }
    if (i < set.numberOfLessons && timeNow >= (set.lessons[i * 2 + 1] / 60) && timeNow < (set.lessons[i * 2 + 2] / 60)) {
      breakNumber = i + 1;
      break;
    } else {
      breakNumber = 0;
    }
  }

  if (lessonNumber > 0) {
    if (lessonNumber == 10) {
      drawNumber(lessonNumber, 0, set.colorLesson);
    } else {
      drawDigit(lessonNumber, 0, set.colorLesson);
    }
    drawNumber((set.lessons[lessonNumber * 2 - 1] / 60) - timeNow, 15 * LED_IN_SEGMENT, set.colorLesson);
    blinc(set.colorLesson);
  } else if (breakNumber > 0) {
    drawDigit(breakNumber, 0, set.colorBreak);
    drawNumber((set.lessons[breakNumber * 2] / 60) - timeNow, 15 * LED_IN_SEGMENT, set.colorBreak);
    blinc(set.colorBreak);
  }
}

// ============ BUZZER ============
void Buzzer() {
  Datime now(rtc);
  uint16_t timeNow = now.hour * 60 + now.minute + 60 * set.timeZome;
  static bool flags[20];

  if (set.nineNotBuz && timeNow == 540) return;

  if (timeNow < (set.lessons[0] / 60) || timeNow > (set.lessons[1 + 2 * set.numberOfLessons] / 60) || update) {
    update = 0;
    for (int i = 0; i < 20; i++) flags[i] = 0;
  }

  for (int i = 0; i < 2 * (set.numberOfLessons + 1); i++) {
    if (timeNow == (set.lessons[i] / 60) && flags[i] == 0 && set.buzzerStatus) {
      digitalWrite(BUZ_PIN, 1);
      BuzOnTime = millis();
      flags[i] = 1;
    }
  }

  if (millis() - BuzOnTime >= (uint32_t)(set.buzzerLength * 1000)) {
    digitalWrite(BUZ_PIN, 0);
  }
}

// ============ NTP SYNCHRONIZATION (MANUAL ONLY) ============
uint32_t fetchNtpUnix(const char* host) {
  WiFiUDP udp;
  if (!udp.begin(2390)) return 0;

  uint8_t packet[48] = {0};
  packet[0] = 0b11100011; // LI, Version, Mode
  packet[1] = 0;          // Stratum
  packet[2] = 6;          // Polling Interval
  packet[3] = 0xEC;       // Peer Clock Precision

  if (!udp.beginPacket(host, 123)) {
    udp.stop();
    return 0;
  }
  udp.write(packet, 48);
  if (!udp.endPacket()) {
    udp.stop();
    return 0;
  }

  uint32_t startWait = millis();
  while (millis() - startWait < 1200) {
    int size = udp.parsePacket();
    if (size >= 48) {
      udp.read(packet, 48);
      udp.stop();

      uint8_t stratum = packet[1];
      if (stratum == 0 || stratum >= 16) return 0;

      uint32_t highWord = word(packet[40], packet[41]);
      uint32_t lowWord = word(packet[42], packet[43]);
      uint32_t secsSince1900 = (highWord << 16) | lowWord;
      if (secsSince1900 < 2208988800UL) return 0;

      return secsSince1900 - 2208988800UL;
    }
    delay(10);
  }

  udp.stop();
  return 0;
}

void ntpSync() {
  if (WiFi.status() != WL_CONNECTED) return;

  uint32_t t1 = fetchNtpUnix("pool.ntp.org");
  if (t1 < 1767225600UL || t1 > 2524608000UL) return; // менше 2026 або більше 2050 року

  uint32_t t2 = fetchNtpUnix("time.google.com");
  if (t2 < 1767225600UL || t2 > 2524608000UL) return;

  // Перевіряємо, чи час із двох незалежних серверів сходиться (різниця не більше 5 сек)
  int32_t diff = (int32_t)(t2 - t1);
  if (diff < -5 || diff > 5) return;

  // Записуємо в DS3231 завжди зимовий час (UTC + 2 години = +7200 сек)
  rtc.setUnix(t2 + 7200UL);
  ntpSynced = 1;
  update = 1;
}

// ============ MAIN LOGIC ============
void mainLogic() {
  rtc.tick();
  Datime now(rtc);
  static uint32_t lastUpdateTime, lastDHTTime;
  static uint8_t currentMode, snakeAllowedFor, temp, errorCod;
  static bool workStatus;

  if (millis() - lastUpdateTime >= 1000) {
    lastUpdateTime = millis();
    uint16_t timeNow = now.hour * 60 + now.minute + 60 * set.timeZome;
    if (now.year < 2026) {
      errorCod = 1;
    } else {
      errorCod = 0;
    }

    if (timeNow >= set.workStartTime / 60 && (uint32_t)(timeNow + 1) <= set.workEndTime / 60 && now.weekDay >= 1 && now.weekDay <= 7 && set.activeDays[now.weekDay - 1]) {
      workStatus = 1;
    } else {
      workStatus = 0;
    }

    if (now.second == 0) {
      dataTime = now.getUnix();
      dataTime -= 3600 * (2 - set.timeZome);
    }
  }

  if (set.power && workStatus && !errorCod) {
    if (now.second < (1 + set.DS3231Length) * 10) currentMode = 1;
    else if (now.second < (set.DS3231Length + 1 + set.lesLength) * 10) currentMode = 2;
    else currentMode = 3;

    if (snakeStep == -1 && snakeAllowedFor != currentMode) {
      snakePrevMillis = millis();
      snakeStep = 0;
      snakeAllowedFor = currentMode;
    }
    snake();

    if (millis() - lastDHTTime >= 2500) {
      lastDHTTime = millis();
      float t = dht.readTemperature();
      if (!isnan(t) && t > 0 && t < 55) {
        temp = (uint8_t)t;
      }
    }

    if (snakeStep == -1) {
      Buzzer();
      switch (currentMode) {
        case 1: CL.fill(0, 0, 29 * LED_IN_SEGMENT); DS3231(); break;
        case 2: CL.fill(0, 0, 29 * LED_IN_SEGMENT); Lessons(); break;
        case 3: CL.fill(0, 0, 29 * LED_IN_SEGMENT); Temp(temp); break;
      }
    }

    CL.setBrightness(set.bright * 2);
  } else if (set.power && errorCod != 0) {
    switch (errorCod) {
      case 1:
        CL.setBrightness(set.bright * 2);
        CL.fill(0, 0, 174);
        CL.fill(0xff0000, 0, 87);
        CL.fill(0, 6, 6);
        CL.fill(0, 24, 6);
        CL.fill(0, 39, 6);
        CL.fill(0, 48, 3);
        CL.fill(0, 63, 3);
        CL.fill(0, 69, 9);
        CL.fill(0, 81, 6);
        break;
    }
  } else {
    CL.clear();
  }
}

// ============ WEB INTERFACE ============
void build(sets::Builder& web) {
  web.Switch("Живлення", &set.power);
  if (web.wasSet()) {
    set_f.update();
    web.reload();
    web.clearSet();
  }
  if (!set.power) return;

  {
    web.beginMenu("Розклад дзвінків");
    web.Select("Кількість уроків", "1;2;3;4;5;6;7;8;9;10", &set.numberOfLessons);
    char lessonTitle[20];
    for (uint8_t i = 0; i <= set.numberOfLessons && i < 10; i++) {
      snprintf(lessonTitle, sizeof(lessonTitle), "%d-й урок", i + 1);
      sets::Group g(web, lessonTitle);
      web.Time("Початок", &set.lessons[i * 2]);
      web.Time("Кінець", &set.lessons[i * 2 + 1]);
    }
    web.endMenu();
    if (web.wasSet()) {
      web.clearSet();
      lessonsTest();
      web.reload();
      update = 1;
    }
  }

  {
    web.beginMenu("Дата і час");
    {
      sets::Group g(web, " ");
      web.DateTime("Дата і час", &dataTime);
      if (web.Button("Синхронізувати")) {
        rtc.setUnix(dataTime + 5 + 3600 * (2 - set.timeZome));
        update = 1;
      }
      web.Select("Сезонний час", "Зимовий;Літній", &set.timeZome);
      if (web.Button("Синхронізувати через NTP")) {
        needNtpSync = true;
      }
      if (web.wasSet()) {
        set.timeZome = constrain(set.timeZome, 0, 1);
        set_f.update();
        web.clearSet();
        web.reload();
      }
    }
    web.endMenu();
  }

  {
    web.beginMenu("Налаштування системи");
    {
      sets::Group g(web, "Робочий час");
      web.Time("Початок роботи", &set.workStartTime);
      web.Time("Кінець роботи", &set.workEndTime);
      web.Switch("Понеділок", &set.activeDays[0]);
      web.Switch("Вівторок", &set.activeDays[1]);
      web.Switch("Середа", &set.activeDays[2]);
      web.Switch("Четвер", &set.activeDays[3]);
      web.Switch("П'ятниця", &set.activeDays[4]);
      web.Switch("Субота", &set.activeDays[5]);
      web.Switch("Неділя", &set.activeDays[6]);
    }
    {
      sets::Group g2(web, "Дзвінок");
      if (web.Switch("Увімкнути дзвінок", &set.buzzerStatus)) {
        set_f.update();
        web.reload();
      }
      if (set.buzzerStatus) {
        web.Slider("Тривалість дзвінка", 1, 7, 0.5, " сек.", &set.buzzerLength);
        web.Switch("Не дзвонити о 9:00", &set.nineNotBuz);
        if (web.Switch("Перевірка дзвінка", &buzTest)) web.reload();
        if (buzTest) {
          if (web.Button("Подати дзвінок")) {
            digitalWrite(BUZ_PIN, 1);
            BuzOnTime = millis();
          }
        }
      }
    }
    {
      sets::Group g3(web, "Налаштування режимів");
      web.Select("Тривалість годинника", "10 сек.;20 сек.;30 сек.;40 сек.;50 сек.;60 сек.", &set.DS3231Length);
      web.Select("Тривалість таймера уроку", "0 сек.;10 сек.;20 сек.;30 сек.;40 сек.;50 сек.", &set.lesLength);
      web.Color("Колір годинника", &set.colorTime);
      web.Color("Колір уроку", &set.colorLesson);
      web.Color("Колір перерви", &set.colorBreak);
      web.Color("Колір термометра", &set.colorDht);
    }
    {
      sets::Group g4(web, "Екран");
      web.Slider("Яскравість", 5, 100, 1, " %", &set.bright);
    }
    web.endMenu();
    if (web.wasSet()) {
      set_f.update();
      web.clearSet();
    }
  }

  {
    web.beginMenu("Wi-Fi");
    {
      sets::Group g(web, "Підключення до роутера");
      web.Input(sta::ssid, "Назва мережі (SSID)");
      web.Pass(sta::pass, "Пароль Wi-Fi");
    }
    {
      sets::Group g2(web, "Безпека пристрою");
      web.Pass(sta::apPass, "Пароль точки доступу");
      web.Pass(sta::webPass, "Пароль веб-інтерфейсу");
    }
    if (web.Button("Зберегти та підключитися")) {
      db.update();
      needRestart = true;
      restartTimer = millis();
    }
    web.endMenu();
  }
}

// ============ SETUP ============
void setup() {
  LittleFS.begin();
  db.begin();
  db.init(sta::ssid, "");
  db.init(sta::pass, "");
  db.init(sta::apPass, "");
  db.init(sta::webPass, "");
  set_f.read();
  set.numberOfLessons = constrain(set.numberOfLessons, 0, 9);
  set.timeZome = constrain(set.timeZome, 0, 1);

  CL.begin();

  dht.begin();

  Wire.begin();
  Wire.setTimeout(50);
  rtc.begin();

  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP("Smart_School_Clock_AP", db[sta::apPass]);

  dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
  dnsServer.start(53, "*", WiFi.softAPIP());

  if (db[sta::ssid].length() > 0) {
    WiFi.begin(db[sta::ssid], db[sta::pass]);
  }

  sett.setPass(db[sta::webPass]);
  sett.begin();
  sett.setVersion("3.3.4");
  sett.onBuild(build);

  pinMode(BUZ_PIN, OUTPUT);

  lessonsTest();
}

// ============ LOOP ============
void loop() {
  dnsServer.processNextRequest();
  db.tick();
  set_f.tick();
  sett.tick();
  delay(0);

  if (needNtpSync) {
    needNtpSync = false;
    ntpSync();
  }

  if (needRestart && millis() - restartTimer >= 800) {
    WiFi.begin(db[sta::ssid], db[sta::pass]);
    delay(200);
    ESP.restart();
  }

  static uint32_t lastShowTime, lastLogicTime;

  if (millis() - lastLogicTime >= 50) {
    lastLogicTime = millis();
    mainLogic();
  }
  if (snakeStep == -1 && millis() - lastShowTime >= 500) {
    lastShowTime = millis();
    CL.show();
  }
}