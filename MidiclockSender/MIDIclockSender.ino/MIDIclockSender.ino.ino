// MIDI Clock para Arduino Nano
// - Encoder: cambia el BPM en pasos de 0,01 / 0,02 / 0,05 segun la velocidad
// - Boton (pulsacion corta): Start / Stop (envia 0xFA / 0xFC)
// - Pantalla: BPM con dos decimales (enteros grandes, decimales mas pequenos)
// - BPM inicial: 130.00
// - Reloj calibrado (CAL_PPM)
//
// Conexiones:
//   OLED:    SDA -> A4, SCL -> A5, VCC -> 5V (o 3V3), GND -> GND
//   Encoder: SW -> D2, CLK -> D3, DT -> D4, GND -> GND
//   MIDI OUT (DIN): TX1 (D1) -> 220 ohm -> pin 5 del DIN
//                   5V -> 330 ohm -> pin 4 del DIN
//                   GND -> pin 2 del DIN
//   IMPORTANTE: desconecta el cable DIN de TX1 al subir el sketch.
//
// Libreria: SSD1306Ascii (Bill Greiman)
// Placa: Arduino Nano, Procesador: ATmega328P (Old Bootloader)

#include <Wire.h>
#include "SSD1306Ascii.h"
#include "SSD1306AsciiWire.h"

#define OLED_ADDR 0x3C

// Pon aqui el MISMO valor que te funciono en el sketch de prueba:
//   0 = SSD1306 128x64,  1 = SH1106 128x64,  2 = SSD1306 128x32
#define OLED_TYPE 0

// Fuente de numeros. Si no se ve el punto decimal o los digitos, cambia a:
//   #define BPM_FONT Adafruit5x7
//   #define INT_GLYPH_W 12
//   #define FRAC_GLYPH_W 6
// (y BPM_ROW a 3 y FRAC_ROW a 4 en pantallas de 64 px de alto)
#define BPM_FONT lcdnums12x16
#define INT_GLYPH_W  24
#define FRAC_GLYPH_W 12

#if OLED_TYPE == 2
  #define BPM_ROW  0
  #define FRAC_ROW 2
#else
  #define BPM_ROW  2
  #define FRAC_ROW 4
#endif

// 1 = envia el clock siempre
// 0 = envia el clock solo mientras esta en marcha
#define CLOCK_ALWAYS 1

// Calibracion del reloj de la placa, en partes por millon (ppm).
#define CAL_PPM -1805
const float CAL_FACTOR = 1.0f + (CAL_PPM) / 1000000.0f;

SSD1306AsciiWire oled;

const byte ENC_SW  = 2;
const byte ENC_CLK = 3;
const byte ENC_DT  = 4;

// BPM en centesimas (13000 = 130.00)
int bpm100 = 13000;
const int BPM_MIN100 = 4000;
const int BPM_MAX100 = 24000;

volatile bool running = false;

// ---------- Encoder (por interrupcion, no pierde pasos) ----------
const int8_t encoderTable[16] = {
   0, -1,  1,  0,
   1,  0,  0, -1,
  -1,  0,  0,  1,
   0,  1, -1,  0
};

volatile byte encState = 0;
volatile int8_t encSteps = 0;
volatile int encPending = 0;
volatile unsigned long encLastMs = 0;
volatile bool encFirst = true;

// Pasos en centesimas de BPM.
// Se mantienen los mismos tiempos de aceleracion del codigo original.
int getAcceleration(unsigned long elapsed) {
  if (elapsed < 200) return 5;  // rapido: 0,05 BPM
  if (elapsed < 440) return 2;  // normal: 0,02 BPM
  return 1;                     // lento:  0,01 BPM
}

ISR(PCINT2_vect) {
  byte clk = (PIND >> 3) & 1;      // D3
  byte dt  = (PIND >> 4) & 1;      // D4
  byte newState = (clk << 1) | dt;

  if (newState == encState) return;

  encSteps += encoderTable[(encState << 2) | newState];
  encState = newState;

  if (encSteps >= 4 || encSteps <= -4) {
    unsigned long now = millis();

    // El primer movimiento tambien es de 0,01 BPM.
    int amount = 1;
    if (!encFirst) amount = getAcceleration(now - encLastMs);

    // Sentido de giro igual que en tu programa original.
    encPending += (encSteps >= 4) ? -amount : amount;

    encSteps = 0;
    encLastMs = now;
    encFirst = false;
  }
}

// ---------- MIDI clock (Timer1, 24 pulsos por negra) ----------
ISR(TIMER1_COMPA_vect) {
#if CLOCK_ALWAYS
  Serial.write((uint8_t)0xF8);
#else
  if (running) Serial.write((uint8_t)0xF8);
#endif
}

