/*
 * NFC Low Power Card Detection with Interrupts
 *
 * Uses wake-up mode to detect NFC cards with minimal power consumption.
 * The reader periodically checks for cards and raises an interrupt when detected.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>

#include "utils.h"
#include "rfal_rf.h"
#include "rfal_nfc.h"
#include "platform.h"

LOG_MODULE_REGISTER(nrf_inter, LOG_LEVEL_INF);

/* LED GPIO definitions (from device tree) */
#define LED_TF_NODE   DT_NODELABEL(led_tf)
#define LED_TB_NODE   DT_NODELABEL(led_tb)
#define LED_TA_NODE   DT_NODELABEL(led_ta)
#define LED_TV_NODE   DT_NODELABEL(led_tv)
#define LED_AP2P_NODE DT_NODELABEL(led_ap2p)
#define LED_TX_NODE   DT_NODELABEL(led_tx)

/* NFC IRQ GPIO definition */
#define NFC_NODE DT_NODELABEL(nfc0)
static const struct gpio_dt_spec nfc_irq = GPIO_DT_SPEC_GET(NFC_NODE, irq_gpios);

/* LED GPIO specs */
static const struct gpio_dt_spec led_tf = GPIO_DT_SPEC_GET(LED_TF_NODE, gpios);
static const struct gpio_dt_spec led_tb = GPIO_DT_SPEC_GET(LED_TB_NODE, gpios);
static const struct gpio_dt_spec led_ta = GPIO_DT_SPEC_GET(LED_TA_NODE, gpios);
static const struct gpio_dt_spec led_tv = GPIO_DT_SPEC_GET(LED_TV_NODE, gpios);
static const struct gpio_dt_spec led_ap2p = GPIO_DT_SPEC_GET(LED_AP2P_NODE, gpios);
static const struct gpio_dt_spec led_tx = GPIO_DT_SPEC_GET(LED_TX_NODE, gpios);

/* Semaphore for interrupt signaling */
static K_SEM_DEFINE(nfc_irq_sem, 0, 1);

/* NFC device pointer */
static rfalNfcDevice *nfc_device;

/* GPIO interrupt callback data */
static struct gpio_callback nfc_irq_cb_data;

/* Wake-up mode configuration */
static rfalWakeUpConfig wakeup_config;

/* Discovery parameters for card reading */
static rfalNfcDiscoverParam disc_params;

/* Initialize all LEDs */
static bool leds_init(void)
{
	const struct gpio_dt_spec *leds[] = {
		&led_tf, &led_tb, &led_ta, &led_tv, &led_ap2p, &led_tx
	};

	for (size_t i = 0; i < ARRAY_SIZE(leds); i++) {
		if (!gpio_is_ready_dt(leds[i])) {
			LOG_ERR("LED GPIO %zu not ready", i);
			return false;
		}

		int ret = gpio_pin_configure_dt(leds[i], GPIO_OUTPUT_INACTIVE);
		if (ret < 0) {
			LOG_ERR("Failed to configure LED %zu: %d", i, ret);
			return false;
		}
	}

	LOG_INF("LEDs initialized");
	return true;
}

/* Blink TX LED briefly */
static void led_tx_blink(void)
{
	gpio_pin_set_dt(&led_tx, 1);
	k_msleep(50);
	gpio_pin_set_dt(&led_tx, 0);
}

/* Blink tag type LED */
static void led_tag_blink(rfalNfcaListenDeviceType type)
{
	const struct gpio_dt_spec *led = NULL;

	switch (type) {
	case RFAL_NFCA_T1T:
		led = &led_ta;  /* Type 1 is NFC-A */
		break;
	case RFAL_NFCA_T2T:
		led = &led_ta;  /* Type 2 is NFC-A */
		break;
	case RFAL_NFCA_T4T:
		led = &led_ta;  /* Type 4 (ISO-DEP) is NFC-A */
		break;
	case RFAL_NFCA_T4T_NFCDEP:
	case RFAL_NFCA_NFCDEP:
		led = &led_ap2p;  /* P2P */
		break;
	default:
		led = &led_ta;  /* Default to Type A */
		break;
	}

	if (led) {
		printk("Blink\n"); 
		/* Blink for 200ms */
		gpio_pin_set_dt(led, 1);
		k_msleep(200);
		gpio_pin_set_dt(led, 0);
	} else { printk("No led to blink\n"); }
}

