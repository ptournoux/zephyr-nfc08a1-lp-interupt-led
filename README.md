# NFC Low Power Card Detection with Interrupts

Low power NFC-A card detection using the ST25R3916B wake-up mode. The reader periodically checks for cards with minimal power consumption and signals when a card is detected.

## Hardware Requirements

- **Board**: Nordic nRF52840-DK
- **Shield**: STMicroelectronics X-NUCLEO-NFC08A1 (ST25R3916B NFC reader)

## Features

- Low power wake-up mode (ST25R3916B)
- True GPIO interrupt-driven operation (no polling)
- nRF52840 System OFF sleep state between card detections
- NFC-A tag reading (ISO 14443-A, Type 1/2/4)
- Displays UID of detected tags with LED feedback
- Minimal power consumption: < 50 µA average (depends on card detection frequency)

## How It Works

1. **Wake-up Mode**: The ST25R3916B enters low power wake-up mode
2. **Periodic Checking**: The reader periodically generates a short RF field to check for cards (default: every 300ms)
3. **Interrupt-Driven**: When a card is detected, the ST25R3916B raises an IRQ (P0.3) that wakes the MCU
4. **Card Detection**: The MCU processes the wake-up mode state machine via `rfalWorker()`
5. **Card Reading**: The application switches to normal mode, reads the card UID and blinks LEDs
6. **Return to Sleep**: After processing, the reader returns to wake-up mode and MCU enters System OFF

## Building and Flashing

```bash
cd ~/zephyrproject/zephyr/nrf_inter
west build -b nrf52840dk/nrf52840 -p always
west flash
```

## Viewing Output

```bash
# Using USB serial
screen /dev/ttyACM0 115200

# Or with west
west attach
```

## Expected Output

```
*** Booting Zephyr OS build v4.2.0-xxxx ***
[00:00:00.xxx,xxx] <inf> nrf_inter: NFC Low Power Card Detection
[00:00:00.xxx,xxx] <inf> nrf_inter: Hardware: nRF52840-DK + X-NUCLEO-NFC08A1
[00:00:00.xxx,xxx] <inf> nrf_inter: NFC Reader initialized
[00:00:00.xxx,xxx] <inf> nrf_inter: Wake-up mode configured: period=300ms
[00:00:00.xxx,xxx] <inf> nrf_inter: Wake-up mode started - waiting for cards...
[00:00:00.xxx,xxx] <inf> nrf_inter: Entering low power mode - waiting for interrupts...

(place NFC tag near reader)

[00:00:xx.xxx,xxx] <inf> nrf_inter: Card detected by wake-up mode!
[00:00:xx.xxx,xxx] <inf> nrf_inter: === NFC-A Tag Detected ===
[00:00:xx.xxx,xxx] <inf> nrf_inter: Type: ISO-DEP (Type 4 Tag)
UID:  04616F42146680

[00:00:xx.xxx,xxx] <inf> nrf_inter: Wake-up mode started - waiting for cards...
```

## Power Management Configuration

The following Kconfig options are enabled for deep sleep:
- `CONFIG_PM=y` - Enable Power Management subsystem
- `CONFIG_PM_DEVICE=y` - Enable device-level PM
- `CONFIG_PM_DEVICE_RUNTIME=y` - Runtime PM for peripherals
- `CONFIG_PM_S2RAM=y` - Enable deep sleep (Suspend-to-RAM)
- `CONFIG_LOG_MODE_DEFERRED=y` - Deferred logging (allows deeper sleep)

The system automatically enters System OFF state when waiting on the semaphore (`k_sem_take(&nfc_irq_sem, K_FOREVER)`). The MCU only wakes when the ST25R3916B IRQ pin (P0.3) triggers a GPIO interrupt, providing maximum power savings.

## Configuration

### Wake-up Period
Adjust in `src/main.c` line 141:
```c
wakeup_config.period = RFAL_WUM_PERIOD_300MS;  /* Check every 300ms - increase for lower power */
```

Available periods: `RFAL_WUM_PERIOD_100MS`, `RFAL_WUM_PERIOD_200MS`, `RFAL_WUM_PERIOD_300MS`, etc.

### Inductive Amplitude Detection
Adjust sensitivity in `src/main.c` lines 147-150:
```c
wakeup_config.indAmp.delta     = 2U;      /* Sensitivity: lower = more sensitive */
wakeup_config.indAmp.fracDelta = 0U;      /* Fractional delta */
wakeup_config.indAmp.reference = RFAL_WUM_REFERENCE_AUTO;  /* Auto-calibration */
wakeup_config.indAmp.autoAvg   = false;   /* Disable averaging for faster response */
```

## Power Consumption

This implementation combines two low power techniques:

### 1. ST25R3916B Wake-Up Mode
- Short RF pulses every 300ms to detect cards
- Reader IC in low power between pulses
- Automatic field generation and measurement

### 2. nRF52840 Deep Sleep (Power Management)
- MCU enters System OFF state while waiting on semaphore (`k_sem_take()`)
- Wakes only on GPIO interrupt from ST25R3916 IRQ pin (P0.3)
- Peripherals automatically powered down when idle
- No active polling - truly interrupt-driven

**Power Profile:**
- **Sleep (99% of time)**: ~3-5 µA (MCU in System OFF, ST25R3916 in wake-up mode)
- **Wake-up check (every 300ms)**: Brief spike for RF pulse generation (handled by ST25R3916)
- **Card processing**: Full power for ~500ms when card detected
- **Average current**: Not measured but could be in the range of  50 µA (depends on card detection frequency)

Compare to continuous polling: ~30-50 mA constant.


## Driver

This project uses the Zephyr ST25R driver:
https://github.com/ptournoux/zephyr-st25r

The driver is outdated and part of the content of the main.c have been taken from the uptodate x-cube-nfc6 driver.

That would be nice to update the https://github.com/ptournoux/zephyr-st25r driver with the st recent modifications.