void applyTempo() {
  unsigned long ocr;
  byte cs;

  if (bpm100 >= 8000) {
    // prescaler 8: 0,5 us por tick
    ocr = (unsigned long)(500000000.0f * CAL_FACTOR / bpm100 + 0.5f) - 1;
    cs = _BV(CS11);
  } else {
    // prescaler 64: 4 us por tick (tempos lentos)
    ocr = (unsigned long)(62500000.0f * CAL_FACTOR / bpm100 + 0.5f) - 1;
    cs = _BV(CS11) | _BV(CS10);
  }

  noInterrupts();
  OCR1A = (uint16_t)ocr;
  TCCR1B = _BV(WGM12) | cs;        // modo CTC
  if (TCNT1 >= (uint16_t)ocr) TCNT1 = 0;
  interrupts();
}

// ---------- Pantalla ----------
// Se conserva tapMode en false para mantener intacta la linea
// original de inversion de pantalla dentro de drawBpm().
bool tapMode = false;
bool dirty = true;
bool forceRedraw = true;
char shown[8] = {0};
byte shownLen = 0;

void drawBpm() {
  char buf[10];
  snprintf(buf, sizeof(buf), "%d.%02d", bpm100 / 100, bpm100 % 100);
  byte len = strlen(buf);
  byte intLen = len - 3;           // digitos antes del punto

  if (len != shownLen) {
    oled.clear();
    shownLen = len;
    memset(shown, 0, sizeof(shown));
  }
  if (forceRedraw) {
    memset(shown, 0, sizeof(shown));
    forceRedraw = false;
  }

  oled.setInvertMode(tapMode);

  byte totalW = intLen * INT_GLYPH_W + 3 * FRAC_GLYPH_W;
  byte col0 = (128 - totalW) / 2;

  for (byte i = 0; i < len; i++) {
    if (buf[i] == shown[i]) continue;

    if (i < intLen) {
      oled.set2X();
      oled.setCursor(col0 + i * INT_GLYPH_W, BPM_ROW);
    } else {
      oled.set1X();
      oled.setCursor(col0 + intLen * INT_GLYPH_W + (i - intLen) * FRAC_GLYPH_W,
                     FRAC_ROW);
    }
    oled.print(buf[i]);
    shown[i] = buf[i];
  }
}

void setBpm(int value) {
  value = constrain(value, BPM_MIN100, BPM_MAX100);
  if (value != bpm100) {
    bpm100 = value;
    applyTempo();
    dirty = true;
  }
}

// ---------- Start / Stop ----------
void toggleRun() {
  noInterrupts();
  if (!running) {
    TCNT1 = 0;                      // el primer 0xF8 llega un periodo despues
    Serial.write((uint8_t)0xFA);    // Start
    running = true;
  } else {
    running = false;
    Serial.write((uint8_t)0xFC);    // Stop
  }
  interrupts();
}

// ---------- Boton: solo Start / Stop ----------
bool btnDown = false;
unsigned long btnChange = 0;

void readButton() {
  unsigned long now = millis();
  bool down = (digitalRead(ENC_SW) == LOW);

  if (down != btnDown && now - btnChange > 25) {
    btnDown = down;
    btnChange = now;

    // Ejecuta Start/Stop al soltar el boton.
    if (!down) {
      toggleRun();
    }
  }
}

// ---------- Setup / loop ----------
void setup() {
  Serial.begin(31250);               // MIDI

  pinMode(ENC_SW,  INPUT_PULLUP);
  pinMode(ENC_CLK, INPUT_PULLUP);
  pinMode(ENC_DT,  INPUT_PULLUP);

  encState = (digitalRead(ENC_CLK) << 1) | digitalRead(ENC_DT);

  delay(300);                        // la pantalla necesita arrancar

  Wire.begin();                      // bus a 100 kHz

#if OLED_TYPE == 0
  oled.begin(&Adafruit128x64, OLED_ADDR);
#elif OLED_TYPE == 1
  oled.begin(&SH1106_128x64, OLED_ADDR);
#else
  oled.begin(&Adafruit128x32, OLED_ADDR);
#endif

  oled.setFont(BPM_FONT);
  oled.clear();

  // Interrupciones del encoder (D3 y D4)
  PCICR  |= _BV(PCIE2);
  PCMSK2 |= _BV(PCINT19) | _BV(PCINT20);

  // Timer1 para el MIDI clock
  TCCR1A = 0;
  TCNT1 = 0;
  TIMSK1 = _BV(OCIE1A);
  applyTempo();

  drawBpm();
}

void loop() {
  // Cambios del encoder
  int pending;
  noInterrupts();
  pending = encPending;
  encPending = 0;
  interrupts();

  if (pending != 0) setBpm(bpm100 + pending);

  readButton();

  if (dirty) {
    dirty = false;
    drawBpm();
  }
}