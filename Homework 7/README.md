# Homework 7 - Sensor Arcade: SPIKE!

A 1-vs-1 side-view volleyball game for the ESP32, played on a 16x2 LCD and built on native ESP-IDF. You move with your hand in front of an ultrasonic sensor, receive and spike the ball by twisting the MPU6050 board on the table, and block the CPU's spikes by covering a photoresistor.

## Game Design

### Concept

Volleyball, reduced to what fits on 16x2 characters. I play volleyball, and it is a sport where position, timing and the choice of shot all matter, which suits motion sensors well. Each sensor copies a real movement: you walk under the ball, you play the ball with a quick turn, and you raise your hands at the net. It is a sports game in the spirit of the arcade classics, but the court, the sprites and the rules are my own.

### Gameplay

- The court is drawn from the side. You are on the left, the CPU is on the right, and the net is in the middle (column 7, bottom row).
- The ball moves **pixel by pixel** in a high arc. It has a shadow on the floor, so you can see where it is going to land.
- Each side has **two touches**:
  1. **Set**: the first touch sends the ball up, close to your own net.
  2. **Attack**: on the way down you either **spike** it (fast and hard to dig) or **lob** it (safe but slow).
- If the ball touches the floor on your side, or you hit it into the net, the CPU scores.
- When the CPU jumps to spike, you can jump at the net and **block**.
- Every point counts (rally scoring). A set ends at **7 points** with a 2-point lead, and the match is **best of 3 sets**. The winner of a point serves next.

**Progression:**
- The ball speeds up the longer a rally lasts.
- The CPU adapts: after you win a set it gets faster and spikes more often, and after you lose one it slows down. The starting level is chosen on the title screen (EASY / NORMAL / HARD).
- The longest rally and your wins/matches are saved in **NVS**, so they survive a reset.

### Controls

| Input | Action in game |
|---|---|
| **HC-SR04** (hand distance 4-20 cm) | moves the player across the 7 columns of your court |
| **MPU6050** quick twist to the left | receive: serve, set (first touch), lob (second touch) |
| **MPU6050** quick twist to the right | hit: **spike**, when the set ball is high and you are under it |
| **Photoresistor** covered | **block**: you jump at the net. It only works against a spike, and if you mistime it you are out of position |
| Joystick left/right | choose the difficulty on the title screen |
| Joystick button | start / serve / restart; hold 1.5 s to go back to the title screen |

All three sensors are needed to win points. With position alone you never get under the ball. The gestures decide the shot. The block is the only answer to a well-placed CPU spike.

### Feedback

- **Animations:** the player and the CPU have 5 poses: idle (2 frames that alternate), bump, spike (drawn on the top row while in the air), arms up (block and celebration), and sitting down (lost point). Other animations: a spinning ball on the title screen, the ball's shadow, a flashing "SET POINT!" / "MATCH POINT!", and "CPU levels up!" between sets.
- **Messages:** `KILL SPIKE!`, `BLOCK!`, `ACE!`, `INTO THE NET`, `SPIKED!`, `DROPPED IT`, `CPU NET!`...
- **Sounds:** each event has its own sound:
  - swish: a gesture was detected
  - bump: a short blip
  - set: a rising two-note
  - spike: a falling sweep
  - block: a double ping
  - net: a low buzz
  - point won: a whistle trill
  - point lost: two falling notes
  - set and match jingles, a new record fanfare, and countdown beeps

### Screen layout

```
        col 0123456 7 89012345
      +------------------+
row 0 |   o              |   o  = ball (moves per pixel, drawn into custom chars)
row 1 |  P    _#_      C |   P  = you   # = net   C = CPU   _ = ball shadow
      +------------------+
         your court | CPU court
```

During a spike the attacker is drawn on row 0 (in the air). During a block you appear at column 6, row 0, arms up. Between points the score is shown full screen:

```
+----------------+
|YOU  3 : 2  CPU |
|Set 1 You serve |
+----------------+
```

## How to play

The MPU6050 board stays flat on the table. A gesture is a short, quick turn of the board, like a steering wheel, and then back.

1. Title screen: pick the difficulty with the joystick, then twist left or press the joystick button.
2. Countdown: keep your hands off the photoresistor for the first second. The ambient light is calibrated then.
3. Serving: the ball floats above the server. Twist left to serve.
4. Receiving: move under the ball (hand closer = left, further = right) and twist left when it comes low. That is the **set**: the ball goes up near your net.
5. Move to column 5-6. While the ball is **high**, twist right to **spike**. When it comes **low**, twist left to send a safe lob.
6. When you see the CPU jump (it moves to the top row), cover the photoresistor to **block**.

## Hardware