/* Helper function to convert byte array to hex string */
static void print_hex(const char *label, const uint8_t *data, size_t len)
{
	printk("%s", label);
	for (size_t i = 0; i < len; i++) {
		printk("%02X", data[i]);
	}
	printk("\n");
}

/* Initialize RFAL and wake-up mode configuration */
static bool nfc_init(void)
{
	ReturnCode err;

	/* Initialize RFAL */
	err = rfalNfcInitialize();
	if (err != ERR_NONE) {
		LOG_ERR("RFAL initialization failed: %d", err);
		return false;
	}

	/* Configure wake-up mode (avoid NULL to work around driver bug) */
	ST_MEMSET(&wakeup_config, 0, sizeof(wakeup_config));

	wakeup_config.period           = RFAL_WUM_PERIOD_300MS;
	wakeup_config.irqTout          = false;
	wakeup_config.swTagDetect      = false;
	wakeup_config.indAmp.enabled   = true;   /* Enable inductive amplitude detection */
	wakeup_config.indPha.enabled   = false;  /* Disable phase detection */
	wakeup_config.cap.enabled      = false;  /* Disable capacitive (not supported on 3916B) */
	wakeup_config.indAmp.delta     = 2U;
	wakeup_config.indAmp.fracDelta = 0U;
	wakeup_config.indAmp.reference = RFAL_WUM_REFERENCE_AUTO;
	wakeup_config.indAmp.autoAvg   = false;

	/* Get default discovery parameters for when card is detected */
	rfalNfcDefaultDiscParams(&disc_params);
	disc_params.techs2Find = RFAL_NFC_POLL_TECH_A;
	disc_params.totalDuration = 1000U;
	disc_params.devLimit = 1U;

	/* Force disable LISTEN modes */
	disc_params.techs2Find &= ~(RFAL_NFC_LISTEN_TECH_A |
	                             RFAL_NFC_LISTEN_TECH_B |
	                             RFAL_NFC_LISTEN_TECH_F |
	                             RFAL_NFC_LISTEN_TECH_AP2P);

	LOG_INF("NFC Reader initialized");
	LOG_INF("Wake-up mode configured: period=300ms");

	return true;
}

/* Start low power card detection */
static bool nfc_start_wakeup(void)
{
	ReturnCode err;

	/* Start wake-up mode with our configuration */
	err = rfalWakeUpModeStart(&wakeup_config);
	if (err != ERR_NONE) {
		LOG_ERR("Failed to start wake-up mode: %d", err);
		return false;
	}

	LOG_INF("Wake-up mode started - waiting for cards...");
	return true;
}

/* GPIO interrupt callback from NFC reader IRQ pin */
static void nfc_gpio_irq_callback(const struct device *dev,
                                   struct gpio_callback *cb,
                                   uint32_t pins)
{
	/* Signal the main thread that an interrupt occurred */
	k_sem_give(&nfc_irq_sem);
}

/* Initialize GPIO interrupt from NFC reader */
static bool nfc_irq_init(void)
{
	int ret;

	/* Check if GPIO is ready */
	if (!gpio_is_ready_dt(&nfc_irq)) {
		LOG_ERR("NFC IRQ GPIO not ready");
		return false;
	}

	/* Configure GPIO as input with interrupt on rising edge */
	ret = gpio_pin_configure_dt(&nfc_irq, GPIO_INPUT);
	if (ret < 0) {
		LOG_ERR("Failed to configure NFC IRQ pin: %d", ret);
		return false;
	}

	/* Configure interrupt on rising edge */
	ret = gpio_pin_interrupt_configure_dt(&nfc_irq, GPIO_INT_EDGE_RISING);
	if (ret < 0) {
		LOG_ERR("Failed to configure NFC IRQ interrupt: %d", ret);
		return false;
	}

	/* Initialize GPIO callback */
	gpio_init_callback(&nfc_irq_cb_data, nfc_gpio_irq_callback, BIT(nfc_irq.pin));

	/* Add the callback */
	ret = gpio_add_callback(nfc_irq.port, &nfc_irq_cb_data);
	if (ret < 0) {
		LOG_ERR("Failed to add NFC IRQ callback: %d", ret);
		return false;
	}

	LOG_INF("NFC IRQ initialized on pin %d", nfc_irq.pin);
	return true;
}

