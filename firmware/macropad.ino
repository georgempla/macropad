#include <U8g2lib.h>
#include <Keyboard.h>
#include <Adafruit_NeoPixel.h>

U8G2_SSD1306_128X32_UNIVISION_F_SW_I2C u8g2(U8G2_R2, 7, 6, U8X8_PIN_NONE);
Adafruit_NeoPixel pixel(1, D2, NEO_GRB + NEO_KHZ800);

const int PINS[6] = {D0, D1, D7, D8, D9, D10};
const unsigned long DEBOUNCE_MS = 20;

const uint16_t HID_VOL_UP     = 0x00E9;
const uint16_t HID_VOL_DOWN   = 0x00EA;
const uint16_t HID_MUTE       = 0x00E2;
const uint16_t HID_PLAY_PAUSE = 0x00CD;

bool state[6], lastRaw[6];
unsigned long lastChange[6];
unsigned long holdStart[6], lastRepeat[6];

int oledMode = 0;
const int MODE_COUNT = 5;
bool dirty = true;

float cpu = 0, ram = 0, temp = 0;
long timeBaseSec = -1;
unsigned long timeBaseMillis = 0;

char artist[64] = "";
char title[64] = "";
bool playing = false;
long posMs = 0, lenMs = 0;
unsigned long posBase = 0;
int lys = 0;
char lyr[72] = "";

char lineBuf[300];
int lineLen = 0;

// ---------- helpers ----------
void combo(uint8_t mod1, uint8_t mod2, uint8_t key) {
  Keyboard.press(mod1);
  if (mod2) Keyboard.press(mod2);
  delay(10);
  Keyboard.press(key);
  delay(10);
  Keyboard.releaseAll();
}

void media(uint16_t code) {
  Keyboard.consumerPress(code);
  delay(10);
  Keyboard.consumerRelease();
}

void sendCmd(const char* name) {
  Serial.print("CMD:");
  Serial.println(name);
}

void onPress(int i) {
  bool spotify = (oledMode >= 3);   

  switch (i) {
    case 0:                          
      media(HID_VOL_DOWN);
      break;
    case 1:                          
      media(HID_VOL_UP);
      break;
    case 2:                          
      if (spotify) sendCmd("PLAYPAUSE");
      else media(HID_PLAY_PAUSE);
      break;
    case 3:
      if (spotify) sendCmd("PREV");
      else combo(KEY_LEFT_GUI, KEY_LEFT_SHIFT, 's');
      break;
    case 4:
      oledMode = (oledMode + 1) % MODE_COUNT;
      dirty = true;
      break;
    case 5:
      if (spotify) sendCmd("NEXT");
      else media(HID_MUTE);
      break;
  }
}

void setLed(float t) {
  if (t < 50)      pixel.setPixelColor(0, pixel.Color(0, 255, 0));
  else if (t < 70) pixel.setPixelColor(0, pixel.Color(255, 165, 0));
  else             pixel.setPixelColor(0, pixel.Color(255, 0, 0));
  pixel.show();
}

void parseLine(char* line) {
  char* tok = strtok(line, ";");
  while (tok) {
    char* c = strchr(tok, ':');
    if (c) {
      *c = 0;
      const char* k = tok;
      const char* v = c + 1;
      if (!strcmp(k, "CPU"))        cpu = atof(v);
      else if (!strcmp(k, "RAM"))   ram = atof(v);
      else if (!strcmp(k, "TEMP"))  { temp = atof(v); setLed(temp); }
      else if (!strcmp(k, "TIME")) {
        int h, m, s;
        if (sscanf(v, "%d:%d:%d", &h, &m, &s) == 3) {
          timeBaseSec = h * 3600L + m * 60 + s;
          timeBaseMillis = millis();
        }
      }
      else if (!strcmp(k, "PLAY"))   playing = (atoi(v) != 0);
      else if (!strcmp(k, "POS"))    { posMs = atol(v); posBase = millis(); }
      else if (!strcmp(k, "LEN"))    lenMs = atol(v);
      else if (!strcmp(k, "ARTIST")) { strncpy(artist, v, sizeof(artist) - 1); artist[sizeof(artist) - 1] = 0; }
      else if (!strcmp(k, "TITLE"))  { strncpy(title, v, sizeof(title) - 1); title[sizeof(title) - 1] = 0; }
      else if (!strcmp(k, "LYS"))    lys = atoi(v);
      else if (!strcmp(k, "LYR"))    { strncpy(lyr, v, sizeof(lyr) - 1); lyr[sizeof(lyr) - 1] = 0; }
    }
    tok = strtok(NULL, ";");
  }
  dirty = true;
}

void readSerial() {
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n') {
      lineBuf[lineLen] = 0;
      parseLine(lineBuf);
      lineLen = 0;
    } else if (ch != '\r' && lineLen < (int)sizeof(lineBuf) - 1) {
      lineBuf[lineLen++] = ch;
    }
  }
}

void drawGrid() {
  for (int i = 0; i < 6; i++) {
    int x = (i % 3) * 43, y = (i / 3) * 16;
    char label[2] = { char('1' + i), 0 };
    if (state[i]) {
      u8g2.setDrawColor(1);
      u8g2.drawBox(x, y, 41, 15);
      u8g2.setDrawColor(0);
      u8g2.drawStr(x + 18, y + 12, label);
      u8g2.setDrawColor(1);
    } else {
      u8g2.drawFrame(x, y, 41, 15);
      u8g2.drawStr(x + 18, y + 12, label);
    }
  }
}

