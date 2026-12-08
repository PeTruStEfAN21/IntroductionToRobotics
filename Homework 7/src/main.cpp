
#include "esp_log.h"
#include <cstdint>
#include "driver/gpio.h"
#include "hal/adc_types.h"
#include <cstring>
#include "esp_err.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "driver/ledc.h"
#include "freertos/queue.h"
#include <algorithm>
#include "driver/i2c_master.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_timer.h"
#include <cmath>
#include <cstdio>
#include "esp_random.h"

// ============================================================================
// Configuration: pins and tuning (was config.h)
// ============================================================================

// Homework 7 - "SPIKE!" volleyball on a 16x2 LCD
// All pin assignments and gameplay tuning values live in this file.


namespace pins {
// HD44780 LCD, 4-bit parallel mode (RW tied to GND)
constexpr gpio_num_t LCD_RS = GPIO_NUM_23;
constexpr gpio_num_t LCD_E = GPIO_NUM_22;
constexpr gpio_num_t LCD_D4 = GPIO_NUM_21;
constexpr gpio_num_t LCD_D5 = GPIO_NUM_19;
constexpr gpio_num_t LCD_D6 = GPIO_NUM_18;
constexpr gpio_num_t LCD_D7 = GPIO_NUM_17;

// MPU6050 on I2C
constexpr gpio_num_t I2C_SDA = GPIO_NUM_25;
constexpr gpio_num_t I2C_SCL = GPIO_NUM_26;

// HC-SR04 ultrasonic sensor (ECHO goes through a 1k/2k voltage divider)
constexpr gpio_num_t US_TRIG = GPIO_NUM_14;
constexpr gpio_num_t US_ECHO = GPIO_NUM_27;

// Passive buzzer driven by LEDC PWM
constexpr gpio_num_t BUZZER = GPIO_NUM_13;

// Joystick: button on a digital pin, X axis on ADC1
constexpr gpio_num_t JOY_SW = GPIO_NUM_32;
constexpr adc_channel_t JOY_X_CHANNEL = ADC_CHANNEL_7;  // GPIO35

// Photoresistor voltage divider on ADC1
constexpr adc_channel_t LDR_CHANNEL = ADC_CHANNEL_6;    // GPIO34
}  // namespace pins

namespace tuning {
// Hand distance (cm) mapped onto the 7 player columns
constexpr float HAND_NEAR_CM = 4.0f;
constexpr float HAND_FAR_CM = 20.0f;
constexpr float HAND_MAX_VALID_CM = 30.0f;

// Gestures read from the MPU6050 gyroscope. The board stays flat on the table and is
// twisted like a steering wheel: left = receive (bump / set / serve), right = hit (spike).
// GESTURE_AXIS: 0 = X, 1 = Y, 2 = Z (vertical). Flip GESTURE_SIGN if left and right are swapped.
constexpr int GESTURE_AXIS = 2;
constexpr int GESTURE_SIGN = 1;
constexpr float FLICK_UP_DPS = 80.0f;     // twist left
constexpr float SWING_DOWN_DPS = 80.0f;   // twist right
constexpr uint32_t GESTURE_COOLDOWN_MS = 400;
constexpr uint32_t GESTURE_BUFFER_MS = 200;

// Photoresistor: "covered" when the reading drops below this share of the ambient level
constexpr float LIGHT_COVER_RATIO = 0.55f;
constexpr float LIGHT_RELEASE_RATIO = 0.70f;

// Joystick X thresholds (raw ADC, 0..4095); flip if left and right are swapped
constexpr int JOY_LEFT_RAW = 1000;
constexpr int JOY_RIGHT_RAW = 3100;
constexpr bool JOY_X_INVERTED = false;
constexpr uint32_t LONG_PRESS_MS = 1500;

// Match rules
constexpr int POINTS_PER_SET = 7;
constexpr int SETS_TO_WIN = 2;

// Block (cover the photoresistor while the CPU spikes)
constexpr uint32_t BLOCK_COOLDOWN_MS = 700;
}  // namespace tuning

// ============================================================================
// Custom LCD characters (was glyphs.h)
// ============================================================================

// 5x8 custom characters. Players are drawn facing right; the CPU uses mirrored copies.

namespace glyph {

constexpr uint8_t PLAYER_IDLE_A[8] = {
    0b01110, 0b01110, 0b00100, 0b11111, 0b00100, 0b00100, 0b01010, 0b10001,
};
constexpr uint8_t PLAYER_IDLE_B[8] = {
    0b01110, 0b01110, 0b00100, 0b01110, 0b10101, 0b00100, 0b01010, 0b01010,
};
// Forearms together in front of the body: reception / set
constexpr uint8_t PLAYER_BUMP[8] = {
    0b01110, 0b01110, 0b00100, 0b01100, 0b10111, 0b00100, 0b01010, 0b10001,
};
// In the air, hitting arm up: spike (drawn on the top row)
constexpr uint8_t PLAYER_SPIKE[8] = {
    0b00011, 0b01110, 0b01110, 0b10100, 0b01110, 0b00100, 0b01010, 0b10010,
};
// Both arms straight up: block and celebration
constexpr uint8_t PLAYER_ARMS_UP[8] = {
    0b10001, 0b10001, 0b01110, 0b01110, 0b00100, 0b00100, 0b01010, 0b10001,
};
// Sitting on the floor: lost point / lost match
constexpr uint8_t PLAYER_DOWN[8] = {
    0b00000, 0b00000, 0b00000, 0b01110, 0b01110, 0b00100, 0b11110, 0b10011,
};

// Volleyball net (fills the bottom cell of column 7)
constexpr uint8_t NET[8] = {
    0b11111, 0b10101, 0b01010, 0b10101, 0b01010, 0b10101, 0b01010, 0b10101,
};

// Spinning ball for the title screen
constexpr uint8_t BALL_SPIN_A[8] = {
    0b00000, 0b01110, 0b11011, 0b10101, 0b11011, 0b01110, 0b00000, 0b00000,
};
constexpr uint8_t BALL_SPIN_B[8] = {
    0b00000, 0b01110, 0b10111, 0b11011, 0b11101, 0b01110, 0b00000, 0b00000,
};

inline void mirror(const uint8_t in[8], uint8_t out[8])
{
    for (int i = 0; i < 8; i++) {
        uint8_t v = in[i];
        out[i] = static_cast<uint8_t>(((v & 1) << 4) | ((v & 2) << 2) | (v & 4) | ((v & 8) >> 2) |
                                      ((v & 16) >> 4));
    }
}

}  // namespace glyph

// ============================================================================
// Module interfaces (were lcd.h, sensors.h, sound.h, storage.h, game.h)
// ============================================================================

// HD44780 16x2 driver with a frame buffer.
// Drawing functions only change the buffer; lcdFlush() sends the cells that changed,
// and lcdDefineChar() rewrites a CGRAM slot only when its pattern is different.

constexpr int LCD_COLS = 16;
constexpr int LCD_ROWS = 2;

void lcdInit();
void lcdDefineChar(uint8_t slot, const uint8_t pattern[8]);
void lcdClearBuffer();
void lcdPut(int col, int row, uint8_t ch);
void lcdPrint(int col, int row, const char *text);
void lcdPrintCentered(int row, const char *text);
void lcdFlush();

// All sensors are sampled by one FreeRTOS task with its own timing.
// Discrete actions (gestures, cover, button, joystick) arrive as events in a queue;
// continuous values (hand distance, light level) are read from a snapshot.

enum class InputEvent : uint8_t {
    FlickUp,     // MPU6050: quick twist to the left (bump / set / serve)
    SwingDown,   // MPU6050: quick twist to the right (spike)
    Cover,       // photoresistor covered (block)
    Button,      // joystick button short press
    LongPress,   // joystick button held (back to the title screen)
    JoyLeft,
    JoyRight,
};

struct SensorSnapshot {
    float handCm;        // filtered hand distance, negative when no hand is seen
    int lightRaw;
    int lightBaseline;
    bool lightCovered;
    float gestureRate;   // deg/s on the gesture axis
    bool imuOk;
};

void sensorsInit();
bool sensorsPollEvent(InputEvent &event);
SensorSnapshot sensorsSnapshot();
void sensorsCalibrateLight();
bool sensorsImuOk();

// Non-blocking sound effects on a passive buzzer.
// soundPlay() only posts a request; a dedicated task plays the notes.
// A new effect interrupts the one that is playing.

enum class Sfx {
    Swish,
    Hit,
    Set,
    Spike,
    Block,
    Net,
    PointWon,
    PointLost,
    Menu,
    Countdown,
    Go,
    SetWon,
    SetLost,
    MatchWon,
    MatchLost,
    Record,
    Boot,
};

void soundInit();
void soundPlay(Sfx effect);

// Records kept in NVS so they survive a reset or power loss.
struct Records {
    uint16_t bestRally;   // longest rally (number of times the ball crossed the net)
    uint16_t matchesWon;
    uint16_t matchesPlayed;
};

void storageInit();
Records storageLoad();
void storageSave(const Records &records);

// Game state machine, physics, CPU opponent and rendering.
// Runs in its own task with a fixed 20 ms tick.
void gameStart();

// ============================================================================
// LCD driver, HD44780 4-bit (was lcd.cpp)
// ============================================================================

