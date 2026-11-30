/*
  Oxi - demo build v7 (ESP32 DevKit). The MQ-2 drives GAS, TEMP and FIRE (stand-in for the DHT11).
  8 scenarios, each with its own OLED animation + one serial EVENT line for the PC audio script:
    BOOT "Hi, I am Oxi!"  WARM "Oxi is warming up"  PIR "I see you!"  HELP "How can I help you today?"
    AWAY "Hello? Are you safe?"  GAS (small MQ-2 change)  TEMP (bigger)  FIRE (biggest)
  B1 (GPIO32): recipe helper.   B2 (GPIO33): fake alerts  off -> GAS -> TEMP -> FIRE -> off
  Libraries: Adafruit GFX, Adafruit SH110X, DHT sensor library.  Board: "ESP32 Dev Module"
*/
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SH110X.h>
#include <DHT.h>

#define PIN_DHT   4
#define PIN_PIR   27
#define PIN_MQ2   34   // via 10k/20k divider
#define PIN_BUZZ  25   // active buzzer + -> GPIO25, - -> GND
#define PIN_LED   26   // GPIO26 -> resistor -> LED long leg, short leg -> GND
#define PIN_BTN1  32   // recipe button (other leg to GND)
#define PIN_BTN2  33   // fake-alert button (other leg to GND; a jumper touched to GND also works)

// ---------------- demo settings ----------------
#define BUZZER_ENABLED   1   // 1 = buzzer on, 0 = silent
#define BUZZER_ACTIVE    1   // 1 = active buzzer, 0 = passive
#define BUZZER_ON_ALERTS 1   // 1 = buzzer also beeps during TEMP/GAS/FIRE (0 = only a short beep on PIR)
const unsigned long BOOT_MS    = 3000UL;    // length of the "Hi, I am Oxi!" screen
const unsigned long WARMUP_MS  = 12000UL;   // PIR settle time (PIR ignored until then)
const unsigned long GAS_ARM_MS = 25000UL;   // MQ-2 learns clean-air level until here
const int   GAS_DELTA  = 80;                // MQ-2 moves this far from clean air  -> GAS alert   (lower = more sensitive)
const int   TEMP_DELTA = 200;               // ... this far -> TEMP alert  (must stay above GAS_DELTA)
const int   FIRE_DELTA = 320;               // ... this far -> FIRE alert  (must stay above TEMP_DELTA)
const float TEMP_ON_C = 40.0, TEMP_OFF_C = 37.0;   // real DHT11 limits
const unsigned long MOTION_SHOW_MS = 2500UL;
const unsigned long REPEAT_MS = 8000UL;    // alert audio repeats this often while the alert lasts (3000 was too fast)
const unsigned long SESSION_IDLE_MS = 2700000UL;
const unsigned long AWAY_MS = 60000UL, AWAY_REPEAT_MS = 30000UL;   // DEMO: 60 s of no movement -> "Are you there?", repeats every 30 s
const unsigned long HELP_DELAY_MS = 2500UL, HELP_SHOW_MS = 4000UL, PIR_EVENT_GAP_MS = 10000UL;

const char* R_NAME[] = {"Omelette", "Fried Rice", "Sandwich"};
const uint8_t R_N = 3, S_N = 4;
const char* STEPS[3][4] = {
  {"Beat 2 eggs + salt", "Heat oil in pan", "Pour eggs, cook 2 min", "Flip and serve"},
  {"Boil rice, cool it", "Fry onion + egg", "Add rice + salt", "Stir 3 min, serve"},
  {"Butter 2 bread slices", "Add veg + cheese", "Toast both sides", "Cut and serve"}
};

Adafruit_SH1106G oled(128, 64, &Wire, -1);
DHT dht(PIN_DHT, DHT11);

int gasRaw = 0, gasBase = 0, mqLevel = 0; uint8_t mqHits = 0; unsigned long mqHoldUntil = 0, mqLvlUntil = 0;   // mqLevel: 0 none, 1 gas, 2 temp, 3 fire
bool gasAlert = false, tempAlert = false, fireAlert = false, dhtHot = false;
uint8_t simMode = 0;                       // B2 fake alerts: 0 off, 1 GAS, 2 TEMP, 3 FIRE
float tC = NAN, hum = NAN;
bool pirNow = false, pirPrev = false;
unsigned long lastMotion = 0, motionUntil = 0, beepEnd = 0, lastActivity = 0, helpAt = 0, helpUntil = 0, lastPirEvent = 0;
bool session = false; uint8_t rIdx = 0, sIdx = 0;
bool away = false, visit = true;
enum Face { F_HAPPY, F_WORRY, F_SLEEP, F_LOOK, F_ALARM };
struct Btn { uint8_t pin; bool stable, last; unsigned long t, down; };
Btn b1 = {PIN_BTN1, false, false, 0, 0}, b2 = {PIN_BTN2, false, false, 0, 0};