/* Process detected card */
static void nfc_process_card(void)
{
	ReturnCode err;

	LOG_INF("Card detected by wake-up mode!");

	/* Stop wake-up mode */
	rfalWakeUpModeStop();

	/* Small delay for stabilization */
	k_msleep(50);

	/* Start normal discovery to read the card */
	err = rfalNfcDiscover(&disc_params);
	if (err != ERR_NONE) {
		LOG_ERR("Failed to start discovery: %d", err);
		return;
	}

	/* Run discovery state machine */
	uint32_t timeout = k_uptime_get_32() + 2000;  /* 2 second timeout */
	while (k_uptime_get_32() < timeout) {
		rfalNfcWorker();

		rfalNfcState state = rfalNfcGetState();

		/* Check if device was activated */
		if (rfalNfcIsDevActivated(state)) {
			rfalNfcGetActiveDevice(&nfc_device);

			if (nfc_device->type == RFAL_NFC_LISTEN_TYPE_NFCA) {
				printk("\n");
				LOG_INF("=== NFC-A Tag Detected ===");

				/* Blink TX LED to show RF transmission */
				led_tx_blink();

				switch (nfc_device->dev.nfca.type) {
				case RFAL_NFCA_T4T:
					LOG_INF("Type: ISO-DEP (Type 4 Tag)");
					print_hex("UID:  ", nfc_device->nfcid, nfc_device->nfcidLen);
					led_tag_blink(RFAL_NFCA_T4T);
					break;
				case RFAL_NFCA_T1T:
					LOG_INF("Type: Topaz (Type 1 Tag)");
					print_hex("UID:  ", nfc_device->nfcid, nfc_device->nfcidLen);
					led_tag_blink(RFAL_NFCA_T1T);
					break;
				case RFAL_NFCA_T2T:
					LOG_INF("Type: MIFARE Ultralight (Type 2 Tag)");
					print_hex("UID:  ", nfc_device->nfcid, nfc_device->nfcidLen);
					led_tag_blink(RFAL_NFCA_T2T);
					break;
				case RFAL_NFCA_T4T_NFCDEP:
				case RFAL_NFCA_NFCDEP:
					LOG_INF("Type: NFC-DEP (P2P)");
					print_hex("NFCID: ", nfc_device->nfcid, nfc_device->nfcidLen);
					led_tag_blink(RFAL_NFCA_NFCDEP);
					break;
				default:
					LOG_INF("Type: Unknown NFC-A");
					print_hex("UID:  ", nfc_device->nfcid, nfc_device->nfcidLen);
					led_tag_blink(RFAL_NFCA_T4T);
					break;
				}
				printk("\n");
			}

			/* Deactivate and break */
			rfalNfcDeactivate(RFAL_NFC_DEACTIVATE_IDLE);
			break;
		}

		k_msleep(10);
	}

	/* Deactivate if still active */
	rfalNfcDeactivate(RFAL_NFC_DEACTIVATE_IDLE);
	k_msleep(100);
}

/* Main application */
int main(void)
{
	LOG_INF("NFC Low Power Card Detection");
	LOG_INF("Hardware: nRF52840-DK + X-NUCLEO-NFC08A1");

	/* Initialize LEDs */
	if (!leds_init()) {
		LOG_ERR("LED initialization failed!");
		return -1;
	}

	/* Initialize GPIO interrupt */
	if (!nfc_irq_init()) {
		LOG_ERR("IRQ initialization failed!");
		return -1;
	}

	/* Initialize NFC reader */
	if (!nfc_init()) {
		LOG_ERR("Initialization failed!");
		return -1;
	}

	/* Start low power wake-up mode */
	if (!nfc_start_wakeup()) {
		LOG_ERR("Failed to start wake-up mode!");
		return -1;
	}

	LOG_INF("Entering interrupt-driven low power mode...");
	LOG_INF("MCU will enter System OFF between card detections");

	/* Main loop - wait for interrupts from NFC reader */
	while (1) {
		/* Wait for interrupt from NFC reader (MCU enters System OFF here) */
		k_sem_take(&nfc_irq_sem, K_FOREVER);

		/* Interrupt received - process RFAL state machine */
		rfalWorker();

		/* Check if wake-up mode detected a card */
		if (rfalWakeUpModeHasWoke()) {
			/* Card detected! */
			LOG_INF("Card detected by wake-up mode!");
			nfc_process_card();

			/* Restart wake-up mode */
			k_msleep(500);  /* Brief pause */
			nfc_start_wakeup();
		}
	}

	return 0;
}
