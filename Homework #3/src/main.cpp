#include <Arduino.h>

// Definirea pinilor conform cerintei
const int PIN_BUILTIN_LED = 2;       // Heartbeat LED
const int PIN_EXTERNAL_LED = 18;     // LED-ul care simuleaza ventilatorul (PWM)
const int PIN_POTENTIOMETER = 34;    // Potentiometrul (intrare analogica)
const int PIN_RGB_R = 25;            // RGB LED - Rosu
const int PIN_RGB_G = 26;            // RGB LED - Verde
const int PIN_RGB_B = 27;            // RGB LED - Albastru
const int PIN_BUZZER = 23;           // Buzzer

// RGB cu catod comun: pinul comun la GND, culoarea se aprinde pe HIGH
// (pune true pentru anod comun: pinul comun la 3.3V, culoarea se aprinde pe LOW)
const bool RGB_COMMON_ANODE = false;

// Setari pentru PWM (pe ESP32 se foloseste LEDC)
const int freq = 5000;
const int ledChannel = 1;            // NU canalul 0: tone() foloseste implicit canalul 0
const int resolution = 8;            // Rezolutie de 8 biti (valori 0 - 255)

// Canale PWM pentru RGB (ca sa putem amesteca culorile)
const int rgbChannelR = 2;
const int rgbChannelG = 3;
const int rgbChannelB = 4;

// Verdele e mult mai puternic decat rosul, asa ca pentru galben il reducem
const int YELLOW_GREEN_LEVEL = 60;   // 0 - 255

// Praguri ADC (0 - 4095 impartit in 3 parti egale)
const int THRESHOLD_LOW_MID = 1365;
const int THRESHOLD_MID_HIGH = 2730;
const int HYSTERESIS = 80;           // Bonus: evita comutarea rapida langa praguri

// Bonus: netezirea citirilor (filtru exponential)
const float SMOOTHING = 0.15;        // 0 < SMOOTHING <= 1 (mai mic = mai neted)
float smoothedAdc = 0;

// Variabile pentru Heartbeat (fara delay!)
unsigned long previousMillisBlink = 0;
const long intervalBlink = 500;      // Clipeste la fiecare 500ms
bool ledState = LOW;

// Variabile pentru Serial Debugging la intervale regulate (fara delay!)
unsigned long previousMillisSerial = 0;
const long intervalSerial = 500;     // Printeaza la fiecare 500ms

// Variabila pentru memorarea starii anterioare a pragului (pentru buzzer)
int lastZone = -1;                   // 0 = jos, 1 = mediu, 2 = sus

// Determina zona; pragurile se muta cu HYSTERESIS in functie de zona curenta,
// astfel incat trebuie depasit clar pragul ca sa se schimbe culoarea
int computeZone(int adc, int previousZone) {
  int lowMid = THRESHOLD_LOW_MID;
  int midHigh = THRESHOLD_MID_HIGH;

  if (previousZone == 0) {
    lowMid += HYSTERESIS;
  } else if (previousZone == 1) {
    lowMid -= HYSTERESIS;
    midHigh += HYSTERESIS;
  } else if (previousZone == 2) {
    midHigh -= HYSTERESIS;
  }

  if (adc < lowMid) return 0;
  if (adc < midHigh) return 1;
  return 2;
}

// Intensitati 0 - 255 pentru fiecare culoare
void setRgb(int r, int g, int b) {
  ledcWrite(rgbChannelR, RGB_COMMON_ANODE ? 255 - r : r);
  ledcWrite(rgbChannelG, RGB_COMMON_ANODE ? 255 - g : g);
  ledcWrite(rgbChannelB, RGB_COMMON_ANODE ? 255 - b : b);
}

void setup() {
  // Initializare Serial pentru debugging
  Serial.begin(115200);

  // Configurare pini digitali
  pinMode(PIN_BUILTIN_LED, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  // Configurare PWM pentru External LED (fan speed)
  ledcSetup(ledChannel, freq, resolution);
  ledcAttachPin(PIN_EXTERNAL_LED, ledChannel);

  // Configurare PWM pentru RGB
  ledcSetup(rgbChannelR, freq, resolution);
  ledcSetup(rgbChannelG, freq, resolution);
  ledcSetup(rgbChannelB, freq, resolution);
  ledcAttachPin(PIN_RGB_R, rgbChannelR);
  ledcAttachPin(PIN_RGB_G, rgbChannelG);
  ledcAttachPin(PIN_RGB_B, rgbChannelB);

  // Pornim filtrul de la valoarea reala, nu de la 0
  smoothedAdc = analogRead(PIN_POTENTIOMETER);
}

void loop() {
  unsigned long currentMillis = millis();

  // ==========================================
  // 1. SYSTEM HEARTBEAT (fara delay)
  // ==========================================
  if (currentMillis - previousMillisBlink >= intervalBlink) {
    previousMillisBlink = currentMillis;
    ledState = !ledState;
    digitalWrite(PIN_BUILTIN_LED, ledState);
  }

  // ==========================================
  // 2. CITIRE POTENTIOMETRU SI CONTROL VITEZA
  // ==========================================
  int rawAdc = analogRead(PIN_POTENTIOMETER); // Valoare intre 0 si 4095
  smoothedAdc += SMOOTHING * (rawAdc - smoothedAdc);
  int adcValue = (int)(smoothedAdc + 0.5);

  // Conversie ADC (0 - 4095) in interval PWM (0 - 255)
  int pwmValue = map(adcValue, 0, 4095, 0, 255);
  ledcWrite(ledChannel, pwmValue); // Seteaza luminozitatea LED-ului extern

  // ==========================================
  // 3. RGB STATUS INDICATOR
  // ==========================================
  int currentZone = computeZone(adcValue, lastZone);
  const char *levelStr;

  if (currentZone == 0) {
    levelStr = "Low (Blue)";
    setRgb(0, 0, 255);
  }
  else if (currentZone == 1) {
    levelStr = "Medium (Yellow)";
    setRgb(255, YELLOW_GREEN_LEVEL, 0);
  }
  else {
    levelStr = "High (Red)";
    setRgb(255, 0, 0);
  }

  // ==========================================
  // 4. SOUND NOTIFICATIONS (Buzzer)
  // ==========================================
  // Se declanseaza DOAR la intrarea in zona superioara
  // (tone() cu durata nu blocheaza pe ESP32)
  if (currentZone == 2 && lastZone != 2) {
    tone(PIN_BUZZER, 1000, 200); // Sunet scurt
  }
  lastZone = currentZone;

  // ==========================================
  // 6. SERIAL DEBUGGING (fara delay in bucla)
  // ==========================================
  if (currentMillis - previousMillisSerial >= intervalSerial) {
    previousMillisSerial = currentMillis;

    Serial.print("ADC Raw: ");
    Serial.print(rawAdc);
    Serial.print(" | ADC Smoothed: ");
    Serial.print(adcValue);
    Serial.print(" | PWM Output: ");
    Serial.print(pwmValue);
    Serial.print(" | Level: ");
    Serial.println(levelStr);
  }

  // Nu folosim delay() in loop: bucla ruleaza complet fluid.
}