bool buzzOn = false;                        // true while the buzzer is sounding (the MQ-2 reading is ignored then)
void buzz(bool on) {
  buzzOn = on;
#if BUZZER_ENABLED
 #if BUZZER_ACTIVE
  digitalWrite(PIN_BUZZ, on);
 #else
  if (on) tone(PIN_BUZZ, 2000); else noTone(PIN_BUZZ);
 #endif
#endif
}

int pollBtn(Btn &b) {                      // 0 none, 1 short press, 2 long press (on release)
  bool r = (digitalRead(b.pin) == LOW); unsigned long n = millis();
  if (r != b.last) { b.t = n; b.last = r; }
  int ev = 0;
  if (n - b.t > 30 && r != b.stable) {
    b.stable = r;
    if (r) b.down = n; else ev = (n - b.down >= 800) ? 2 : 1;
  }
  return ev;
}

// ---------------- drawing ----------------
void txt(int x, int y, const char* s) { oled.setCursor(x, y); oled.print(s); }
void txtC(int y, const char* s, int size) {
  oled.setTextSize(size);
  oled.setCursor((128 - (int)strlen(s) * 6 * size) / 2, y);
  oled.print(s); oled.setTextSize(1);
}

void eyes(int oy, int r, int px) {
  int ey = 18 + oy;
  oled.fillCircle(38, ey, r, SH110X_WHITE);
  oled.fillCircle(90, ey, r, SH110X_WHITE);
  oled.fillCircle(38 + px, ey, 3, SH110X_BLACK);
  oled.fillCircle(90 + px, ey, 3, SH110X_BLACK);
}

void curve(int oy, bool smile) {
  int my = 40 + oy;
  for (int dx = -16; dx <= 16; dx++) {
    int y = smile ? my + 4 - (dx * dx) / 32 : my - 4 + (dx * dx) / 32;
    oled.drawPixel(64 + dx, y, SH110X_WHITE);
    oled.drawPixel(64 + dx, y + 1, SH110X_WHITE);
  }
}

void drawFace(Face f, int oy) {
  unsigned long n = millis();
  int ex1 = 38, ex2 = 90, ey = 18 + oy, my = 40 + oy;
  bool blink = (n % 3000) < 130;
  if (f == F_LOOK) {                       // eyes scan left-right + grin
    eyes(oy, 8, (int)(4 * sin(n / 130.0)));
    oled.fillCircle(64, my - 2, 9, SH110X_WHITE);
    oled.fillCircle(64, my - 7, 9, SH110X_BLACK);
    return;
  }
  if (f == F_ALARM) {                      // shaking wide eyes + open mouth
    eyes(oy, 9, ((n / 70) % 2) ? 2 : -2);
    oled.fillCircle(64, my + 2, 6, SH110X_WHITE);
    oled.fillCircle(64, my + 2, 3, SH110X_BLACK);
    return;
  }
  if (f == F_SLEEP || blink) {
    oled.drawLine(ex1 - 7, ey, ex1 + 7, ey, SH110X_WHITE);
    oled.drawLine(ex2 - 7, ey, ex2 + 7, ey, SH110X_WHITE);
  } else {
    oled.fillCircle(ex1, ey, 6, SH110X_WHITE);
    oled.fillCircle(ex2, ey, 6, SH110X_WHITE);
    if (f == F_WORRY) {
      oled.drawLine(ex1 - 9, ey - 12, ex1 + 5, ey - 8, SH110X_WHITE);
      oled.drawLine(ex2 + 9, ey - 12, ex2 - 5, ey - 8, SH110X_WHITE);
    }
  }
  if (f == F_SLEEP) { oled.drawCircle(64, my, 3, SH110X_WHITE); txt(104, 2, "z"); return; }
  curve(oy, f == F_HAPPY);
}