void drawScroll(const char* s, int y) {
  int w = strlen(s) * 6;
  if (w <= 128) { u8g2.drawStr(0, y, s); return; }
  int cycle = w + 18;
  int off = ((millis() / 250) * 6) % cycle;
  u8g2.drawStr(-off, y, s);
  u8g2.drawStr(cycle - off, y, s);
}

void drawWrapped(const char* s) {
  const int COLS = 21;
  char row[COLS + 1];
  int pos = 0, n = strlen(s);
  for (int r = 0; r < 3 && pos < n; r++) {
    while (s[pos] == ' ') pos++;
    int len = min(COLS, n - pos);
    if (pos + len < n) {
      int br = len;
      while (br > 0 && s[pos + br] != ' ') br--;
      if (br > 0) len = br;
    }
    memcpy(row, s + pos, len);
    row[len] = 0;
    u8g2.drawStr(0, 9 + r * 11, row);
    pos += len;
  }
}

void fmtTime(char* out, size_t n, long ms) {
  long s = ms / 1000;
  snprintf(out, n, "%ld:%02ld", s / 60, s % 60);
}

void draw() {
  char buf[24];
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x10_tr);

  if (oledMode == 0) {                       
    u8g2.drawStr(0, 9, "SYSTEM");
    snprintf(buf, sizeof(buf), "CPU %d%%", (int)cpu);
    u8g2.drawStr(0, 20, buf);
    snprintf(buf, sizeof(buf), "RAM %d%%", (int)ram);
    u8g2.drawStr(64, 20, buf);
    snprintf(buf, sizeof(buf), "TEMP %d.%dC", (int)temp, (int)(temp * 10) % 10);
    u8g2.drawStr(0, 31, buf);

  } else if (oledMode == 1) {               
    u8g2.drawStr(0, 9, "CLOCK");
    if (timeBaseSec < 0) {
      u8g2.drawStr(0, 24, "no time yet");
    } else {
      long t = (timeBaseSec + (millis() - timeBaseMillis) / 1000) % 86400;
      snprintf(buf, sizeof(buf), "%02ld:%02ld:%02ld", t / 3600, (t / 60) % 60, t % 60);
      u8g2.setFont(u8g2_font_ncenB14_tr);
      u8g2.drawStr(0, 30, buf);
    }

  } else if (oledMode == 2) {               
    drawGrid();

  } else if (oledMode == 3) {               
    if (title[0] == 0) {
      u8g2.drawStr(0, 9, "SPOTIFY");
      u8g2.drawStr(0, 24, "Nothing playing");
    } else {
      drawScroll(artist, 9);
      drawScroll(title, 19);

      long cur = posMs + (playing ? (long)(millis() - posBase) : 0);
      if (cur < 0) cur = 0;
      if (lenMs > 0 && cur > lenMs) cur = lenMs;

      int fill = lenMs > 0 ? (int)((long long)cur * 126 / lenMs) : 0;
      u8g2.drawFrame(0, 22, 128, 3);
      u8g2.drawBox(1, 23, fill, 1);

      u8g2.setFont(u8g2_font_5x7_tr);
      char t[12];
      fmtTime(t, sizeof(t), cur);
      u8g2.drawStr(0, 31, t);
      fmtTime(t, sizeof(t), lenMs);
      u8g2.drawStr(128 - strlen(t) * 5, 31, t);
      u8g2.drawStr(playing ? 61 : 58, 31, playing ? ">" : "||");
    }

  } else {                                   
    if (title[0] == 0)     u8g2.drawStr(0, 20, "Nothing playing");
    else if (lys == 1)     u8g2.drawStr(0, 20, "Loading lyrics...");
    else if (lys == 0)     u8g2.drawStr(0, 20, "No synced lyrics");
    else if (lvoid setup() {
  Serial.begin(115200);
  for (int i = 0; i < 6; i++) {
    pinMode(PINS[i], INPUT_PULLUP);
    state[i] = lastRaw[i] = (digitalRead(PINS[i]) == LOW);
  }
  pixel.begin();
  pixel.setBrightness(76);
  pixel.setPixelColor(0, pixel.Color(0, 0, 255));
  pixel.show();

  u8g2.begin();
  Keyboard.begin();
}

void loop() {
  readSerial();

  unsigned long now = millis();
  for (int i = 0; i < 6; i++) {
    bool raw = (digitalRead(PINS[i]) == LOW);
    if (raw != lastRaw[i]) { lastRaw[i] = raw; lastChange[i] = now; }

    if (raw != state[i] && now - lastChange[i] >= DEBOUNCE_MS) {
      state[i] = raw;
      if (oledMode == 2) dirty = true;
      if (state[i]) {
        onPress(i);
        holdStart[i] = lastRepeat[i] = now;
      }
    }

    if (state[i] && i < 2 && now - holdStart[i] > 400 && now - lastRepeat[i] > 100) {
      lastRepeat[i] = now;
      onPress(i);
    }
  }

  static unsigned long lastDraw = 0;
  if (now - lastDraw >= 250 && (dirty || oledMode == 1 || oledMode == 3)) {
    lastDraw = now;
    dirty = false;
    draw();
  }
}