namespace {

constexpr gpio_num_t DATA_PINS[4] = {pins::LCD_D4, pins::LCD_D5, pins::LCD_D6, pins::LCD_D7};

uint8_t frame[LCD_ROWS][LCD_COLS];
uint8_t shown[LCD_ROWS][LCD_COLS];
uint8_t cgram[8][8];
bool cgramValid[8] = {};

// Cursor position the LCD will write to next; -1 means unknown (after a CGRAM write)
int cursorCol = -1;
int cursorRow = -1;

void writeNibble(uint8_t value)
{
    for (int i = 0; i < 4; i++) {
        gpio_set_level(DATA_PINS[i], (value >> i) & 1);
    }
    esp_rom_delay_us(1);
    gpio_set_level(pins::LCD_E, 1);
    esp_rom_delay_us(1);
    gpio_set_level(pins::LCD_E, 0);
    esp_rom_delay_us(1);
}

void writeByte(uint8_t value, bool isData)
{
    gpio_set_level(pins::LCD_RS, isData ? 1 : 0);
    writeNibble(value >> 4);
    writeNibble(value & 0x0F);
    esp_rom_delay_us(45);  // typical execution time of a write is 37 us
}

void command(uint8_t value)
{
    writeByte(value, false);
    if (value == 0x01 || value == 0x02) {
        esp_rom_delay_us(2000);  // clear and home are slow commands
    }
}

void setCursor(int col, int row)
{
    command((row == 0 ? 0x80 : 0xC0) + col);
    cursorCol = col;
    cursorRow = row;
}

// The 4-bit initialization sequence also brings the LCD back in step if a noise pulse
// on E made it lose track of which nibble comes next (the screen then shows garbage).
void resync()
{
    gpio_set_level(pins::LCD_RS, 0);
    writeNibble(0x03);
    esp_rom_delay_us(4500);
    writeNibble(0x03);
    esp_rom_delay_us(150);
    writeNibble(0x03);
    esp_rom_delay_us(150);
    writeNibble(0x02);
    esp_rom_delay_us(150);
    command(0x28);  // 4-bit bus, 2 lines, 5x8 font
    command(0x06);  // cursor moves right, no shift
    command(0x0C);  // display on, cursor off
}

// Resync and redraw everything this often, so a glitch never stays on screen for long
constexpr int64_t RESYNC_PERIOD_US = 2000000;
int64_t lastResyncUs = 0;

}  // namespace

void lcdInit()
{
    gpio_config_t config = {};
    config.pin_bit_mask = (1ULL << pins::LCD_RS) | (1ULL << pins::LCD_E);
    for (gpio_num_t pin : DATA_PINS) {
        config.pin_bit_mask |= (1ULL << pin);
    }
    config.mode = GPIO_MODE_OUTPUT;
    ESP_ERROR_CHECK(gpio_config(&config));
    gpio_set_level(pins::LCD_RS, 0);
    gpio_set_level(pins::LCD_E, 0);

    // Power-on wait and the standard 4-bit initialization sequence
    vTaskDelay(pdMS_TO_TICKS(50));
    resync();
    command(0x08);  // display off
    command(0x01);  // clear
    command(0x0C);  // display on, cursor off

    memset(frame, ' ', sizeof(frame));
    memset(shown, ' ', sizeof(shown));
    cursorCol = -1;
    lastResyncUs = esp_timer_get_time();
}

void lcdDefineChar(uint8_t slot, const uint8_t pattern[8])
{
    if (slot >= 8) {
        return;
    }
    if (cgramValid[slot] && memcmp(cgram[slot], pattern, 8) == 0) {
        return;
    }
    command(0x40 | (slot << 3));
    for (int i = 0; i < 8; i++) {
        cgram[slot][i] = pattern[i] & 0x1F;
        writeByte(cgram[slot][i], true);
    }
    cgramValid[slot] = true;
    cursorCol = -1;  // the address counter now points into CGRAM
}

void lcdClearBuffer()
{
    memset(frame, ' ', sizeof(frame));
}

void lcdPut(int col, int row, uint8_t ch)
{
    if (col < 0 || col >= LCD_COLS || row < 0 || row >= LCD_ROWS) {
        return;
    }
    frame[row][col] = ch;
}

void lcdPrint(int col, int row, const char *text)
{
    while (*text && col < LCD_COLS) {
        lcdPut(col++, row, static_cast<uint8_t>(*text++));
    }
}

void lcdPrintCentered(int row, const char *text)
{
    int len = static_cast<int>(strlen(text));
    lcdPrint((LCD_COLS - len) / 2, row, text);
}

void lcdFlush()
{
    int64_t nowUs = esp_timer_get_time();
    if (nowUs - lastResyncUs >= RESYNC_PERIOD_US) {
        lastResyncUs = nowUs;
        resync();
        // Forget what the LCD shows so every cell and custom character is sent again
        memset(shown, 0xFF, sizeof(shown));
        for (int slot = 0; slot < 8; slot++) {
            if (cgramValid[slot]) {
                cgramValid[slot] = false;
                lcdDefineChar(slot, cgram[slot]);
            }
        }
        cursorCol = -1;
    }
    for (int row = 0; row < LCD_ROWS; row++) {
        for (int col = 0; col < LCD_COLS; col++) {
            if (frame[row][col] == shown[row][col]) {
                continue;
            }
            if (cursorRow != row || cursorCol != col) {
                setCursor(col, row);
            }
            writeByte(frame[row][col], true);
            shown[row][col] = frame[row][col];
            cursorCol++;
        }
    }
}

// ============================================================================
// Records in NVS (was storage.cpp)
// ============================================================================

namespace {
const char *TAG_NVS = "NVS";
const char *NVS_NAMESPACE = "spike";
}  // namespace

void storageInit()
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

Records storageLoad()
{
    Records records = {0, 0, 0};
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        ESP_LOGI(TAG_NVS, "No saved records yet");
        return records;
    }
    nvs_get_u16(handle, "best_rally", &records.bestRally);
    nvs_get_u16(handle, "won", &records.matchesWon);
    nvs_get_u16(handle, "played", &records.matchesPlayed);
    nvs_close(handle);
    ESP_LOGI(TAG_NVS, "Loaded: best rally %u, won %u of %u", records.bestRally, records.matchesWon,
             records.matchesPlayed);
    return records;
}

void storageSave(const Records &records)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        ESP_LOGE(TAG_NVS, "Cannot open NVS for writing");
        return;
    }
    nvs_set_u16(handle, "best_rally", records.bestRally);
    nvs_set_u16(handle, "won", records.matchesWon);
    nvs_set_u16(handle, "played", records.matchesPlayed);
    esp_err_t err = nvs_commit(handle);
    nvs_close(handle);
    ESP_LOGI(TAG_NVS, "Saved records (%s)", esp_err_to_name(err));
}

// ============================================================================
// Buzzer sound effects (was sound.cpp)
// ============================================================================