void drawFlame(int cx, int base) {         // flickering flame with sparks
  unsigned long n = millis();
  int h = 28 + (int)(4 * sin(n / 70.0));
  int jit = (int)(3 * sin(n / 45.0));
  oled.fillCircle(cx, base - 8, 10, SH110X_WHITE);
  oled.fillTriangle(cx - 10, base - 10, cx + 10, base - 10, cx + jit, base - h, SH110X_WHITE);
  oled.fillCircle(cx, base - 5, 5, SH110X_BLACK);
  oled.fillTriangle(cx - 4, base - 6, cx + 4, base - 6, cx + jit / 2, base - h / 2, SH110X_BLACK);
  for (int i = 0; i < 6; i++) oled.drawPixel(cx + random(-26, 27), base - random(10, 36), SH110X_WHITE);
}

void drawThermo() {                        // thermometer whose mercury keeps rising
  unsigned long n = millis();
  int lvl = 6 + (int)((n / 50) % 24);
  oled.drawRoundRect(26, 18, 12, 32, 5, SH110X_WHITE);
  oled.fillCircle(32, 52, 8, SH110X_WHITE);
  oled.fillRect(30, 50 - lvl, 4, lvl, SH110X_WHITE);
  oled.fillCircle(46, 26 + (int)((n / 90) % 10), 2, SH110X_WHITE);   // sweat drop
}

void drawRadar() {                         // expanding waves for the PIR
  unsigned long n = millis();
  for (int i = 0; i < 3; i++) oled.drawCircle(120, 6, ((n / 90) + i * 6) % 18, SH110X_WHITE);
}

void footer() {                                       // live MQ-2 numbers (handy for calibration)
  oled.setCursor(0, 56);
  oled.printf("PIR:%d Gas:%d d:%+d", pirNow, gasRaw, gasRaw - gasBase);
}

void render() {
  unsigned long n = millis(); bool inv = false;
  oled.clearDisplay(); oled.setTextColor(SH110X_WHITE); oled.setTextSize(1);
  if (n < BOOT_MS) {                                  // BOOT
    int bounce = (int)(3 * sin(n / 110.0));
    txtC(4 + bounce, "Hi, I am", 2);
    txtC(26 - bounce, "Oxi!", 3);
    int wv = (n / 60) % 128;
    for (int x = 0; x < 128; x += 2) oled.drawPixel(x, 58 + (int)(2 * sin((x + wv) / 5.0)), SH110X_WHITE);
  } else if (fireAlert) {                             // FIRE
    inv = (n / 300) % 2;
    txtC(0, "FIRE FIRE!", 2);
    drawFlame(64, 52);
    oled.setCursor(0, 56); oled.printf("Temp:%.0fC", shownTemp());
  } else if (gasAlert) {                              // GAS
    inv = (n / 200) % 2;
    txtC(0, "GAS! GAS!", 2);
    drawFace(F_ALARM, 6);
    oled.setCursor(0, 56); oled.printf("Gas:%d base:%d", gasRaw, gasBase);
  } else if (tempAlert) {                             // TEMP
    inv = (n / 400) % 2;
    txtC(0, "TOO HOT!", 2);
    drawThermo();
    oled.setTextSize(3); oled.setCursor(58, 24); oled.printf("%.0fC", shownTemp()); oled.setTextSize(1);
    txt(58, 54, "Check stove");
  } else if (away) {                                  // AWAY: nobody moving for a long time
    int bob = (int)(3 * sin(n / 150.0));
    txtC(0, "Hello?", 2);
    eyes(6, 8, (int)(5 * sin(n / 200.0)));
    curve(6, false);
    oled.setTextSize(2);
    oled.setCursor(4, 30 + bob); oled.print("?");
    oled.setCursor(112, 30 - bob); oled.print("?");
    oled.setTextSize(1);
    txtC(56, "Are you safe?", 1);
  } else if (n < WARMUP_MS) {                         // WARM-UP: Oxi wakes up
    drawFace(n < (BOOT_MS + WARMUP_MS) / 2 ? F_SLEEP : F_HAPPY, -4);
    txtC(46, "Oxi is warming up...", 1);
    int w = (int)(124UL * (n - BOOT_MS) / (WARMUP_MS - BOOT_MS));
    if (w > 124) w = 124;
    oled.drawRect(0, 56, 128, 8, SH110X_WHITE);
    oled.fillRect(2, 58, w, 4, SH110X_WHITE);
  } else if (session) {
    oled.setCursor(0, 0); oled.printf("%s  (%d/%d)", R_NAME[rIdx], sIdx + 1, S_N);
    oled.drawFastHLine(0, 10, 128, SH110X_WHITE);
    oled.setCursor(0, 18); oled.println(STEPS[rIdx][sIdx]);
    txt(0, 56, "B1:next  hold:recipe");
  } else if (helpUntil > n) {                         // HELP
    drawFace(F_HAPPY, -8);
    txtC(46, "How can I help", 1);
    txtC(56, "you today?", 1);
  } else if (pirNow || motionUntil > n) {             // PIR
    drawFace(F_LOOK, -4);
    drawRadar();
    txtC(47, "I see you!", 2);
  } else {                                            // idle
    bool rising = abs(gasRaw - gasBase) > GAS_DELTA / 3;
    drawFace(rising ? F_WORRY : F_HAPPY, -4);
    txtC(46, rising ? "Air: changing..." : "Air: Good", 1);
    footer();
  }
  oled.invertDisplay(inv);
  oled.display();
}