| Component | ESP32 pin | Notes |
|---|---|---|
| LCD RS | GPIO23 | 4-bit mode, RW to GND |
| LCD E | GPIO22 | |
| LCD D4 / D5 / D6 / D7 | GPIO21 / GPIO19 / GPIO18 / GPIO17 | |
| LCD VDD, A (backlight) | 5V | backlight through 220 ohm, V0 on a 10k potentiometer |
| MPU6050 SDA / SCL | GPIO25 / GPIO26 | I2C at 400 kHz, powered from 3V3 |
| HC-SR04 TRIG | GPIO14 | powered from 5V (VIN) |
| HC-SR04 ECHO | GPIO27 | **through a 1k / 2k divider** (5V -> 3.3V) |
| Photoresistor | GPIO34 (ADC1_CH6) | 3V3 - LDR - GPIO34 - 10k - GND |
| Joystick VRx | GPIO35 (ADC1_CH7) | joystick powered from **3V3** |
| Joystick SW | GPIO32 | internal pull-up |
| Passive buzzer | GPIO13 | LEDC PWM, 100 ohm in series |

**Electrical safety:**
- The HC-SR04 ECHO pin outputs 5V, so it goes through a voltage divider: 1k from ECHO to GPIO27, and 2k from GPIO27 to GND.
- The joystick gets 3V3, so its analog output never goes above what the ADC accepts.
- Only the LCD and the HC-SR04 run on 5V.

**Layout:**
- The **MPU6050 (GY-521 board) lies flat on the table** and is turned left or right for the gestures. Holding it in the hand moved all the wires on the breadboards and caused contact noise, so the gestures were moved to a rotation around the vertical (Z) axis.
- The **HC-SR04** sits at the left edge of the board, facing right, so moving your hand left and right moves the player in the same direction.
- The photoresistor sits next to the LCD, where your free hand can cover it quickly.

### Wiring diagram

![Wiring diagram](schematic.svg)

## Implementation

### Architecture (native ESP-IDF, FreeRTOS)

| Task | Core | Period | Job |
|---|---|---|---|
| `sensors` | 0 | 10 ms | MPU6050 gyro (gestures), HC-SR04 ping every 60 ms, LDR + joystick every 20 ms |
| `sound` | 0 | event driven | plays the melodies on the buzzer |
| `game` | 1 | 20 ms | input events -> state machine -> physics -> rendering |

All the code is in `src/main.cpp`, split into sections in this order:

| Section | Content |
|---|---|
| Configuration | all pins (`namespace pins`) and tuning constants (`namespace tuning`) |
| Glyphs | custom characters |
| LCD | HD44780 4-bit driver with a frame buffer, a CGRAM cache and a periodic resync |
| NVS storage | records saved in NVS |
| Sound | LEDC tone generator and melody player |
| Sensors | sensor drivers, noise filtering, gesture and cover detection, event queue |
| Game | state machine, ball physics, shot planner, CPU opponent, rendering |
| `app_main` | starts the modules and the tasks |

The tasks share data in only two ways:
- A **FreeRTOS queue** carries discrete events (`FlickUp`, `SwingDown`, `Cover`, `Button`, `LongPress`, `JoyLeft/Right`).
- A **snapshot** protected by a spinlock carries continuous values (hand distance, light level).

### Non-blocking details

- **HC-SR04:** a GPIO interrupt on both edges of ECHO timestamps the pulse with `esp_timer_get_time()`. The task only sends the 10 us trigger and reads the result 60 ms later, so it never waits for the echo. A hand counts only after 3 valid echoes in a row, because a single echo is often a reflection. The distance then goes through a median of 3 and an exponential filter. When no hand is detected, the player stays where it is.
- **MPU6050:** only the gyroscope is read (6 bytes, ±1000 deg/s, 44 Hz low-pass filter), on the Z axis. A gesture needs more than 80 deg/s for 2 samples in a row (10 ms apart), so a one-sample spike is ignored. The first strong peak gives the direction, and a 400 ms cooldown ignores the turn back. Saturated values (a corrupted I2C read) are dropped. Once a second the code checks that the MPU6050 was not reset by a loose supply wire (after a reset it sleeps and reads only zeros) and configures it again if needed. In the game, a gesture stays valid for 200 ms, so a slightly early turn still counts.
- **Photoresistor:** the ambient level is calibrated at the start of each match and then slowly follows changes in the room. "Covered" means below 55% of the ambient level for 3 reads in a row, and the release happens above 70% (hysteresis).
- **Joystick:** a left or right direction must be read 4 times in a row (80 ms) before it counts, so a glitch on a loose wire does not change the menu.
- **Sound:** `soundPlay()` overwrites a queue of length 1. The sound task uses `xQueueReceive(timeout = note length)` as its note timer, so a new effect interrupts the old one immediately and the game never waits for a sound.
- **LCD:** drawing only changes a frame buffer. `lcdFlush()` sends only the cells that changed, and `lcdDefineChar()` rewrites a CGRAM slot only when its pattern changed. A typical frame costs well under 2 ms. Every 2 seconds the driver sends the 4-bit initialization sequence again and redraws every cell and custom character. If a noise pulse on E makes the LCD lose track of the nibble order, the screen recovers in at most 2 seconds instead of staying garbled.

### Graphics: a pixel ball on a character LCD