namespace {

const char *TAG_SOUND = "SOUND";

constexpr ledc_mode_t MODE = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t TIMER = LEDC_TIMER_0;
constexpr ledc_channel_t CHANNEL = LEDC_CHANNEL_0;
constexpr uint32_t DUTY_ON = 512;  // 50% of the 10-bit range

struct Note {
    uint16_t freq;  // 0 = rest
    uint16_t ms;
};

struct Melody {
    const Note *notes;
    uint8_t count;
};

#define MELODY(name) Melody{name, static_cast<uint8_t>(sizeof(name) / sizeof(Note))}

const Note SWISH[] = {{320, 12}};
const Note HIT[] = {{988, 28}};
const Note SET[] = {{784, 25}, {1175, 30}};
const Note SPIKE[] = {{1800, 20}, {1400, 20}, {1000, 25}, {650, 35}};
const Note BLOCK[] = {{1568, 35}, {0, 25}, {1568, 35}, {2093, 60}};
const Note NET[] = {{180, 70}, {140, 90}};
const Note POINT_WON[] = {{2093, 40}, {2349, 40}, {2093, 40}, {2349, 40}, {2637, 90}};
const Note POINT_LOST[] = {{392, 90}, {262, 160}};
const Note MENU[] = {{1319, 18}};
const Note COUNTDOWN[] = {{880, 70}};
const Note GO[] = {{1760, 160}};
const Note SET_WON[] = {{523, 90}, {659, 90}, {784, 90}, {1047, 220}};
const Note SET_LOST[] = {{659, 120}, {523, 120}, {392, 260}};
const Note MATCH_WON[] = {{523, 110}, {523, 110}, {784, 110}, {1047, 220}, {0, 60},
                          {988, 110}, {1047, 420}};
const Note MATCH_LOST[] = {{392, 200}, {370, 200}, {349, 200}, {330, 480}};
const Note RECORD[] = {{1047, 60}, {1319, 60}, {1568, 60}, {2093, 60}, {2637, 180}};
const Note BOOT[] = {{659, 70}, {988, 70}, {1319, 110}};

Melody melodyFor(Sfx effect)
{
    switch (effect) {
        case Sfx::Swish:     return MELODY(SWISH);
        case Sfx::Hit:       return MELODY(HIT);
        case Sfx::Set:       return MELODY(SET);
        case Sfx::Spike:     return MELODY(SPIKE);
        case Sfx::Block:     return MELODY(BLOCK);
        case Sfx::Net:       return MELODY(NET);
        case Sfx::PointWon:  return MELODY(POINT_WON);
        case Sfx::PointLost: return MELODY(POINT_LOST);
        case Sfx::Menu:      return MELODY(MENU);
        case Sfx::Countdown: return MELODY(COUNTDOWN);
        case Sfx::Go:        return MELODY(GO);
        case Sfx::SetWon:    return MELODY(SET_WON);
        case Sfx::SetLost:   return MELODY(SET_LOST);
        case Sfx::MatchWon:  return MELODY(MATCH_WON);
        case Sfx::MatchLost: return MELODY(MATCH_LOST);
        case Sfx::Record:    return MELODY(RECORD);
        case Sfx::Boot:      return MELODY(BOOT);
    }
    return MELODY(HIT);
}

QueueHandle_t requests = nullptr;

void toneOn(uint16_t freq)
{
    if (freq == 0) {
        ledc_set_duty(MODE, CHANNEL, 0);
    } else {
        ledc_set_freq(MODE, TIMER, freq);
        ledc_set_duty(MODE, CHANNEL, DUTY_ON);
    }
    ledc_update_duty(MODE, CHANNEL);
}

void toneOff()
{
    ledc_set_duty(MODE, CHANNEL, 0);
    ledc_update_duty(MODE, CHANNEL);
}

// Waiting on the queue with a timeout is the note timer:
// if a new request arrives the current melody stops at once.
void soundTask(void *)
{
    Melody current = {};
    while (true) {
        if (xQueueReceive(requests, &current, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        bool interrupted = true;
        while (interrupted) {
            interrupted = false;
            for (uint8_t i = 0; i < current.count; i++) {
                toneOn(current.notes[i].freq);
                TickType_t wait = pdMS_TO_TICKS(current.notes[i].ms);
                if (wait == 0) {
                    wait = 1;
                }
                if (xQueueReceive(requests, &current, wait) == pdTRUE) {
                    interrupted = true;
                    break;
                }
            }
        }
        toneOff();
    }
}

}  // namespace

void soundInit()
{
    ledc_timer_config_t timer = {};
    timer.speed_mode = MODE;
    timer.duty_resolution = LEDC_TIMER_10_BIT;
    timer.timer_num = TIMER;
    timer.freq_hz = 1000;
    timer.clk_cfg = LEDC_AUTO_CLK;
    ESP_ERROR_CHECK(ledc_timer_config(&timer));

    ledc_channel_config_t channel = {};
    channel.gpio_num = pins::BUZZER;
    channel.speed_mode = MODE;
    channel.channel = CHANNEL;
    channel.timer_sel = TIMER;
    channel.duty = 0;
    channel.hpoint = 0;
    ESP_ERROR_CHECK(ledc_channel_config(&channel));

    requests = xQueueCreate(1, sizeof(Melody));
    xTaskCreatePinnedToCore(soundTask, "sound", 2048, nullptr, 6, nullptr, 0);
    ESP_LOGI(TAG_SOUND, "Buzzer ready on GPIO%d", pins::BUZZER);
}

void soundPlay(Sfx effect)
{
    Melody melody = melodyFor(effect);
    xQueueOverwrite(requests, &melody);
}

// ============================================================================
// Sensors task (was sensors.cpp)
// ============================================================================

namespace {

const char *TAG_SENS = "SENS";

constexpr uint32_t SENSOR_TICK_MS = 10;            // task period
constexpr uint32_t ULTRASONIC_TICKS = 6;    // new ping every 60 ms
constexpr uint32_t LIGHT_TICKS = 2;         // photoresistor every 20 ms
constexpr uint32_t LOG_TICKS = 100;         // sensor log line every second
constexpr uint32_t BUTTON_DEBOUNCE_MS = 30;

// ---------------- Shared state ----------------
QueueHandle_t events = nullptr;
portMUX_TYPE snapshotLock = portMUX_INITIALIZER_UNLOCKED;
SensorSnapshot snapshot = {-1.0f, 0, 0, false, 0.0f, false};
volatile bool calibrateRequested = true;

uint32_t nowMs()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void pushEvent(InputEvent event)
{
    xQueueSend(events, &event, 0);
}

// ---------------- MPU6050 ----------------
constexpr uint8_t MPU_ADDR = 0x68;
constexpr uint8_t REG_CONFIG = 0x1A;
constexpr uint8_t REG_GYRO_CONFIG = 0x1B;
constexpr uint8_t REG_GYRO_XOUT_H = 0x43;
constexpr uint8_t REG_PWR_MGMT_1 = 0x6B;
constexpr uint8_t REG_WHO_AM_I = 0x75;
constexpr float GYRO_LSB_PER_DPS = 32.8f;   // +/-1000 deg/s range

i2c_master_bus_handle_t i2cBus = nullptr;
i2c_master_dev_handle_t mpu = nullptr;
bool imuOk = false;
uint32_t gestureReadyAt = 0;
float lastGestureRate = 0.0f;
float gyroPeak[3] = {0, 0, 0};   // largest |deg/s| per axis since the last log line
int gestureStreak = 0;           // >0: samples in a row past the left threshold, <0: right
int imuFailures = 0;
uint32_t imuCheckAt = 0;

esp_err_t mpuWrite(uint8_t reg, uint8_t value)
{
    uint8_t data[2] = {reg, value};
    return i2c_master_transmit(mpu, data, sizeof(data), 20);
}

esp_err_t mpuRead(uint8_t reg, uint8_t *data, size_t length)
{
    return i2c_master_transmit_receive(mpu, &reg, 1, data, length, 20);
}

bool configureImu()
{
    bool ok = mpuWrite(REG_PWR_MGMT_1, 0x01) == ESP_OK;   // wake up, gyro X as clock
    ok = ok && mpuWrite(REG_CONFIG, 0x03) == ESP_OK;      // 44 Hz low-pass filter
    ok = ok && mpuWrite(REG_GYRO_CONFIG, 0x10) == ESP_OK; // +/-1000 deg/s
    return ok;
}

void initImu()
{
    i2c_master_bus_config_t busConfig = {};
    busConfig.i2c_port = I2C_NUM_0;
    busConfig.sda_io_num = pins::I2C_SDA;
    busConfig.scl_io_num = pins::I2C_SCL;
    busConfig.clk_source = I2C_CLK_SRC_DEFAULT;
    busConfig.glitch_ignore_cnt = 7;
    busConfig.flags.enable_internal_pullup = true;
    ESP_ERROR_CHECK(i2c_new_master_bus(&busConfig, &i2cBus));

    i2c_device_config_t deviceConfig = {};
    deviceConfig.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    deviceConfig.device_address = MPU_ADDR;
    deviceConfig.scl_speed_hz = 400000;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(i2cBus, &deviceConfig, &mpu));

    uint8_t who = 0;
    if (mpuRead(REG_WHO_AM_I, &who, 1) != ESP_OK) {
        ESP_LOGE(TAG_SENS, "MPU6050 not responding: gestures fall back to the joystick");
        return;
    }
    if (who != 0x68) {
        ESP_LOGW(TAG_SENS, "MPU WHO_AM_I = 0x%02X (clone?), continuing", who);
    }
    bool ok = configureImu();
    imuOk = ok;
    ESP_LOGI(TAG_SENS, "MPU6050 %s (WHO_AM_I 0x%02X)", ok ? "ready" : "config failed", who);
}

void updateImu(uint32_t now)
{
    if (!imuOk) {
        return;
    }
    // Once a second check that the MPU was not reset by a supply glitch:
    // after a reset it sleeps and reports zeros, so wake it up and configure it again
    if (now >= imuCheckAt) {
        imuCheckAt = now + 1000;
        uint8_t power = 0;
        if (mpuRead(REG_PWR_MGMT_1, &power, 1) == ESP_OK && (power & 0x40)) {
            bool ok = configureImu();
            ESP_LOGW(TAG_SENS, "MPU6050 was asleep (reset?), configured again: %s", ok ? "ok" : "failed");
        }
    }

    uint8_t raw[6];
    if (mpuRead(REG_GYRO_XOUT_H, raw, sizeof(raw)) != ESP_OK) {
        gestureStreak = 0;
        if (++imuFailures == 20) {
            ESP_LOGW(TAG_SENS, "MPU6050 reads keep failing: check SDA (GPIO25) and SCL (GPIO26)");
        }
        return;
    }
    imuFailures = 0;
    int16_t axis[3];
    for (int i = 0; i < 3; i++) {
        axis[i] = static_cast<int16_t>((raw[2 * i] << 8) | raw[2 * i + 1]);
        if (axis[i] == INT16_MIN || axis[i] == INT16_MAX) {
            gestureStreak = 0;
            return;  // a saturated value is almost always a corrupted I2C read
        }
        gyroPeak[i] = std::max(gyroPeak[i], fabsf(axis[i] / GYRO_LSB_PER_DPS));
    }
    float rate = tuning::GESTURE_SIGN * axis[tuning::GESTURE_AXIS] / GYRO_LSB_PER_DPS;
    lastGestureRate = rate;

    // A real twist lasts tens of milliseconds, a noise spike one sample:
    // the rate must stay past the threshold for two samples in a row (10 ms apart)
    if (rate > tuning::FLICK_UP_DPS) {
        gestureStreak = gestureStreak > 0 ? gestureStreak + 1 : 1;
    } else if (rate < -tuning::SWING_DOWN_DPS) {
        gestureStreak = gestureStreak < 0 ? gestureStreak - 1 : -1;
    } else {
        gestureStreak = 0;
    }

    // The first strong peak decides the direction; the cooldown hides the return swing
    if (now < gestureReadyAt) {
        return;
    }
    if (gestureStreak >= 2) {
        pushEvent(InputEvent::FlickUp);
        gestureReadyAt = now + tuning::GESTURE_COOLDOWN_MS;
        ESP_LOGI(TAG_SENS, "Gesture TWIST LEFT = receive (%.0f deg/s)", rate);
    } else if (gestureStreak <= -2) {
        pushEvent(InputEvent::SwingDown);
        gestureReadyAt = now + tuning::GESTURE_COOLDOWN_MS;
        ESP_LOGI(TAG_SENS, "Gesture TWIST RIGHT = hit (%.0f deg/s)", rate);
    }
}

// ---------------- HC-SR04 (interrupt based, never busy-waits for the echo) ----------------
volatile int64_t echoRiseUs = 0;
volatile int32_t echoWidthUs = -1;
float handSamples[3] = {0, 0, 0};
int handSampleCount = 0;
int handMisses = 0;
float handFiltered = -1.0f;

void IRAM_ATTR echoIsr(void *)
{
    int64_t t = esp_timer_get_time();
    if (gpio_get_level(pins::US_ECHO)) {
        echoRiseUs = t;
    } else if (echoRiseUs != 0) {
        echoWidthUs = static_cast<int32_t>(t - echoRiseUs);
        echoRiseUs = 0;
    }
}

void initUltrasonic()
{
    gpio_config_t trig = {};
    trig.pin_bit_mask = 1ULL << pins::US_TRIG;
    trig.mode = GPIO_MODE_OUTPUT;
    ESP_ERROR_CHECK(gpio_config(&trig));
    gpio_set_level(pins::US_TRIG, 0);

    gpio_config_t echo = {};
    echo.pin_bit_mask = 1ULL << pins::US_ECHO;
    echo.mode = GPIO_MODE_INPUT;
    echo.intr_type = GPIO_INTR_ANYEDGE;
    ESP_ERROR_CHECK(gpio_config(&echo));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(pins::US_ECHO, echoIsr, nullptr));
}

float median3(float a, float b, float c)
{
    return std::max(std::min(a, b), std::min(std::max(a, b), c));
}

void updateUltrasonic()
{
    int32_t width = echoWidthUs;
    echoWidthUs = -1;

    float cm = width > 0 ? width * 0.0343f / 2.0f : -1.0f;
    if (cm >= 2.0f && cm <= tuning::HAND_MAX_VALID_CM) {
        handSamples[handSampleCount % 3] = cm;
        handSampleCount++;
        handMisses = 0;
        // A single echo is often a reflection: a hand counts only after three in a row
        if (handSampleCount >= 3) {
            float value = median3(handSamples[0], handSamples[1], handSamples[2]);
            handFiltered = handFiltered < 0 ? value : handFiltered + 0.6f * (value - handFiltered);
        }
    } else if (handFiltered < 0) {
        handSampleCount = 0;  // still looking for a hand: a miss restarts the count
    } else if (++handMisses >= 4) {
        handFiltered = -1.0f;  // no hand: the player keeps the last position
        handSampleCount = 0;
    }

    // Start the next ping only if the previous echo has finished
    if (gpio_get_level(pins::US_ECHO) == 0) {
        echoRiseUs = 0;
        gpio_set_level(pins::US_TRIG, 1);
        esp_rom_delay_us(10);
        gpio_set_level(pins::US_TRIG, 0);
    }
}

// ---------------- Photoresistor and joystick (ADC1 oneshot) ----------------
adc_oneshot_unit_handle_t adc = nullptr;
float lightBaseline = 0.0f;
int lightRaw = 0;
bool covered = false;
int coverStreak = 0;
int calibrationSum = 0;
int calibrationCount = 0;

void initAdc()
{
    adc_oneshot_unit_init_cfg_t unitConfig = {};
    unitConfig.unit_id = ADC_UNIT_1;
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unitConfig, &adc));

    adc_oneshot_chan_cfg_t channelConfig = {};
    channelConfig.atten = ADC_ATTEN_DB_12;
    channelConfig.bitwidth = ADC_BITWIDTH_12;
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc, pins::LDR_CHANNEL, &channelConfig));
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc, pins::JOY_X_CHANNEL, &channelConfig));
}