// ---------------- sensing ----------------
void readGas() {
  static unsigned long l = 0;
  unsigned long now = millis();
  if (now - l < 100) return; l = now;
  long sum = 0; for (int i = 0; i < 8; i++) sum += analogRead(PIN_MQ2);
  gasRaw = sum / 8;
  if (gasBase == 0) gasBase = gasRaw;
  if (now < GAS_ARM_MS) { gasBase = (gasBase * 7 + gasRaw) / 8; return; }       // learn clean-air level
  if (buzzOn) return;                                                           // the buzzer can dip the 5V rail: do not judge the reading while it beeps
  int dev = abs(gasRaw - gasBase);                                              // works if output rises OR falls
  int want = (dev >= FIRE_DELTA) ? 3 : (dev >= TEMP_DELTA) ? 2 : (dev >= GAS_DELTA ? 1 : 0);
  if (want > 0) { if (mqHits < 255) mqHits++; } else mqHits = 0;
  if (mqHits >= 2) {                                                            // 0.2 s over a limit = alert
    if (want >= mqLevel) { mqLevel = want; mqLvlUntil = now + 1500; }           // go up at once
    else if (now > mqLvlUntil) mqLevel = want;                                  // step down after 1.5 s
    mqHoldUntil = now + 4000;
  }
  if (mqLevel > 0 && now > mqHoldUntil && dev < GAS_DELTA / 2) mqLevel = 0;
  if (mqLevel == 0 && dev < 40) gasBase += (gasRaw - gasBase) / 64;             // very slow drift follow
}

void readDHT() {                                      // real DHT11 (if it ever works)
  static unsigned long l = 0;
  if (millis() - l < 2000) return; l = millis();
  float h = dht.readHumidity(), t = dht.readTemperature();
  if (isnan(h) || isnan(t)) return;
  hum = h; tC = t;
  if (!dhtHot && t >= TEMP_ON_C) dhtHot = true; else if (dhtHot && t <= TEMP_OFF_C) dhtHot = false;
}

void updateAlerts() {                                 // combine MQ-2 levels, DHT11 and the B2 fake alerts
  gasAlert  = (mqLevel == 1) || simMode == 1;
  tempAlert = (mqLevel == 2) || simMode == 2 || dhtHot;
  fireAlert = (mqLevel == 3) || simMode == 3;
}

float shownTemp() {                                   // number shown on screen (simulated if the DHT11 is not working)
  if (fireAlert) return 75;
  if (dhtHot && !isnan(tC)) return tC;
  return 52;
}

void readPIR() {
  unsigned long n = millis();
  pirNow = digitalRead(PIN_PIR) == HIGH;
  if (n < WARMUP_MS) { lastMotion = n; pirPrev = pirNow; return; }
  if (pirNow) lastMotion = n;
  if (pirNow && !pirPrev) { motionUntil = n + MOTION_SHOW_MS; beepEnd = n + 200; }
  pirPrev = pirNow;
}

void handleButtons() {
  int e1 = pollBtn(b1), e2 = pollBtn(b2);
  if (!e1 && !e2) return;
  unsigned long n = millis(); lastActivity = n; lastMotion = n; away = false;
  if (e2) {                                           // B2: off -> fake TEMP -> fake FIRE -> off
    simMode = (e2 == 2) ? 0 : (simMode + 1) % 4;      // off -> GAS -> TEMP -> FIRE -> off
    return;
  }
  if (e1 == 1) {
    if (!session) { session = true; sIdx = 0; }
    else if (++sIdx >= S_N) { session = false; sIdx = 0; }
  } else if (e1 == 2) { rIdx = (rIdx + 1) % R_N; sIdx = 0; session = true; }
}