The 16x2 screen is treated as an 80x16 pixel field. Every frame, the ball (a 3x3 "+" shape) and its floor shadow are drawn pixel by pixel into the custom characters of the cells they touch. Each of those characters is combined with whatever already sits in its cell (player, net, CPU), which needs at most 5 cells per frame.

CGRAM use:

| Slots | Content |
|---|---|
| 0, 1 | player and CPU sprites (pose and animation frame) |
| 2 | net |
| 3-7 | ball and shadow, regenerated each frame (dynamic CGRAM) |

### Physics and shot planner

- **Lobs and sets** use real ballistic arcs with a chosen apex.
- **Spikes** are flat and fast, with a strong drop, so they stay above the net and then dive.
- Before each shot, the planner runs the same integration step the game uses and checks the path against the net:
  - A lob that would hit the net is aimed shorter, which gives a steeper arc.
  - If no spike target can clear the net from your position, the spike becomes a tip (lob) instead.
- A ball touching the net, or landing, ends the rally. The point goes to the right side, with a message that explains what happened.

### CPU opponent

- The CPU predicts where the ball will come down (it solves the flight equation) and walks there one column at a time, at a speed set by its skill level.
- It has a reaction delay after each of your hits.
- After setting the ball, it decides between a spike (it aims away from you) and a lob. Sometimes it makes an error and hits the ball into the net.
- Before a spike, it jumps about 0.3 s early. This is the visual cue for your block.
- A single `skill` value between 0 and 1 controls everything: movement speed, reaction time, spike chance, error chance, ball speed and the length of your block window. Adaptive difficulty changes `skill` after every set.

### State machine

```mermaid
stateDiagram-v2
    [*] --> Title
    Title --> Countdown: twist left / button
    Countdown --> Serve
    Serve --> Rally: serve
    Rally --> PointPause: ball lands / net
    PointPause --> ScoreShow
    ScoreShow --> Serve: set continues
    ScoreShow --> SetOver: set won
    SetOver --> ScoreShow: next set
    SetOver --> MatchOver: 2 sets won
    MatchOver --> Title: twist left / button
    Rally --> Title: long press
```

### Logging

The `GAME` log reports the state changes and every hit, block, point and set. The `SENS` log reports gestures, the cover detection, and one line per second with the raw sensor values and the largest gyro rate on each axis during that second. The format looks like this:

```
I (5230) SENS: hand=14.2cm light=2380/2410 joyX=1870 gyro peak X=4 Y=6 Z=3 dps
I (5641) SENS: Gesture TWIST LEFT = receive (142 deg/s)
I (5642) GAME: Player SET at x=12 y=11
I (6390) SENS: Gesture TWIST RIGHT = hit (-131 deg/s)
I (6391) GAME: Player SPIKE at x=27 y=5
I (6900) GAME: Rally over: YOU (KILL SPIKE!), 3 crossings
I (7260) GAME: Score: YOU 1 - 0 CPU (set 1)
```

## Bonus features

- **Third sensor:** all three lab sensors (HC-SR04, MPU6050, photoresistor) drive the gameplay.
- **High score in NVS:** the longest rally, matches won and matches played survive a reset.
- **Adaptive difficulty:** the CPU skill changes after every set, plus 3 starting levels and a ball that speeds up during long rallies.
- **Advanced graphics:** pixel-level ball movement with a shadow, dynamic CGRAM compositing, and 5 sprite poses for each side.
- **More complex gameplay:** set / spike / lob / block, a CPU that predicts the ball, net faults, aces, set point and match point.
- **Advanced sounds:** 17 different effects and jingles, and each one interrupts the previous one.

## Build & upload

ESP-IDF refuses project paths that contain spaces, and the submission folder is called `Homework 7`. To build, copy the folder to a path without spaces (for example `C:\PIO\homework7`) and run:

```
pio run -t upload
pio device monitor
```

Every pin and threshold (gesture axis and sign, hand range, light ratios, points per set) is at the top of `src/main.cpp`, in `namespace pins` and `namespace tuning`.

## Photos and video

The LCD is mounted upside down on its breadboard so that it fits next to the ESP32, so the text in the photos reads rotated.

### Assembled circuit

![Circuit - LCD and ESP32](images/circuit/lcd-and-esp32.jpeg)

| | |
|---|---|
| ![Circuit - HC-SR04, buzzer and photoresistor](images/circuit/ultrasonic-buzzer-photoresistor.jpeg) | ![Circuit - MPU6050 (GY-521) and joystick](images/circuit/mpu6050-joystick.jpeg) |

### Gameplay

| Title screen: "Twist to start" | Title screen: best rally | Title screen: wins |
|---|---|---|
| ![Title - twist to start](images/gameplay/1-title-twist-to-start.jpeg) | ![Title - best rally](images/gameplay/2-title-best-rally.jpeg) | ![Title - wins](images/gameplay/3-title-wins.jpeg) |

| Point message: "CPU ACE" | Score screen |
|---|---|
| ![Point message - CPU ACE](images/gameplay/4-cpu-ace.jpeg) | ![Score screen](images/gameplay/5-score.jpeg) |

### Video demonstration

[Demo video](images/demo.mp4)