void updateLight()
{
    int raw = 0;
    if (adc_oneshot_read(adc, pins::LDR_CHANNEL, &raw) != ESP_OK) {
        return;
    }
    lightRaw = raw;

    if (calibrateRequested) {
        calibrateRequested = false;
        calibrationSum = 0;
        calibrationCount = 0;
        covered = false;
    }
    if (calibrationCount < 25) {
        calibrationSum += raw;
        if (++calibrationCount == 25) {
            lightBaseline = calibrationSum / 25.0f;
            ESP_LOGI(TAG_SENS, "Light calibrated: ambient = %.0f", lightBaseline);
            if (lightBaseline < 300) {
                ESP_LOGW(TAG_SENS, "Room too dark for the cover detection, add some light");
            }
        }
        return;
    }

    if (!covered) {
        lightBaseline += 0.005f * (raw - lightBaseline);  // follow slow ambient changes
        coverStreak = raw < lightBaseline * tuning::LIGHT_COVER_RATIO ? coverStreak + 1 : 0;
        if (coverStreak >= 3) {
            covered = true;
            pushEvent(InputEvent::Cover);
            ESP_LOGI(TAG_SENS, "Light COVERED (%d / ambient %.0f)", raw, lightBaseline);
        }
    } else if (raw > lightBaseline * tuning::LIGHT_RELEASE_RATIO) {
        covered = false;
        coverStreak = 0;
    }
}

enum class JoyZone { Center, Left, Right };
JoyZone joyZone = JoyZone::Center;
JoyZone joyCandidate = JoyZone::Center;
int joyCandidateCount = 0;
int joyRaw = 0;

// A zone must be read this many times in a row (20 ms apart) before it counts,
// so short glitches from a loose wire do not change the menu.
constexpr int JOY_STABLE_READS = 4;

void updateJoystickAxis()
{
    int raw = 0;
    if (adc_oneshot_read(adc, pins::JOY_X_CHANNEL, &raw) != ESP_OK) {
        return;
    }
    if (tuning::JOY_X_INVERTED) {
        raw = 4095 - raw;
    }
    joyRaw = raw;
    JoyZone zone = JoyZone::Center;
    if (raw < tuning::JOY_LEFT_RAW) {
        zone = JoyZone::Left;
    } else if (raw > tuning::JOY_RIGHT_RAW) {
        zone = JoyZone::Right;
    }
    if (zone != joyCandidate) {
        joyCandidate = zone;
        joyCandidateCount = 0;
    }
    if (joyCandidateCount < JOY_STABLE_READS) {
        joyCandidateCount++;
        if (joyCandidateCount < JOY_STABLE_READS) {
            return;
        }
    }
    if (zone != joyZone && zone != JoyZone::Center) {
        ESP_LOGI(TAG_SENS, "Joystick %s (raw %d)", zone == JoyZone::Left ? "LEFT" : "RIGHT", raw);
        pushEvent(zone == JoyZone::Left ? InputEvent::JoyLeft : InputEvent::JoyRight);
    }
    joyZone = zone;
}

// ---------------- Joystick button (debounced, short and long press) ----------------
int buttonStable = 1;
int buttonLastRead = 1;
uint32_t buttonChangedAt = 0;
uint32_t buttonPressedAt = 0;
bool longPressSent = false;

void initButton()
{
    gpio_config_t config = {};
    config.pin_bit_mask = 1ULL << pins::JOY_SW;
    config.mode = GPIO_MODE_INPUT;
    config.pull_up_en = GPIO_PULLUP_ENABLE;
    ESP_ERROR_CHECK(gpio_config(&config));
}

void updateButton(uint32_t now)
{
    int level = gpio_get_level(pins::JOY_SW);
    if (level != buttonLastRead) {
        buttonLastRead = level;
        buttonChangedAt = now;
    }
    if (now - buttonChangedAt >= BUTTON_DEBOUNCE_MS && level != buttonStable) {
        buttonStable = level;
        if (buttonStable == 0) {
            buttonPressedAt = now;
            longPressSent = false;
            pushEvent(InputEvent::Button);
        }
    }
    if (buttonStable == 0 && !longPressSent && now - buttonPressedAt >= tuning::LONG_PRESS_MS) {
        longPressSent = true;
        pushEvent(InputEvent::LongPress);
    }
}

// ---------------- Task ----------------
void publishSnapshot()
{
    portENTER_CRITICAL(&snapshotLock);
    snapshot.handCm = handFiltered;
    snapshot.lightRaw = lightRaw;
    snapshot.lightBaseline = static_cast<int>(lightBaseline);
    snapshot.lightCovered = covered;
    snapshot.gestureRate = lastGestureRate;
    snapshot.imuOk = imuOk;
    portEXIT_CRITICAL(&snapshotLock);
}

void sensorTask(void *)
{
    TickType_t lastWake = xTaskGetTickCount();
    uint32_t tick = 0;
    while (true) {
        uint32_t now = nowMs();
        updateImu(now);
        updateButton(now);
        if (tick % ULTRASONIC_TICKS == 0) {
            updateUltrasonic();
        }
        if (tick % LIGHT_TICKS == 0) {
            updateLight();
            updateJoystickAxis();
        }
        publishSnapshot();
        if (tick % LOG_TICKS == 0) {
            ESP_LOGI(TAG_SENS, "hand=%.1fcm light=%d/%.0f%s joyX=%d gyro peak X=%.0f Y=%.0f Z=%.0f dps",
                     handFiltered, lightRaw, lightBaseline, covered ? " COVERED" : "", joyRaw, gyroPeak[0],
                     gyroPeak[1], gyroPeak[2]);
            gyroPeak[0] = gyroPeak[1] = gyroPeak[2] = 0.0f;
        }
        tick++;
        vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(SENSOR_TICK_MS));
    }
}

}  // namespace

void sensorsInit()
{
    events = xQueueCreate(16, sizeof(InputEvent));
    initImu();
    initUltrasonic();
    initAdc();
    initButton();
    xTaskCreatePinnedToCore(sensorTask, "sensors", 4096, nullptr, 5, nullptr, 0);
}

bool sensorsPollEvent(InputEvent &event)
{
    return xQueueReceive(events, &event, 0) == pdTRUE;
}

SensorSnapshot sensorsSnapshot()
{
    portENTER_CRITICAL(&snapshotLock);
    SensorSnapshot copy = snapshot;
    portEXIT_CRITICAL(&snapshotLock);
    return copy;
}

void sensorsCalibrateLight()
{
    calibrateRequested = true;
}

bool sensorsImuOk()
{
    return imuOk;
}

// ============================================================================
// Game: state machine, physics, CPU, rendering (was game.cpp)
// ============================================================================