void updateAway() {                                   // no movement for AWAY_MS -> "Are you there?"
  unsigned long n = millis();
  if (n < WARMUP_MS) return;
  if (!away && n - lastMotion > AWAY_MS) away = true;
  else if (away && pirNow) away = false;
  if (session && n - lastActivity > SESSION_IDLE_MS) session = false;
}

void updateOutputs() {
  unsigned long n = millis(); bool tn = false, led = false;
  if (fireAlert)      { led = (n / 150) % 2 == 0; tn = BUZZER_ON_ALERTS && led; }
  else if (gasAlert)  { led = (n / 200) % 2 == 0; tn = BUZZER_ON_ALERTS && led; }
  else if (tempAlert) { led = (n / 300) % 2 == 0; tn = BUZZER_ON_ALERTS && led; }
  else if (away)      { led = (n % 1500) < 200; }            // slow blink while waiting for a reply
  else if (pirNow && n >= WARMUP_MS) led = true;
  if (n < beepEnd) { tn = true; led = true; }
  buzz(tn); digitalWrite(PIN_LED, led);
}

// ---------------- one text line per event for the PC audio script ----------------
void events() {
  static bool boot = false, warm = false, pg = false, pt = false, pf = false, pp = false, pa = false;
  static unsigned long lg = 0, lt = 0, lf = 0, la = 0;
  unsigned long n = millis();
  if (!boot) { boot = true; Serial.println("EVENT:BOOT"); }
  if (!warm && n >= BOOT_MS) { warm = true; Serial.println("EVENT:WARM"); }
  if (fireAlert && (!pf || n - lf > REPEAT_MS)) { Serial.println("EVENT:FIRE"); lf = n; }
  if (gasAlert  && (!pg || n - lg > REPEAT_MS)) { Serial.println("EVENT:GAS");  lg = n; }
  if (tempAlert && (!pt || n - lt > REPEAT_MS)) { Serial.println("EVENT:TEMP"); lt = n; }
  if (away && (!pa || n - la > AWAY_REPEAT_MS)) { Serial.println("EVENT:AWAY"); la = n; }
  if (away && !pa) visit = true;                      // whoever shows up next gets "How can I help you today?"
  if (pirNow && !pp && n >= WARMUP_MS && n - lastPirEvent > PIR_EVENT_GAP_MS) {
    Serial.println("EVENT:PIR"); lastPirEvent = n;
    if (visit) { visit = false; helpAt = n + HELP_DELAY_MS; }
  }
  if (helpAt && n >= helpAt) { helpAt = 0; helpUntil = n + HELP_SHOW_MS; Serial.println("EVENT:HELP"); }
  pf = fireAlert; pg = gasAlert; pt = tempAlert; pp = pirNow; pa = away;
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_PIR, INPUT); pinMode(PIN_LED, OUTPUT); pinMode(PIN_BUZZ, OUTPUT);
  pinMode(PIN_BTN1, INPUT_PULLUP); pinMode(PIN_BTN2, INPUT_PULLUP);
  buzz(false); digitalWrite(PIN_LED, LOW);
  analogReadResolution(12); analogSetPinAttenuation(PIN_MQ2, ADC_11db);
  dht.begin();
  Wire.begin(21, 22); Wire.setClock(400000);
  if (!oled.begin(0x3C, true) && !oled.begin(0x3D, true)) Serial.println("OLED init failed");
  oled.clearDisplay(); oled.setTextColor(SH110X_WHITE);
  lastActivity = millis();
}

void loop() {
  readGas(); readDHT(); readPIR(); handleButtons(); updateAlerts(); updateAway(); updateOutputs(); events();
  static unsigned long lr = 0, ls = 0;
  unsigned long n = millis();
  if (n - lr >= 40) { lr = n; render(); }
  if (n - ls >= 1000) {
    ls = n;
    Serial.printf("gas=%d base=%d dev=%d lvl=%d sim=%d pir=%d g/t/f=%d/%d/%d\n",
                  gasRaw, gasBase, gasRaw - gasBase, mqLevel, simMode, pirNow, gasAlert, tempAlert, fireAlert);
  }
}
