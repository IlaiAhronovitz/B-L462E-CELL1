# Motion-Triggered Cellular Alarm — Full Project Plan

**Board:** STMicroelectronics B-L462E-CELL1
**Date:** 2026-03-28
**Status:** Planning

---

## Table of Contents

1. [Project Overview](#1-project-overview)
2. [Hardware Characterization](#2-hardware-characterization)
3. [Software Architecture](#3-software-architecture)
4. [Debug Tools & Setup](#4-debug-tools--setup)
5. [Implementation & Test Plan](#5-implementation--test-plan)
6. [Failure Diagnosis Guide](#6-failure-diagnosis-guide)
7. [File Structure](#7-file-structure)
8. [External Setup](#8-external-setup)
9. [Risk Register](#9-risk-register)

---

## 1. Project Overview

A battery-powered tamper/motion alarm that:
1. Sleeps at ultra-low power (~5 µA total system)
2. Wakes instantly when the LSM303AGR detects motion above threshold
3. Sends a push notification over LTE-M to any phone — no WiFi, no hub
4. Returns to sleep

**Use cases:** protect a laptop bag, detect if a package is moved, door/gate monitor, tamper-detect a field device.

---

## 2. Hardware Characterization

### 2.1 Components Used

| Component | IC | Role |
|---|---|---|
| MCU | STM32L462REY6TR | Application logic, Stop 2 sleep |
| Cellular modem | Sony ALT1250 (inside Murata LBAD0ZZ1SE) | LTE-M data bearer, HTTP POST |
| Physical SIM | External nano-SIM slot | Primary connectivity |
| eSIM | ST4SIM-200M | Fallback connectivity (Truphone/1GLOBAL) |
| Accelerometer | LSM303AGR (accel block) | Motion detection, interrupt wake source |
| LED | LD1 (green, PC6) | Visual alarm feedback |
| Button | B1 (user, PC13) | Manual test trigger |

Not used: magnetometer, HTS221, LPS22HH, OLED, audio codec.

### 2.2 Key Hardware Connections

| Signal | STM32L462 Pin | Details |
|---|---|---|
| LSM303AGR INT_ACC (INT1) | **PC2** | EXTI line 2, motion interrupt → wakeup source |
| LSM303AGR INT_MAG | PC3 | Not used in this project |
| I2C1 SCL | PB6 | Accelerometer bus (shared with LBAD0ZZ1SE) |
| I2C1 SDA | PB7 | Accelerometer bus (shared with LBAD0ZZ1SE) |
| LD1 green LED | **PC6** | Active high |
| LD2 red LED | PB15 | Active high |
| LD3 blue LED | PB14 | Active high |
| B2 user button | **PC13** | Active low (LOW when pressed) |
| B1 | hardware NRST | Reset button — not a GPIO |

> **Verified from UM2743 user manual CN12 pin table. INT_ACC = PC2 (EXTI2), LD1 = PC6, B2 = PC13.**

### 2.3 LSM303AGR Interrupt Register Configuration

| Register | Addr | Value | Meaning |
|---|---|---|---|
| `CTRL_REG1_A` | 0x20 | 0x57 | ODR = 100 Hz, X/Y/Z enabled |
| `CTRL_REG2_A` | 0x21 | 0x01 | High-pass filter on for INT1 |
| `CTRL_REG3_A` | 0x22 | 0x40 | Route INT1_CFG to INT1 pin |
| `CTRL_REG4_A` | 0x23 | 0x00 | ±2g full scale |
| `INT1_CFG_A`  | 0x30 | 0x2A | OR logic, X/Y/Z high threshold |
| `INT1_THS_A`  | 0x32 | 0x10 | 16 × 16 mg = ~256 mg threshold |
| `INT1_DURATION_A` | 0x33 | 0x05 | 5 × 10 ms = 50 ms debounce |

Threshold tuning: 0x10 = ~256 mg (default), 0x20 = ~512 mg (less sensitive), 0x08 = ~128 mg (hair-trigger).

### 2.4 SIM Fallback Logic

```
Boot
 └─ Try physical SIM (AT+CSUS=0)
     ├─ Registration OK  →  proceed
     └─ Fail / not inserted (30s timeout)
         └─ Switch to eSIM (AT+CSUS=1), APN: iot.truphone.com
             ├─ Registration OK  →  proceed
             └─ Fail  →  retry loop / error LED blink
```

### 2.5 Power Budget

| State | STM32L462 | Modem | Accel | Total |
|---|---|---|---|---|
| Sleep (armed) | ~2 µA (Stop 2) | ~1.4 µA (PSM) | ~2 µA (100 Hz) | **~5 µA** |
| Active (sending alert) | ~10 mA | ~30–150 mA TX | ~0.5 mA | **~200 mA peak** |
| Cool-down | ~2 µA | ~1.4 µA | ~0.5 µA (1 Hz) | **~4 µA** |

Theoretical battery life at 5 µA average on 2000 mAh: ~5 years. Realistic with daily alarms: 1–3 years.

---

## 3. Software Architecture

### 3.1 Stack Layers

```
┌─────────────────────────────────────────┐
│           Application Layer             │
│  alarm_app.c   — state machine          │
│  motion.c      — LSM303AGR + ISR        │
│  notify.c      — HTTP POST to ntfy.sh   │
│  sim_manager.c — physical/eSIM fallback │
├─────────────────────────────────────────┤
│         X-CUBE-CELLULAR v7.1.0          │
│  cellular_control_api.h                 │
│  com_sockets.h  (BSD socket API)        │
├─────────────────────────────────────────┤
│       Azure RTOS (ThreadX)              │
│       (bundled with X-CUBE-CELLULAR)    │
├─────────────────────────────────────────┤
│    STM32 HAL + BSP (CubeMX generated)   │
│    lsm303agr-pid driver                 │
└─────────────────────────────────────────┘
```

### 3.2 Alarm State Machine

```
           ┌──────────┐
    boot   │          │
  ─────────►   INIT   │  init modem, init LSM303AGR, SIM selection, wait for IP
           │          │
           └────┬─────┘
                │ IP obtained
                ▼
           ┌──────────┐
           │  ARMED   │  Stop 2, modem PSM, accel 100 Hz, waiting for EXTI2
           │ (SLEEP)  │
           └────┬─────┘
                │ EXTI2 fires (motion)
                ▼
           ┌──────────┐
           │ ALARMING │  LED on, wake modem, HTTP POST to ntfy.sh, LED off
           └────┬─────┘
                │ POST sent (or timeout after 15s)
                ▼
           ┌──────────┐
           │ COOLDOWN │  30s wait, clear INT1_SRC_A, re-arm interrupt
           └────┬─────┘
                │ elapsed
                └──────────────────► back to ARMED
```

### 3.3 Notification: ntfy.sh over Plain HTTP

Telegram requires TLS — not available in X-CUBE-CELLULAR's open-source socket layer. ntfy.sh works over plain HTTP port 80.

HTTP POST format:
```
POST /b-l462e-alarm-<your-random-topic> HTTP/1.1
Host: ntfy.sh
Title: Motion Alarm
Priority: 5
Tags: rotating_light
Content-Type: text/plain
Content-Length: 30
Connection: close

Motion detected! Check device.
```

Use a random UUID as your topic name for privacy.

---

## 4. Debug Tools & Setup

### 4.1 Required Tools

| Tool | Purpose | Setup |
|---|---|---|
| **STM32CubeIDE** | Build, flash, debug | Free download from ST |
| **Serial terminal** | Read debug logs from board | Built into CubeIDE, or use PuTTY / Tera Term |
| **ST-LINK/V2-1** | On-board — no extra hardware needed | USB cable to board |
| **Multimeter** (DC µA range) | Measure sleep current | Series with battery/power supply |
| **ntfy app** on phone | Receive push notifications | Android/iOS — free |

### 4.2 Serial Debug Setup

- **Port:** whichever COM port appears when you plug in the board via USB
- **Baud rate:** 115200, 8N1, no flow control
- **What you'll see:** X-CUBE-CELLULAR prints modem AT exchanges + app log messages

Add this macro to every source file for consistent logging:
```c
#include <stdio.h>
#define LOG(fmt, ...) printf("[%s] " fmt "\r\n", __func__, ##__VA_ARGS__)
```

### 4.3 Debugger (SWD)

The ST-LINK on the board connects via SWD. In STM32CubeIDE:
- Debug → Debug Configurations → STM32 Cortex-M C/C++ Application
- Use breakpoints freely during Phases 1–4
- **In Phase 5 (Stop 2):** debugger connection is lost during sleep — this is normal. Use serial log to confirm wakeup behavior instead of breakpoints.

### 4.4 Current Measurement (Phase 5+)

To measure Stop 2 sleep current:
1. Remove the JP1 jumper on the board (isolates the STM32 VDD rail)
2. Insert multimeter in series set to µA DC
3. Expected reading: 2–5 µA in Stop 2
4. If reading is mA-range: something is keeping the MCU awake (SysTick, I2C, peripheral clock)

---

## 5. Implementation & Test Plan

Each phase has: **Goal → Implementation steps → Debug checkpoints → Pass criteria → What to do if it fails**.

---

### Phase 0 — Hardware Verification (before any code)

**Goal:** confirm the board is functional and you know exactly which pins are which.

**Steps:**
1. Open `hardware/mb1508-l462re-c03_schematic.pdf`
2. Search for "INT1_A" or "LSM303" — note the STM32 pin it connects to (expected: PC2)
3. Search for "INT2_A" — note pin (expected: PC3)
4. Search for "LD1" or "LED" — note GPIO (expected: PC6)
5. Search for "B1" or "user button" — note GPIO (expected: PC13)
6. Note the I2C bus for the accelerometer (expected: I2C1, PB6/PB7)
7. Record any differences from the expected values above

**Debug checkpoint:** fill in this table from the schematic before writing code:

| Signal | Expected | Confirmed |
|---|---|---|
| LSM303AGR INT_ACC (INT1) | PC2 | _____ |
| I2C1 SCL | PB6 | _____ |
| I2C1 SDA | PB7 | _____ |
| LD1 LED | PC6 | _____ |
| B1 Button | PC13 | _____ |

**Pass criteria:** table filled in, any discrepancies noted.
**If pins differ:** update Section 2.2 of this document and all code accordingly.

---

### Phase 1 — Toolchain & Build Baseline

**Goal:** project builds and flashes, board boots, serial output visible.

**Steps:**
1. Install STM32CubeIDE
2. Extract `firmware/stm32cubeexpansion-cellular-v7-1-0.zip`
3. In STM32CubeIDE: File → Import → Existing Projects → navigate to extracted folder → select `B-L462E-CELL1` demo project
4. Build (Ctrl+B) — must compile with 0 errors
5. Flash (Run → Debug, then Resume) — green LED should blink
6. Open serial terminal at 115200 baud

**Debug checkpoints:**
```
Expected serial output on boot:
  [CELLULAR] Init...
  [CELLULAR] Modem power on
  [MODEM] AT
  [MODEM] OK
```
If you see garbage characters → wrong baud rate.
If nothing at all → check USB cable and COM port selection.

**Pass criteria:** build succeeds, board boots, serial output visible with no garbage.

**If build fails:**
- Missing files: re-extract the zip, re-import
- Compiler not found: install the GCC ARM toolchain via CubeIDE's Help → Install toolchain

---

### Phase 2 — I2C + Accelerometer Basic Read

**Goal:** read WHO_AM_I register from LSM303AGR over I2C. This confirms I2C wiring is correct before touching interrupts.

**Why this phase exists:** I2C issues (wrong address, wrong pins, missing pull-ups) will silently break Phase 4 if not caught first.

**Steps:**
1. Add `lsm303agr-pid` driver to project (copy `lsm303agr_reg.c` and `lsm303agr_reg.h` from `firmware/drivers/lsm303agr-pid/` into `Core/Src/` and `Core/Inc/`)
2. Write I2C context wrappers:
```c
static int32_t platform_write(void *handle, uint8_t reg, const uint8_t *data, uint16_t len) {
    return HAL_I2C_Mem_Write((I2C_HandleTypeDef*)handle,
                              LSM303AGR_I2C_ADD_XL, reg,
                              I2C_MEMADD_SIZE_8BIT,
                              (uint8_t*)data, len, 100);
}
static int32_t platform_read(void *handle, uint8_t reg, uint8_t *data, uint16_t len) {
    return HAL_I2C_Mem_Read((I2C_HandleTypeDef*)handle,
                             LSM303AGR_I2C_ADD_XL, reg,
                             I2C_MEMADD_SIZE_8BIT,
                             data, len, 100);
}
```
3. Call `lsm303agr_xl_device_id_get()` and print result:
```c
uint8_t who_am_i;
lsm303agr_xl_device_id_get(&dev_ctx, &who_am_i);
LOG("LSM303AGR WHO_AM_I: 0x%02X (expected 0x33)", who_am_i);
```

**Debug checkpoints:**
- `WHO_AM_I = 0x33` → I2C working correctly
- `WHO_AM_I = 0x00` or `0xFF` → I2C not reaching sensor
- HAL_I2C timeout → wrong I2C address or wrong I2C peripheral

**Pass criteria:** serial prints `LSM303AGR WHO_AM_I: 0x33`

**If WHO_AM_I is wrong:**
- Check `LSM303AGR_I2C_ADD_XL` — it's `0x32` (SA0=0) or `0x33` (SA0=1) shifted left by 1 for HAL. Verify SA0 in schematic.
- Check CubeMX I2C1 is initialized with correct pins (PB6/PB7)
- Check I2C speed — start at 100 kHz standard mode

---

### Phase 3 — LTE-M Connectivity

**Goal:** board registers on LTE-M network and obtains IP address.

**Steps:**
1. Insert your physical SIM into the nano-SIM slot
2. Find your SIM's APN from your carrier
3. Open `cellular_config.h` (or `plf_cellular_config.h`), set:
```c
#define PLF_CELLULAR_APN          "your.carrier.apn"
#define PLF_CELLULAR_APN_USERNAME ""
#define PLF_CELLULAR_APN_PASSWORD ""
```
4. Flash and open serial terminal
5. Wait up to 2 minutes for registration

**Debug checkpoints — read serial output:**

| Serial message | Meaning |
|---|---|
| `+CEREG: 0,1` | Registered on home network ✓ |
| `+CEREG: 0,5` | Registered, roaming ✓ |
| `+CEREG: 0,2` | Searching — wait longer or check SIM/APN |
| `+CEREG: 0,3` | Registration denied — wrong APN or SIM not provisioned for LTE-M |
| `IP address: x.x.x.x` | Full data bearer active ✓ |
| `CME ERROR: 10` | SIM not detected — check insertion |

**eSIM fallback test (optional at this stage):**
- Remove physical SIM
- Modify `cellular_config.h` APN to `iot.truphone.com`
- Confirm eSIM also registers (requires prior ICCID registration on 1GLOBAL portal)

**Pass criteria:** serial shows `IP address: x.x.x.x`

**If stuck at `+CEREG: 0,2` for >2 minutes:**
- Confirm LTE-M coverage in your area for your carrier
- Try `AT+URAT=7` (force Cat-M1 only) or `AT+URAT=8` (NB-IoT only) via AT console
- Check antenna is connected

---

### Phase 4 — HTTP POST Notification

**Goal:** board sends a push notification to your phone over LTE-M.

**Pre-requisite:** install ntfy app on phone, subscribe to your topic (e.g. `b-l462e-alarm-test123`).

**Steps:**
1. Create `notify.c` / `notify.h`:
```c
// notify.h
void notify_send(const char *message);
```
```c
// notify.c
#include "com_sockets.h"
#include <stdio.h>
#include <string.h>

#define NTFY_HOST   "ntfy.sh"
#define NTFY_TOPIC  "b-l462e-alarm-test123"    // ← your topic
#define NTFY_PORT   80

void notify_send(const char *message) {
    int32_t sock;
    com_sockaddr_in_t addr = {0};
    char tx_buf[512];
    int32_t msg_len = (int32_t)strlen(message);

    LOG("notify: connecting to %s", NTFY_HOST);

    sock = com_socket(COM_AF_INET, COM_SOCK_STREAM, COM_IPPROTO_TCP);
    if (sock < 0) { LOG("notify: socket create failed (%ld)", sock); return; }

    if (com_gethostbyname((com_char_t *)NTFY_HOST, (com_sockaddr_t *)&addr) != COM_SOCKETS_TRUE) {
        LOG("notify: DNS failed"); com_closesocket(sock); return;
    }
    addr.sin_port = COM_HTONS(NTFY_PORT);

    if (com_connect(sock, (com_sockaddr_t *)&addr, sizeof(addr)) != COM_SOCKETS_TRUE) {
        LOG("notify: connect failed"); com_closesocket(sock); return;
    }

    snprintf(tx_buf, sizeof(tx_buf),
        "POST /%s HTTP/1.1\r\nHost: %s\r\n"
        "Title: Motion Alarm\r\nPriority: 5\r\nTags: rotating_light\r\n"
        "Content-Type: text/plain\r\nContent-Length: %ld\r\nConnection: close\r\n\r\n%s",
        NTFY_TOPIC, NTFY_HOST, msg_len, message);

    int32_t sent = com_send(sock, (com_char_t *)tx_buf, (int32_t)strlen(tx_buf), 0);
    LOG("notify: sent %ld bytes", sent);

    // Read HTTP response status line
    char rx_buf[128] = {0};
    com_recv(sock, (com_char_t *)rx_buf, sizeof(rx_buf) - 1, 0);
    LOG("notify: response: %s", rx_buf);

    com_closesocket(sock);
}
```
2. Call `notify_send("Test from B-L462E-CELL1")` from main after IP is obtained
3. Check phone for notification

**Debug checkpoints:**

| Log message | Meaning |
|---|---|
| `notify: sent 250 bytes` + `HTTP/1.1 200 OK` | Success ✓ |
| `notify: socket create failed` | Cellular not ready — check Phase 3 first |
| `notify: DNS failed` | DNS resolution issue — modem may not have DNS configured |
| `notify: connect failed` | ntfy.sh unreachable — check if `ntfy.sh` serves plain HTTP on port 80 |
| `HTTP/1.1 429` | Rate limited — use a different topic name |

**Pass criteria:** phone receives push notification within 10 seconds of boot.

**If DNS fails:**
- Try using ntfy.sh's IP address directly (look it up from a browser) to confirm socket works
- Check if X-CUBE-CELLULAR requires explicit DNS server setup in its config

---

### Phase 5 — Motion Interrupt

**Goal:** shaking the board triggers a serial log message via EXTI2.

**Steps:**
1. Create `motion.c` / `motion.h`
2. Initialize LSM303AGR with registers from Section 2.3
3. Configure PC2 as EXTI rising-edge input (see code in implementation detail)
4. In `HAL_GPIO_EXTI_Callback`, set a `volatile bool motion_flag = true`
5. In main loop, check flag and log

**Debug checkpoints:**
```
Expected behavior when you shake the board:
  [motion] INT1 fired — motion detected
  [motion] INT1_SRC_A = 0x6A   ← bits show which axes triggered

Expected when board is still:
  (silence — no spurious triggers)
```

**Spurious trigger test:** place board on table, let it sit for 60 seconds. Should see zero triggers.
**Sensitivity test:** tap board once firmly. Should trigger exactly once.

**Pass criteria:** interrupt fires on motion, silent at rest, INT1_SRC_A clears correctly on each read.

**If interrupt never fires:**
- Read `CTRL_REG3_A` back via I2C and print it — confirm 0x40 was written
- Read `INT1_CFG_A` back — confirm 0x2A
- Scope or logic analyzer on PC2 to see if the pin toggles
- Try lowering threshold: `INT1_THS_A = 0x04` (~64 mg) to confirm the logic works

**If spurious triggers at rest:**
- Increase threshold: `INT1_THS_A = 0x20` (~512 mg)
- Increase duration: `INT1_DURATION_A = 0x0A` (100 ms)
- Confirm high-pass filter is active: `CTRL_REG2_A = 0x01`

---

### Phase 6 — Stop 2 Sleep + EXTI Wakeup

**Goal:** MCU enters Stop 2 (~2 µA), wakes on motion interrupt, resumes execution.

**Steps:**
1. Implement `enter_stop2()` with the sequence below
2. Call it after motion_init() with a 5-second delay (so you can see "Entering sleep" on serial first)
3. After wakeup, print "Woke up!" and the EXTI source

**Sleep/wake sequence:**
```c
void enter_stop2(void) {
    LOG("entering Stop 2...");
    HAL_Delay(10);                                  // flush UART TX buffer

    hi2c1.Instance->CR1 &= ~I2C_CR1_PE;            // disable I2C (errata)
    HAL_SuspendTick();                              // stop SysTick wakeups
    __HAL_GPIO_EXTI_CLEAR_IT(GPIO_PIN_2);          // clear pending EXTI
    __HAL_PWR_CLEAR_FLAG(PWR_FLAG_WU);
    __HAL_RCC_WAKEUPSTOP_CLK_CONFIG(RCC_STOP_WAKEUPCLOCK_HSI);

    HAL_PWREx_EnterSTOP2Mode(PWR_STOPENTRY_WFI);    // ← sleeps here

    // === wakeup point ===
    SystemClock_Config();                           // restore PLL first
    HAL_ResumeTick();
    hi2c1.Instance->CR1 |= I2C_CR1_PE;             // re-enable I2C
    LOG("woke up from Stop 2");
}
```

**Debug checkpoints:**

| Test | Expected result |
|---|---|
| Serial before sleep | `entering Stop 2...` |
| Multimeter reading during sleep | 2–5 µA |
| Shake board | MCU wakes, serial prints `woke up from Stop 2` |
| Shake again after re-entering sleep | Same wakeup again (not just once) |

**Pass criteria:** sleep current < 10 µA, wakes reliably on every shake, repeatable.

**Known issues to watch for:**

| Symptom | Cause | Fix |
|---|---|---|
| Wakes only first time | EXTI pending bit not cleared | Add `__HAL_GPIO_EXTI_CLEAR_IT(GPIO_PIN_2)` at end of callback |
| Never wakes | EXTI not configured before sleep | Check NVIC is enabled before entering Stop 2 |
| I2C hangs after wakeup | STM32L4 errata | Full `HAL_I2C_DeInit` + `MX_I2C1_Init` instead of PE bit toggle |
| Current stays at mA range | Peripheral clock not gated | Check all unused peripherals are disabled in CubeMX |
| UART output garbled after wakeup | Clock not restored | Ensure `SystemClock_Config()` is first call after wakeup |

---

### Phase 7 — End-to-End Integration

**Goal:** complete alarm loop: sleep → motion wake → send notification → cool-down → sleep again.

**Steps:**
1. Wire all modules together in `alarm_app.c`
2. Add alert counter (include "Alert #N" in notification body)
3. Add 30-second cool-down with LED blink to indicate armed status
4. Add modem PSM re-entry after each notification

**Integration test sequence:**
```
Test 1 — Basic E2E
  Action: shake board
  Expected: LED on, notification received on phone <15s, LED off, board sleeps again
  Verify: serial log shows full state machine transition

Test 2 — Repeat reliability
  Action: shake board 5 times (waiting 35s between each)
  Expected: 5 notifications received, each with incrementing "Alert #N"
  Verify: no missed alerts, no duplicate alerts

Test 3 — Cool-down spam prevention
  Action: shake board rapidly 10 times in 10 seconds
  Expected: exactly 1 notification sent (cool-down blocks the rest)
  Verify: serial log shows "in cool-down, ignoring event" for the 9 extra triggers

Test 4 — SIM fallback
  Action: remove physical SIM, reboot
  Expected: falls back to eSIM, still sends notification
  Verify: serial shows "switching to eSIM" message

Test 5 — Network loss recovery
  Action: put board in airplane mode (block signal with metal enclosure)
  Expected: notify_send() times out gracefully after 15s, board does not hang
  Verify: board returns to sleep after timeout, wakes again normally next motion event
```

**Pass criteria:** all 5 tests pass.

---

### Phase 8 — Power Optimization (post-MVP, optional)

**Goal:** minimize sleep current and active time.

**Steps:**
1. Switch accelerometer to 1 Hz ODR in sleep: `CTRL_REG1_A = 0x17` (saves ~1.5 µA)
2. Enable modem PSM: configure `AT+CPSMS=1` via X-CUBE-CELLULAR PSM API after each POST
3. Measure actual sleep current with multimeter (target: < 5 µA)
4. Measure active time from wakeup to LED-off (target: < 15 seconds)
5. Estimate real battery life based on actual measurements

**Pass criteria:** measured sleep current < 5 µA, notification delivered < 15s after motion.

---

## 6. Failure Diagnosis Guide

Quick-reference table for the most common problems:

| Symptom | Most likely cause | Where to look |
|---|---|---|
| Build fails, missing headers | X-CUBE-CELLULAR not imported correctly | Re-import project, check include paths |
| No serial output at all | Wrong COM port or baud rate | Device Manager → check port, set 115200 |
| `WHO_AM_I = 0x00` | I2C pins wrong or not initialized | Check CubeMX I2C1 pin config |
| `WHO_AM_I = 0xFF` | I2C address wrong (SA0 bit) | Check schematic: SA0 → `LSM303AGR_I2C_ADD_XL` |
| `+CEREG: 0,3` (denied) | Wrong APN or SIM not LTE-M capable | Check APN with carrier, try 2G fallback |
| `+CEREG: 0,2` forever | No coverage or wrong bands | Check carrier LTE-M coverage map |
| DNS fails | Modem has no DNS server assigned | Set static DNS in X-CUBE-CELLULAR config |
| HTTP connect fails | ntfy.sh blocks plain HTTP | Try IP address directly; ntfy.sh does support port 80 |
| EXTI fires once only | Pending bit not cleared | `__HAL_GPIO_EXTI_CLEAR_IT` in callback |
| EXTI never fires | NVIC not enabled | `HAL_NVIC_EnableIRQ(EXTI2_IRQn)` before sleep |
| I2C hangs after wakeup | STM32L4 I2C errata | Full DeInit + Init after Stop 2 |
| Sleep current > 1 mA | Peripheral clock running | Check CubeMX power settings, disable debug in release |
| Notification never arrives | ntfy topic mismatch | Confirm topic string matches app subscription exactly |

---

## 7. File Structure

```
B-L462E-CELL1/
├── MOTION_ALARM_PROJECT.md          ← this document
├── docs/
│   ├── board/                       ← board user manuals
│   ├── mcu/                         ← STM32L462 reference manual + datasheet
│   ├── sensors/                     ← LSM303AGR datasheet + app note
│   └── modem/                       ← Murata AT command manual
├── hardware/
│   ├── mb1508-l462re-c03_schematic.pdf   ← VERIFY PINS FROM HERE
│   └── (other hardware files)
├── firmware/
│   ├── stm32cubeexpansion-cellular-v7-1-0.zip
│   ├── stm32cubeexpansion-cellular-freertos-v7-1-0.zip
│   └── drivers/
│       └── lsm303agr-pid/           ← lsm303agr_reg.c + .h
└── alarm_project/                   ← STM32CubeIDE project (created in Phase 1)
    ├── Core/Src/
    │   ├── main.c
    │   ├── alarm_app.c              ← state machine (Phase 7)
    │   ├── motion.c                 ← LSM303AGR + ISR (Phase 5)
    │   ├── notify.c                 ← HTTP POST (Phase 4)
    │   ├── sim_manager.c            ← SIM fallback logic (Phase 3)
    │   └── stm32l4xx_it.c           ← EXTI2_IRQHandler
    ├── Core/Inc/
    │   ├── alarm_app.h
    │   ├── motion.h
    │   ├── notify.h
    │   └── sim_manager.h
    ├── Drivers/
    │   ├── STM32L4xx_HAL_Driver/
    │   ├── CMSIS/
    │   └── lsm303agr-pid/
    └── Middlewares/
        └── X-CUBE-CELLULAR/
```

---

## 8. External Setup (one-time, before Phase 3)

### 8.1 ntfy App

1. Install **ntfy** on your phone (Android/iOS — free, search "ntfy")
2. Tap `+` → subscribe to topic: `b-l462e-alarm-<random-string-you-choose>`
3. Test by opening `http://ntfy.sh/b-l462e-alarm-<your-topic>` in a browser and POSTing

### 8.2 SIM Activation

**Physical SIM:**
- Confirm with your carrier that the SIM supports LTE Cat-M1 (not all IoT SIMs do)
- Get the correct APN string

**eSIM (for fallback):**
1. Boot board, read ICCID: `AT+CCID` in serial terminal
2. Register at `iot.1global.com` with the ICCID
3. Wait up to 5 minutes for first registration
4. Note: 90-day / 50 MB free tier — may already be expired on older boards

---

## 9. Risk Register

| Risk | Likelihood | Mitigation |
|---|---|---|
| PC2 for INT_ACC verified from UM2743 — correct | None | Already confirmed |
| SIM does not support LTE-M | Medium | Check with carrier before starting Phase 3 |
| eSIM data expired | Medium | Purchase plan from 1GLOBAL portal |
| EXTI wakes only once | Medium | Use `PWR_STOPENTRY_WFE` fallback |
| I2C hangs after Stop 2 | Medium | Full HAL_I2C_DeInit + re-init |
| ntfy.sh rate limit (250/day) | Low | More than enough; self-host if needed |
| Modem PSM prevents timely notification | Medium | Wake modem explicitly before sending; add 5s timeout |
| Azure RTOS license | None | ThreadX is bundled, royalty-free for this use |