namespace {

const char *TAG_GAME = "GAME";

constexpr uint32_t GAME_TICK_MS = 20;
constexpr float DT = GAME_TICK_MS / 1000.0f;

// ---------------- Court geometry (pixels, 16 cells x 5 = 80 wide, 2 rows x 8 = 16 high) ----------------
constexpr float NET_X0 = 35.0f;   // the net fills the bottom cell of column 7
constexpr float NET_X1 = 39.0f;
constexpr float NET_TOP = 8.0f;
constexpr float MID_X = 37.0f;
constexpr float FLOOR_Y = 14.0f;  // ball center when it touches the floor
constexpr int NET_COL = 7;
constexpr int PLAYER_MIN_COL = 0;
constexpr int PLAYER_MAX_COL = 6;
constexpr int CPU_MIN_COL = 8;
constexpr int CPU_MAX_COL = 15;
constexpr int CPU_HOME_COL = 12;
constexpr float REACH_PX = 4.5f;

constexpr float GRAVITY = 30.0f;     // px/s^2 for lobs and sets
constexpr float APEX_Y = 1.0f;
constexpr float SPIKE_VX = 65.0f;      // horizontal spike speed, px/s
constexpr float SPIKE_GRAVITY = 100.0f; // strong drop: flat over the net, then dives

constexpr float LOW_ZONE_Y = 8.0f;   // dig / set / lob happen below this height
constexpr float HIGH_ZONE_MIN_Y = 1.5f;
constexpr float HIGH_ZONE_MAX_Y = 7.5f;

constexpr uint8_t SLOT_PLAYER = 0;
constexpr uint8_t SLOT_CPU = 1;
constexpr uint8_t SLOT_NET = 2;
constexpr uint8_t SLOT_BALL_FIRST = 3;
constexpr uint8_t SLOT_BALL_LAST = 7;

// ---------------- Types ----------------
enum class State { Title, Countdown, Serve, Rally, PointPause, ScoreShow, SetOver, MatchOver };
enum class Side { Player, Cpu };
enum class Shot { None, Serve, Set, Lob, Spike, Block };
enum class Pose { Idle, Bump, Spike, ArmsUp, Down };

struct Ball {
    float x, y, vx, vy, g;
};

struct CpuProfile {
    uint32_t stepMs;
    uint32_t reactMs;
    float spikeChance;
    float errorChance;
    float ballSpeed;
    uint32_t playerBlockMs;
};

const char *DIFFICULTY_NAMES[3] = {"EASY", "NORMAL", "HARD"};
constexpr float DIFFICULTY_SKILL[3] = {0.15f, 0.45f, 0.75f};

// ---------------- Game data ----------------
State state = State::Title;
uint32_t stateStart = 0;
uint32_t now = 0;

int difficulty = 1;
float skill = 0.45f;
CpuProfile cpu = {};

int scorePlayer = 0;
int scoreCpu = 0;
int setsPlayer = 0;
int setsCpu = 0;
int setNumber = 1;
Side server = Side::Player;
Side setWinner = Side::Player;
int skillChange = 0;

Ball ball = {};
bool ballVisible = false;
bool ballLive = false;
bool rallyOver = false;
uint32_t landedAt = 0;
Side pointWinner = Side::Player;
const char *pointMessage = "";
Side lastTouch = Side::Player;
Side ballSide = Side::Player;
Shot lastShot = Shot::None;
int touches = 0;
int crossings = 0;
float rallySpeed = 1.0f;
int matchBestRally = 0;

int playerCol = 3;
Pose playerPose = Pose::Idle;
uint32_t playerPoseUntil = 0;
uint32_t blockUntil = 0;
uint32_t blockReadyAt = 0;
bool gesturePending = false;
InputEvent pendingGesture = InputEvent::FlickUp;
uint32_t pendingAt = 0;

int cpuCol = CPU_HOME_COL;
Pose cpuPose = Pose::Idle;
uint32_t cpuPoseUntil = 0;
uint32_t cpuNextStep = 0;
uint32_t cpuReactAt = 0;
uint32_t cpuRecoverUntil = 0;
uint32_t cpuServeAt = 0;
bool cpuWillSpike = false;
bool cpuWillErr = false;
bool cpuJumping = false;

Records records = {};
bool newRecord = false;
bool recordJinglePlayed = false;
uint32_t titlePageAt = 0;
int titlePage = 0;
bool imuAvailable = true;
int countdownStep = -1;

// ---------------- Helpers ----------------
uint32_t millisNow()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

float randomFloat()
{
    return (esp_random() & 0xFFFF) / 65535.0f;
}

float randomRange(float lo, float hi)
{
    return lo + (hi - lo) * randomFloat();
}

float lerp(float a, float b, float t)
{
    return a + (b - a) * t;
}

float colCenter(int col)
{
    return col * 5.0f + 2.0f;
}

Side other(Side side)
{
    return side == Side::Player ? Side::Cpu : Side::Player;
}

const char *stateName(State s)
{
    switch (s) {
        case State::Title:      return "TITLE";
        case State::Countdown:  return "COUNTDOWN";
        case State::Serve:      return "SERVE";
        case State::Rally:      return "RALLY";
        case State::PointPause: return "POINT";
        case State::ScoreShow:  return "SCORE";
        case State::SetOver:    return "SET_OVER";
        case State::MatchOver:  return "MATCH_OVER";
    }
    return "?";
}

void setState(State next)
{
    ESP_LOGI(TAG_GAME, "State %s -> %s", stateName(state), stateName(next));
    state = next;
    stateStart = now;
}

uint32_t inState()
{
    return now - stateStart;
}

// Difficulty is one "skill" number between 0 and 1; the CPU profile is derived from it.
void updateCpuProfile()
{
    cpu.stepMs = static_cast<uint32_t>(lerp(300, 115, skill));
    cpu.reactMs = static_cast<uint32_t>(lerp(320, 90, skill));
    cpu.spikeChance = lerp(0.20f, 0.80f, skill);
    cpu.errorChance = lerp(0.16f, 0.03f, skill);
    cpu.ballSpeed = lerp(0.85f, 1.15f, skill);
    cpu.playerBlockMs = static_cast<uint32_t>(lerp(520, 380, skill));
}

// ---------------- Ball physics ----------------
void stepBall(Ball &b, float dt)
{
    b.vy += b.g * dt;
    b.x += b.vx * dt;
    b.y += b.vy * dt;
}

bool touchesNet(const Ball &b)
{
    return b.x + 1.0f >= NET_X0 && b.x - 1.0f <= NET_X1 && b.y + 1.0f >= NET_TOP;
}

// Runs the same integration as the game to check a planned shot against the net
bool clearsNet(Ball b)
{
    for (int i = 0; i < 400; i++) {
        stepBall(b, DT);
        if (touchesNet(b)) {
            return false;
        }
        if (b.y >= FLOOR_Y) {
            return true;
        }
    }
    return true;
}

// High arc that peaks at apexY and lands at toX
Ball planLob(float x, float y, float toX, float apexY, float speed)
{
    apexY = std::min(apexY, y - 1.0f);
    float vy0 = -sqrtf(2.0f * GRAVITY * (y - apexY));
    float tUp = -vy0 / GRAVITY;
    float tDown = sqrtf(2.0f * (FLOOR_Y - apexY) / GRAVITY);
    float flight = tUp + tDown;
    Ball b = {x, y, (toX - x) / flight, vy0, GRAVITY};
    b.vx *= speed;
    b.vy *= speed;
    b.g *= speed * speed;  // same path, faster
    return b;
}

// Fast shot that stays flat over the net and then dives to the floor (topspin)
Ball planSpike(float x, float y, float toX, float speed)
{
    float dx = toX - x;
    float dy = FLOOR_Y - y;
    float flight = fabsf(dx) / SPIKE_VX;
    float vy0 = (dy - 0.5f * SPIKE_GRAVITY * flight * flight) / flight;
    Ball b = {x, y, dx / flight, vy0, SPIKE_GRAVITY};
    b.vx *= speed;
    b.vy *= speed;
    b.g *= speed * speed;
    return b;
}

// A spike is valid if it clears the net and stays on screen
bool spikeIsValid(Ball b)
{
    if (!clearsNet(b)) {
        return false;
    }
    for (int i = 0; i < 400 && b.y < FLOOR_Y; i++) {
        stepBall(b, DT);
        if (b.y < 0.5f) {
            return false;
        }
    }
    return true;
}

// Lob over the net; if the arc would hit the net, aim shorter (a steeper arc) until it clears
Ball planAttackLob(float x, float y, float toX, Side hitter, float speed)
{
    float step = hitter == Side::Player ? -4.0f : 4.0f;
    float limit = hitter == Side::Player ? NET_X1 + 5.0f : NET_X0 - 5.0f;
    Ball b = planLob(x, y, toX, APEX_Y, speed);
    while (!clearsNet(b)) {
        float next = toX + step;
        if ((hitter == Side::Player && next < limit) || (hitter == Side::Cpu && next > limit)) {
            break;
        }
        toX = next;
        b = planLob(x, y, toX, APEX_Y, speed);
    }
    return b;
}

// Spike aimed away from the defender; tries the targets from best to worst.
// Returns false when no target is reachable from this position.
bool planAttackSpike(float x, float y, Side hitter, float defenderX, bool smart, float speed,
                     Ball &out)
{
    float targets[6];
    for (int i = 0; i < 6; i++) {
        targets[i] = hitter == Side::Player ? 46.0f + i * 6.0f : 4.0f + i * 5.0f;
    }
    if (smart) {
        std::sort(targets, targets + 6, [defenderX](float a, float b) {
            return fabsf(a - defenderX) > fabsf(b - defenderX);
        });
    } else {
        std::swap(targets[0], targets[esp_random() % 6]);
    }
    for (float target : targets) {
        Ball b = planSpike(x, y, target, speed);
        if (spikeIsValid(b)) {
            out = b;
            return true;
        }
    }
    return false;
}

// Where the ball will be when it falls to height targetY
float predictX(const Ball &b, float targetY)
{
    if (b.y >= targetY && b.vy > 0) {
        return b.x;
    }
    float disc = b.vy * b.vy + 2.0f * b.g * (targetY - b.y);
    if (b.g <= 0 || disc < 0) {
        return b.x;
    }
    float t = (-b.vy + sqrtf(disc)) / b.g;
    return b.x + b.vx * t;
}

// ---------------- Player ----------------
bool playerBlocking()
{
    return now < blockUntil;
}

int playerEffectiveCol()
{
    return playerBlocking() ? PLAYER_MAX_COL : playerCol;
}

void updatePlayerColumn()
{
    SensorSnapshot s = sensorsSnapshot();
    if (s.handCm < 0) {
        return;  // no hand in front of the sensor: stay where you are
    }
    float range = tuning::HAND_FAR_CM - tuning::HAND_NEAR_CM;
    float pos = (s.handCm - tuning::HAND_NEAR_CM) / range * PLAYER_MAX_COL;
    pos = std::clamp(pos, 0.0f, static_cast<float>(PLAYER_MAX_COL));
    if (fabsf(pos - playerCol) > 0.6f) {  // hysteresis against jitter
        playerCol = static_cast<int>(lroundf(pos));
    }
}

void setPlayerPose(Pose pose, uint32_t ms)
{
    playerPose = pose;
    playerPoseUntil = now + ms;
}

void setCpuPose(Pose pose, uint32_t ms)
{
    cpuPose = pose;
    cpuPoseUntil = now + ms;
}

// ---------------- Rally flow ----------------
void endRally(Side winner, const char *message)
{
    rallyOver = true;
    pointWinner = winner;
    pointMessage = message;
    ESP_LOGI(TAG_GAME, "Rally over: %s (%s), %d crossings", winner == Side::Player ? "YOU" : "CPU",
             message, crossings);
}

const char *messageForLanding(Side landedOn)
{
    if (landedOn == Side::Cpu) {
        if (lastShot == Shot::Block) return "BLOCK!";
        if (lastTouch == Side::Player && lastShot == Shot::Spike) return "KILL SPIKE!";
        if (lastTouch == Side::Player && lastShot == Shot::Serve) return "ACE!";
        if (lastTouch == Side::Cpu) return "CPU MISSED";
        return "POINT!";
    }
    if (lastTouch == Side::Cpu && lastShot == Shot::Spike) return "SPIKED!";
    if (lastTouch == Side::Cpu && lastShot == Shot::Serve) return "CPU ACE";
    if (lastTouch == Side::Player) return "DROPPED IT";
    return "MISSED!";
}

void onBallCrossed(Side newSide)
{
    ballSide = newSide;
    touches = 0;
    crossings++;
    rallySpeed = cpu.ballSpeed * (1.0f + 0.04f * std::min(crossings, 10));
}

void playerHit(Shot shot)
{
    float speed = rallySpeed;
    switch (shot) {
        case Shot::Set:
            ball = planLob(ball.x, ball.y, colCenter(5) + randomRange(-1, 1), APEX_Y, speed * 0.95f);
            setPlayerPose(Pose::Bump, 220);
            soundPlay(Sfx::Set);
            break;
        case Shot::Lob:
            ball = planAttackLob(ball.x, ball.y, randomRange(46, 76), Side::Player, speed);
            setPlayerPose(Pose::Bump, 220);
            soundPlay(Sfx::Hit);
            break;
        case Shot::Spike:
            if (!planAttackSpike(ball.x, ball.y, Side::Player, colCenter(cpuCol),
                                 randomFloat() < 0.5f, speed, ball)) {
                playerHit(Shot::Lob);  // no angle for a spike from here: tip it over instead
                return;
            }
            setPlayerPose(Pose::Spike, 300);
            soundPlay(Sfx::Spike);
            break;
        default:
            return;
    }
    lastTouch = Side::Player;
    lastShot = shot;
    touches++;
    gesturePending = false;
    if (shot != Shot::Set) {
        cpuReactAt = now + cpu.reactMs;
    }
    ESP_LOGI(TAG_GAME, "Player %s at x=%.0f y=%.0f",
             shot == Shot::Set ? "SET" : shot == Shot::Lob ? "LOB" : "SPIKE", ball.x, ball.y);
}

void updatePlayerHits()
{
    if (gesturePending && now - pendingAt > tuning::GESTURE_BUFFER_MS) {
        gesturePending = false;
    }
    if (!gesturePending || ballSide != Side::Player || ball.vy <= 0 || playerBlocking()) {
        return;
    }
    bool inReach = fabsf(ball.x - colCenter(playerEffectiveCol())) <= REACH_PX;
    if (!inReach) {
        return;
    }
    bool highZone = ball.y >= HIGH_ZONE_MIN_Y && ball.y <= HIGH_ZONE_MAX_Y;
    if (highZone && touches == 1 && pendingGesture == InputEvent::SwingDown) {
        playerHit(Shot::Spike);
    } else if (ball.y >= LOW_ZONE_Y && touches < 2) {
        playerHit(touches == 0 ? Shot::Set : Shot::Lob);
    }
}

void tryBlock()
{
    if (now < blockReadyAt) {
        return;
    }
    blockUntil = now + cpu.playerBlockMs;
    blockReadyAt = blockUntil + tuning::BLOCK_COOLDOWN_MS;
    soundPlay(Sfx::Swish);
    ESP_LOGI(TAG_GAME, "Player jumps to BLOCK");
}

void updateBlock()
{
    if (!playerBlocking() || lastTouch != Side::Cpu || lastShot != Shot::Spike || ball.vx >= 0) {
        return;
    }
    if (ball.x >= NET_X0 - 4.0f && ball.x <= NET_X1 + 4.0f && ball.y <= 10.0f) {
        ball.x = NET_X1 + 2.0f;  // the hands push the ball back over the net
        ball.vx = fabsf(ball.vx) * 0.45f;
        ball.vy = 10.0f;
        ball.g = GRAVITY * 2.0f;
        lastTouch = Side::Player;
        lastShot = Shot::Block;
        soundPlay(Sfx::Block);
        ESP_LOGI(TAG_GAME, "BLOCK!");
    }
}

// ---------------- CPU ----------------
void cpuHit(Shot shot)
{
    float speed = rallySpeed;
    switch (shot) {
        case Shot::Set:
            ball = planLob(ball.x, ball.y, colCenter(10) + randomRange(-2, 2), APEX_Y, speed * 0.95f);
            cpuWillSpike = randomFloat() < cpu.spikeChance;
            cpuWillErr = !cpuWillSpike && randomFloat() < cpu.errorChance;
            setCpuPose(Pose::Bump, 220);
            soundPlay(Sfx::Hit);
            break;
        case Shot::Lob: {
            float target = cpuWillErr ? NET_X0 + 1.0f : randomRange(4, 30);
            ball = cpuWillErr ? planLob(ball.x, ball.y, target, 3.0f, speed)
                              : planAttackLob(ball.x, ball.y, target, Side::Cpu, speed);
            setCpuPose(Pose::Bump, 220);
            soundPlay(Sfx::Hit);
            break;
        }
        case Shot::Spike:
            if (!planAttackSpike(ball.x, ball.y, Side::Cpu, colCenter(playerCol), true, speed,
                                 ball)) {
                cpuHit(Shot::Lob);
                return;
            }
            setCpuPose(Pose::Spike, 260);
            cpuRecoverUntil = now + 450;
            soundPlay(Sfx::Spike);
            break;
        default:
            return;
    }
    lastTouch = Side::Cpu;
    lastShot = shot;
    touches++;
    cpuJumping = false;
    ESP_LOGI(TAG_GAME, "CPU %s%s", shot == Shot::Set ? "SET" : shot == Shot::Lob ? "LOB" : "SPIKE",
             (shot == Shot::Set && cpuWillSpike) ? " (spike coming)" : "");
}

int cpuTargetColumn()
{
    bool incoming = ballSide == Side::Cpu || (lastTouch == Side::Player && ball.vx > 0);
    if (!ballLive || rallyOver || !incoming) {
        return CPU_HOME_COL;
    }
    bool aimingToSpike = ballSide == Side::Cpu && touches == 1 && cpuWillSpike;
    float x = predictX(ball, aimingToSpike ? 3.5f : 10.5f);
    if (x <= NET_X1) {
        return CPU_HOME_COL;
    }
    int col = static_cast<int>(lroundf((x - 2.0f) / 5.0f));
    return std::clamp(col, CPU_MIN_COL, CPU_MAX_COL);
}

void updateCpuMovement()
{
    if (cpuJumping || now < cpuReactAt || now < cpuNextStep) {
        return;
    }
    int target = cpuTargetColumn();
    if (target != cpuCol) {
        cpuCol += target > cpuCol ? 1 : -1;
        cpuNextStep = now + cpu.stepMs;
    }
}

void updateCpuHits()
{
    if (ballSide != Side::Cpu || ball.vy <= 0 || now < cpuRecoverUntil) {
        return;
    }
    bool inReach = fabsf(ball.x - colCenter(cpuCol)) <= REACH_PX;
    if (touches == 0) {
        if (inReach && ball.y >= 10.0f) {
            cpuHit(Shot::Set);
        }
        return;
    }
    if (touches != 1) {
        return;
    }
    if (cpuWillSpike) {
        if (!cpuJumping && inReach && ball.y >= 1.2f && ball.y < 3.0f) {
            cpuJumping = true;  // visible wind-up: this is the cue to block
            setCpuPose(Pose::Spike, 1000);
        } else if (cpuJumping && ball.y >= 3.5f) {
            if (inReach) {
                cpuHit(Shot::Spike);
            } else {
                cpuJumping = false;
                cpuWillSpike = false;  // missed the timing, fall back to a lob
            }
        } else if (!cpuJumping && ball.y >= 3.0f) {
            cpuWillSpike = false;
        }
        return;
    }
    if (inReach && ball.y >= 10.0f) {
        cpuHit(Shot::Lob);
    }
}

// ---------------- Match flow ----------------
void resetRally()
{
    ballLive = false;
    ballVisible = true;
    rallyOver = false;
    touches = 0;
    crossings = 0;
    lastShot = Shot::None;
    gesturePending = false;
    cpuJumping = false;
    cpuWillSpike = false;
    cpuWillErr = false;
    cpuRecoverUntil = 0;
    blockUntil = 0;
    rallySpeed = cpu.ballSpeed;
    playerPose = Pose::Idle;
    cpuPose = Pose::Idle;
}

void startServe()
{
    resetRally();
    cpuCol = server == Side::Cpu ? CPU_MAX_COL - 1 : CPU_HOME_COL;
    cpuServeAt = now + 1100;
    setState(State::Serve);
}

void serveBall()
{
    if (server == Side::Player) {
        float x = colCenter(playerCol);
        ball = planAttackLob(x, 4.0f, randomRange(46, 76), Side::Player, rallySpeed);
        lastTouch = Side::Player;
        ballSide = Side::Player;
        setPlayerPose(Pose::Bump, 220);
        cpuReactAt = now + cpu.reactMs;
    } else {
        float x = colCenter(cpuCol);
        ball = planAttackLob(x, 4.0f, randomRange(4, 30), Side::Cpu, rallySpeed);
        lastTouch = Side::Cpu;
        ballSide = Side::Cpu;
        setCpuPose(Pose::Bump, 220);
    }
    lastShot = Shot::Serve;
    touches = 1;
    ballLive = true;
    soundPlay(Sfx::Hit);
    ESP_LOGI(TAG_GAME, "%s serves", server == Side::Player ? "Player" : "CPU");
    setState(State::Rally);
}

void startMatch()
{
    skill = DIFFICULTY_SKILL[difficulty];
    updateCpuProfile();
    scorePlayer = scoreCpu = 0;
    setsPlayer = setsCpu = 0;
    setNumber = 1;
    matchBestRally = 0;
    newRecord = false;
    recordJinglePlayed = false;
    server = Side::Player;
    countdownStep = -1;
    sensorsCalibrateLight();
    ESP_LOGI(TAG_GAME, "New match, difficulty %s (skill %.2f)", DIFFICULTY_NAMES[difficulty], skill);
    setState(State::Countdown);
}

void goTitle()
{
    titlePage = 0;
    titlePageAt = now;
    ballVisible = false;
    setState(State::Title);
}

bool setIsWon(int a, int b)
{
    return a >= tuning::POINTS_PER_SET && a - b >= 2;
}

bool atSetPoint(int a, int b)
{
    return a + 1 >= tuning::POINTS_PER_SET && a - b >= 1;
}

void finishSet()
{
    setWinner = scorePlayer > scoreCpu ? Side::Player : Side::Cpu;
    (setWinner == Side::Player ? setsPlayer : setsCpu)++;

    // Adaptive difficulty: the CPU gets better after losing a set and easier after winning one
    float before = skill;
    skill = std::clamp(skill + (setWinner == Side::Player ? 0.12f : -0.12f), 0.05f, 1.0f);
    skillChange = skill > before ? 1 : (skill < before ? -1 : 0);
    updateCpuProfile();

    soundPlay(setWinner == Side::Player ? Sfx::SetWon : Sfx::SetLost);
    ESP_LOGI(TAG_GAME, "Set %d to %s (%d-%d), sets %d-%d, CPU skill %.2f", setNumber,
             setWinner == Side::Player ? "YOU" : "CPU", scorePlayer, scoreCpu, setsPlayer, setsCpu,
             skill);
    setState(State::SetOver);
}

void finishMatch()
{
    bool won = setsPlayer > setsCpu;
    records.matchesPlayed++;
    if (won) {
        records.matchesWon++;
    }
    if (matchBestRally > records.bestRally) {
        records.bestRally = static_cast<uint16_t>(matchBestRally);
        newRecord = true;
    }
    storageSave(records);
    soundPlay(won ? Sfx::MatchWon : Sfx::MatchLost);
    ESP_LOGI(TAG_GAME, "Match over: %s %d-%d, best rally %d%s", won ? "YOU WIN" : "CPU WINS", setsPlayer,
             setsCpu, matchBestRally, newRecord ? " (NEW RECORD)" : "");
    setState(State::MatchOver);
}

// ---------------- Input ----------------
void handleEvent(InputEvent event)
{
    if (event == InputEvent::LongPress && state != State::Title) {
        soundPlay(Sfx::Menu);
        ESP_LOGI(TAG_GAME, "Long press: back to title");
        goTitle();
        return;
    }

    // Without the IMU the joystick replaces the gestures, so the game stays playable
    if (!imuAvailable && state == State::Rally) {
        if (event == InputEvent::Button) event = InputEvent::FlickUp;
        if (event == InputEvent::JoyRight) event = InputEvent::SwingDown;
    }

    switch (state) {
        case State::Title:
            if (event == InputEvent::JoyLeft || event == InputEvent::JoyRight) {
                difficulty = (difficulty + (event == InputEvent::JoyRight ? 1 : 2)) % 3;
                titlePage = 0;
                titlePageAt = now;
                soundPlay(Sfx::Menu);
            } else if (event == InputEvent::Button || event == InputEvent::FlickUp) {
                startMatch();
            }
            break;
        case State::Serve:
            if (server == Side::Player &&
                (event == InputEvent::FlickUp || event == InputEvent::Button)) {
                serveBall();
            }
            break;
        case State::Rally:
            if (event == InputEvent::FlickUp || event == InputEvent::SwingDown) {
                gesturePending = true;
                pendingGesture = event;
                pendingAt = now;
                soundPlay(Sfx::Swish);
            } else if (event == InputEvent::Cover) {
                tryBlock();
            }
            break;
        case State::MatchOver:
            if (inState() > 1500 && (event == InputEvent::Button || event == InputEvent::FlickUp)) {
                goTitle();
            }
            break;
        default:
            break;
    }
}

// ---------------- Per-state update ----------------
void updateRally()
{
    updatePlayerColumn();
    updateCpuMovement();

    if (ballLive) {
        stepBall(ball, DT);
        if (ball.x < 1.0f) {
            ball.x = 1.0f;
            ball.vx = fabsf(ball.vx) * 0.3f;
        } else if (ball.x > 78.0f) {
            ball.x = 78.0f;
            ball.vx = -fabsf(ball.vx) * 0.3f;
        }

        if (!rallyOver) {
            Side side = ball.x < MID_X ? Side::Player : Side::Cpu;
            if (side != ballSide) {
                onBallCrossed(side);
            }
            if (touchesNet(ball)) {
                soundPlay(Sfx::Net);
                endRally(other(lastTouch), lastTouch == Side::Player ? "INTO THE NET" : "CPU NET!");
                ball.vx = -ball.vx * 0.25f;
            } else {
                updateBlock();
                updatePlayerHits();
                updateCpuHits();
            }
        }

        if (ball.y >= FLOOR_Y) {
            ball.y = FLOOR_Y;
            ballLive = false;
            landedAt = now;
            if (!rallyOver) {
                Side landedOn = ball.x < MID_X ? Side::Player : Side::Cpu;
                endRally(other(landedOn), messageForLanding(landedOn));
            }
        }
    }

    if (rallyOver && !ballLive && now - landedAt > 350) {
        (pointWinner == Side::Player ? scorePlayer : scoreCpu)++;
        matchBestRally = std::max(matchBestRally, crossings);
        server = pointWinner;
        soundPlay(pointWinner == Side::Player ? Sfx::PointWon : Sfx::PointLost);
        ESP_LOGI(TAG_GAME, "Score: YOU %d - %d CPU (set %d)", scorePlayer, scoreCpu, setNumber);
        setState(State::PointPause);
    }
}

void update()
{
    switch (state) {
        case State::Title:
            break;
        case State::Countdown:
            if (inState() >= 2400) {
                startServe();
            } else {
                int step = static_cast<int>(inState() / 600);
                if (step != countdownStep) {
                    countdownStep = step;
                    soundPlay(step < 3 ? Sfx::Countdown : Sfx::Go);
                }
            }
            break;
        case State::Serve:
            updatePlayerColumn();
            updateCpuMovement();
            if (server == Side::Cpu && now >= cpuServeAt) {
                serveBall();
            }
            break;
        case State::Rally:
            updateRally();
            break;
        case State::PointPause:
            if (inState() >= 1000) {
                setState(State::ScoreShow);
            }
            break;
        case State::ScoreShow:
            if (inState() >= 1500) {
                if (setIsWon(scorePlayer, scoreCpu) || setIsWon(scoreCpu, scorePlayer)) {
                    finishSet();
                } else {
                    startServe();
                }
            }
            break;
        case State::SetOver:
            if (inState() >= 2800) {
                if (setsPlayer >= tuning::SETS_TO_WIN || setsCpu >= tuning::SETS_TO_WIN) {
                    finishMatch();
                } else {
                    setNumber++;
                    scorePlayer = scoreCpu = 0;
                    server = other(setWinner);  // the loser of the set serves first
                    setState(State::ScoreShow);
                }
            }
            break;
        case State::MatchOver:
            if (newRecord && !recordJinglePlayed && inState() > 2600) {
                recordJinglePlayed = true;
                soundPlay(Sfx::Record);
            }
            break;
    }
}

// ---------------- Rendering ----------------
const uint8_t *poseGlyph(Pose pose, bool animate)
{
    switch (pose) {
        case Pose::Bump:   return glyph::PLAYER_BUMP;
        case Pose::Spike:  return glyph::PLAYER_SPIKE;
        case Pose::ArmsUp: return glyph::PLAYER_ARMS_UP;
        case Pose::Down:   return glyph::PLAYER_DOWN;
        case Pose::Idle:   break;
    }
    return (animate && (now / 400) % 2) ? glyph::PLAYER_IDLE_B : glyph::PLAYER_IDLE_A;
}

struct Cell {
    int col, row;
    uint8_t pattern[8];
};

// Base pattern of every cell before the ball is drawn on top
const uint8_t *basePattern[LCD_ROWS][LCD_COLS];
uint8_t playerPattern[8];
uint8_t cpuPattern[8];

void placeSprite(int col, int row, uint8_t slot, const uint8_t *pattern)
{
    lcdPut(col, row, slot);
    basePattern[row][col] = pattern;
}

// Draws the ball (and its shadow on the floor) pixel by pixel into composite custom characters
void drawBall(float bx, float by)
{
    Cell cells[SLOT_BALL_LAST - SLOT_BALL_FIRST + 1];
    int count = 0;
    auto addPixel = [&](int px, int py) {
        if (px < 0 || px >= LCD_COLS * 5 || py < 0 || py >= LCD_ROWS * 8) {
            return;
        }
        int col = px / 5;
        int row = py / 8;
        Cell *cell = nullptr;
        for (int i = 0; i < count; i++) {
            if (cells[i].col == col && cells[i].row == row) {
                cell = &cells[i];
            }
        }
        if (!cell) {
            if (count >= static_cast<int>(sizeof(cells) / sizeof(cells[0]))) {
                return;
            }
            cell = &cells[count++];
            cell->col = col;
            cell->row = row;
            if (basePattern[row][col]) {
                memcpy(cell->pattern, basePattern[row][col], 8);
            } else {
                memset(cell->pattern, 0, 8);
            }
        }
        cell->pattern[py % 8] |= 1 << (4 - px % 5);
    };

    int cx = std::clamp(static_cast<int>(lroundf(bx)), 1, LCD_COLS * 5 - 2);
    int cy = std::clamp(static_cast<int>(lroundf(by)), 1, LCD_ROWS * 8 - 2);
    addPixel(cx, cy - 1);
    addPixel(cx - 1, cy);
    addPixel(cx, cy);
    addPixel(cx + 1, cy);
    addPixel(cx, cy + 1);
    if (cy + 1 < 8) {
        for (int dx = -1; dx <= 1; dx++) {
            addPixel(cx + dx, 15);  // shadow: shows where the ball is above the floor
        }
    }
    for (int i = 0; i < count; i++) {
        uint8_t slot = SLOT_BALL_FIRST + i;
        lcdDefineChar(slot, cells[i].pattern);
        lcdPut(cells[i].col, cells[i].row, slot);
    }
}

void renderCourt(const char *overlay)
{
    lcdClearBuffer();
    memset(basePattern, 0, sizeof(basePattern));

    bool rallyAnim = state == State::Serve || state == State::Rally;
    Pose pPose = now < playerPoseUntil ? playerPose : Pose::Idle;
    Pose cPose = now < cpuPoseUntil ? cpuPose : Pose::Idle;
    int pRow = 1;
    int pCol = playerCol;
    if (playerBlocking()) {
        pPose = Pose::ArmsUp;
        pRow = 0;
        pCol = PLAYER_MAX_COL;
    } else if (pPose == Pose::Spike) {
        pRow = 0;
    }
    if (state == State::PointPause) {
        pPose = pointWinner == Side::Player ? Pose::ArmsUp : Pose::Down;
        cPose = pointWinner == Side::Cpu ? Pose::ArmsUp : Pose::Down;
        pRow = 1;
    }
    int cRow = (cPose == Pose::Spike || cpuJumping) && state != State::PointPause ? 0 : 1;

    memcpy(playerPattern, poseGlyph(pPose, rallyAnim), 8);
    glyph::mirror(poseGlyph(cPose, rallyAnim), cpuPattern);
    lcdDefineChar(SLOT_PLAYER, playerPattern);
    lcdDefineChar(SLOT_CPU, cpuPattern);
    lcdDefineChar(SLOT_NET, glyph::NET);

    placeSprite(NET_COL, 1, SLOT_NET, glyph::NET);
    placeSprite(pCol, pRow, SLOT_PLAYER, playerPattern);
    placeSprite(cpuCol, cRow, SLOT_CPU, cpuPattern);

    if (ballVisible) {
        if (state == State::Serve) {
            float holder = server == Side::Player ? colCenter(playerCol) : colCenter(cpuCol);
            drawBall(holder, 4.0f);
        } else {
            drawBall(ball.x, ball.y);
        }
    }

    if (overlay) {
        char line[32];
        snprintf(line, sizeof(line), " %s ", overlay);
        lcdPrintCentered(0, line);
    }
    lcdFlush();
}

void renderTitle()
{
    lcdClearBuffer();
    bool ballLeft = (now / 700) % 2 == 0;
    lcdDefineChar(SLOT_PLAYER, ballLeft ? glyph::PLAYER_BUMP : poseGlyph(Pose::Idle, true));
    glyph::mirror(ballLeft ? poseGlyph(Pose::Idle, true) : glyph::PLAYER_BUMP, cpuPattern);
    lcdDefineChar(SLOT_CPU, cpuPattern);
    lcdDefineChar(SLOT_BALL_FIRST, (now / 150) % 2 ? glyph::BALL_SPIN_A : glyph::BALL_SPIN_B);

    lcdPut(1, 0, SLOT_PLAYER);
    lcdPut(14, 0, SLOT_CPU);
    lcdPut(ballLeft ? 3 : 12, 0, SLOT_BALL_FIRST);
    lcdPrint(5, 0, "SPIKE!");

    if (now - titlePageAt > 1800) {
        titlePageAt = now;
        titlePage = (titlePage + 1) % 4;
    }
    char line[32];
    switch (titlePage) {
        case 0:  snprintf(line, sizeof(line), "< %s >", DIFFICULTY_NAMES[difficulty]); break;
        case 1:  snprintf(line, sizeof(line), "Twist to start"); break;
        case 2:  snprintf(line, sizeof(line), "Best rally: %u", records.bestRally); break;
        default: snprintf(line, sizeof(line), "Wins: %u/%u", records.matchesWon, records.matchesPlayed); break;
    }
    lcdPrintCentered(1, line);
    lcdFlush();
}

void renderCountdown()
{
    lcdClearBuffer();
    int step = static_cast<int>(inState() / 600);
    lcdPrintCentered(0, step == 0 ? "Hands off light" : "GET READY");
    const char *labels[4] = {"3", "2", "1", "GO!"};
    lcdPrintCentered(1, labels[std::min(step, 3)]);
    lcdFlush();
}

void renderScore()
{
    lcdClearBuffer();
    char line[32];
    snprintf(line, sizeof(line), "YOU %2d : %-2d CPU", scorePlayer, scoreCpu);
    lcdPrintCentered(0, line);

    bool playerSetPoint = atSetPoint(scorePlayer, scoreCpu);
    bool cpuSetPoint = atSetPoint(scoreCpu, scorePlayer);
    bool matchPoint = (playerSetPoint && setsPlayer + 1 == tuning::SETS_TO_WIN) ||
                      (cpuSetPoint && setsCpu + 1 == tuning::SETS_TO_WIN);
    if ((playerSetPoint || cpuSetPoint) && (now / 600) % 2) {
        lcdPrintCentered(1, matchPoint ? "MATCH POINT!" : "SET POINT!");
    } else {
        snprintf(line, sizeof(line), "Set %d %s serve", setNumber,
                 server == Side::Player ? "You" : "CPU");
        lcdPrintCentered(1, line);
    }
    lcdFlush();
}

void renderSetOver()
{
    lcdClearBuffer();
    char line[32];
    snprintf(line, sizeof(line), "SET %d: %s", setNumber,
             setWinner == Side::Player ? "YOU WIN" : "CPU WINS");
    lcdPrintCentered(0, line);
    if (inState() < 1400 || skillChange == 0) {
        snprintf(line, sizeof(line), "Sets %d - %d", setsPlayer, setsCpu);
        lcdPrintCentered(1, line);
    } else {
        lcdPrintCentered(1, skillChange > 0 ? "CPU levels up!" : "CPU slows down");
    }
    lcdFlush();
}

void renderMatchOver()
{
    lcdClearBuffer();
    bool won = setsPlayer > setsCpu;
    bool cheer = (now / 300) % 2;
    Pose winnerPose = cheer ? Pose::ArmsUp : Pose::Idle;
    lcdDefineChar(SLOT_PLAYER, poseGlyph(won ? winnerPose : Pose::Down, false));
    glyph::mirror(poseGlyph(won ? Pose::Down : winnerPose, false), cpuPattern);
    lcdDefineChar(SLOT_CPU, cpuPattern);
    lcdPut(0, 0, SLOT_PLAYER);
    lcdPut(15, 0, SLOT_CPU);

    char line[32];
    snprintf(line, sizeof(line), "%s %d-%d", won ? "YOU WIN" : "CPU WINS", setsPlayer, setsCpu);
    lcdPrintCentered(0, line);

    int page = static_cast<int>((inState() / 1600) % 3);
    if (page == 0) {
        snprintf(line, sizeof(line), "Best rally: %d", matchBestRally);
    } else if (page == 1) {
        if (newRecord) {
            snprintf(line, sizeof(line), "NEW RECORD! %u", records.bestRally);
        } else {
            snprintf(line, sizeof(line), "Record: %u", records.bestRally);
        }
    } else {
        snprintf(line, sizeof(line), "Twist = restart");
    }
    lcdPrintCentered(1, line);
    lcdFlush();
}

void render()
{
    switch (state) {
        case State::Title:      renderTitle(); break;
        case State::Countdown:  renderCountdown(); break;
        case State::Serve:
        case State::Rally:      renderCourt(nullptr); break;
        case State::PointPause: renderCourt(pointMessage); break;
        case State::ScoreShow:  renderScore(); break;
        case State::SetOver:    renderSetOver(); break;
        case State::MatchOver:  renderMatchOver(); break;
    }
}

// ---------------- Task ----------------
void gameTask(void *)
{
    records = storageLoad();
    skill = DIFFICULTY_SKILL[difficulty];
    updateCpuProfile();
    now = millisNow();
    imuAvailable = sensorsImuOk();
    goTitle();
    soundPlay(Sfx::Boot);

    TickType_t lastWake = xTaskGetTickCount();
    while (true) {
        now = millisNow();
        InputEvent event;
        while (sensorsPollEvent(event)) {
            handleEvent(event);
        }
        update();
        render();
        vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(GAME_TICK_MS));
    }
}

}  // namespace

void gameStart()
{
    xTaskCreatePinnedToCore(gameTask, "game", 6144, nullptr, 5, nullptr, 1);
}

// ============================================================================
// Entry point
// ============================================================================

extern "C" void app_main(void)
{
    ESP_LOGI("MAIN", "SPIKE! booting");
    storageInit();
    lcdInit();
    soundInit();
    sensorsInit();
    gameStart();
}
