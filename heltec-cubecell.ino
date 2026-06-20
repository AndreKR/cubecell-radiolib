#include "LoRa_APP.h"   // CubeCell board support: TimerEvent_t, lowPowerHandler()

// Avoid loading ExternalRadio.h because it contains code incompatible with GCC:
#define _RADIOLIB_EXTERNAL_RADIO_H
#include <RadioLib.h>

#include <EEPROM.h>

static const uint64_t DEV_EUI  = 0x1234567890abcdefULL;
static const uint64_t JOIN_EUI = 0x0000000000000000ULL;

#define APP_KEY_STR  "1234567890abcdef1234567890abcdef"
#define NWK_KEY_STR  "1234567890abcdef1234567890abcdef"

static uint8_t APP_KEY[16];
static uint8_t NWK_KEY[16];

static const LoRaWANBand_t *REGION = &EU868;

// Pin mapping inside the ASR6502:
// NSS = P4_3 (35), DIO1 = P4_6 (38), RST = P5_7 (47), BUSY = P4_7 (39)
// The RF switch is driven by the SX1262 via its DIO2 pin.
static SX1262 radio = new Module(P4_3, P4_6, P5_7, P4_7);
static LoRaWANNode node(&radio, REGION);

static void hexToBytes(const char *hex, uint8_t *out, size_t len) {
    for (size_t i = 0; i < len; i++) {
        char hi = hex[i * 2], lo = hex[i * 2 + 1];
        out[i] = ((hi >= 'a' ? hi-'a'+10 : hi >= 'A' ? hi-'A'+10 : hi-'0') << 4) |
                  (lo >= 'a' ? lo-'a'+10 : lo >= 'A' ? lo-'A'+10 : lo-'0');
    }
}

// EEPROM layout for OTAA nonces
static const int      EEPROM_SIZE   = 4 + RADIOLIB_LORAWAN_NONCES_BUF_SIZE;
static const int      ADDR_MAGIC    = 0; // uint32_t  (4 bytes)
static const int      ADDR_NONCES   = 4; // nonces buffer
static const uint32_t MAGIC_VALUE   = 0xCAFEBA11UL;

// Time between uplinks
static const uint32_t SLEEP_MS = 10000;

// Timer for deep sleep
// Used for both the long sleep periods between uplinks but also during the wait for RX1 because deep sleep is much
// more accurate than `delay()` and uses much less power.
static TimerEvent_t    sleepTimer;
static volatile bool   wokenBySleepTimer = false;
static void onSleepTimer(void) {
    wokenBySleepTimer = true;
}

// Deep sleep using the watch crystal
static void deepSleepMs(uint32_t ms) {
    wokenBySleepTimer = false;
    TimerSetValue(&sleepTimer, ms);
    TimerStart(&sleepTimer);
    while (!wokenBySleepTimer) lowPowerHandler();
    TimerStop(&sleepTimer);
}

// Use deep sleep for radio delay because it's much more accurate and uses much less power.
static void radioSleepDelay(RadioLibTime_t ms) {
    deepSleepMs(ms);
}

static void flashSaveNonces(void) {
    const uint8_t *pn = node.getBufferNonces();
    for (int i = 0; i < RADIOLIB_LORAWAN_NONCES_BUF_SIZE; i++)
        EEPROM.write(ADDR_NONCES + i, pn[i]);
    uint32_t magic = MAGIC_VALUE;
    EEPROM.put(ADDR_MAGIC, magic);
    EEPROM.commit();
}

static void flashRestoreNonces(void) {
    uint32_t m;
    EEPROM.get(ADDR_MAGIC, m);
    if (m != MAGIC_VALUE) return; // First ever boot, no saved nonces yet

    uint8_t nonces[RADIOLIB_LORAWAN_NONCES_BUF_SIZE];
    for (int i = 0; i < RADIOLIB_LORAWAN_NONCES_BUF_SIZE; i++)
        nonces[i] = EEPROM.read(ADDR_NONCES + i);
    node.setBufferNonces(nonces);
}

// Whether OTAA was successful since the last cold boot
static bool joinedThisBoot = false;

static bool ensureJoined(void) {
    if (joinedThisBoot) return true;

    int16_t s = node.beginOTAA(JOIN_EUI, DEV_EUI, NWK_KEY, APP_KEY);
    if (s != RADIOLIB_ERR_NONE) {
        Serial.printf("LoRaWAN init failed: %d\r\n", s);
        return false;
    }
    flashRestoreNonces();

    Serial.println("OTAA join...");
    s = node.activateOTAA();
    if (s == RADIOLIB_ERR_NONE || s == RADIOLIB_LORAWAN_NEW_SESSION) {
        Serial.println("Joined");
        flashSaveNonces();
        joinedThisBoot = true;
        return true;
    }
    Serial.printf("Join failed: %d\r\n", s);
    return false;
}

static bool sendUplink(void) {
    // FPort 1, 2 bytes: battery voltage in mV, big-endian.
    // Decode: voltage_mv = (payload[0] << 8) | payload[1]
    uint16_t vbat = getBatteryVoltage();
    uint8_t payload[2] = {
        static_cast<uint8_t>((vbat >> 8) & 0xFF),
        static_cast<uint8_t>( vbat       & 0xFF)
    };

    LoRaWANEvent_t evUp = {};
    int16_t s = node.sendReceive(payload, sizeof(payload), 1, false, &evUp, nullptr);

    // sendReceive() returns:
    //   0 - uplink sent, no downlink received
    //   1 - uplink sent, downlink received in RX1
    //   2 - uplink sent, downlink received in RX2
    //  <0 - error
    if (s >= RADIOLIB_ERR_NONE) {
        Serial.printf("TX ok  vbat=%u mV  FCntUp=%lu%s\r\n",
                      vbat, static_cast<unsigned long>(evUp.fCnt),
                      s > 0 ? "  (downlink received)" : "");
        return true;
    }
    Serial.printf("TX error: %d\r\n", s);
    return false;
}


// The board has an LED on pin P0_6
static void blink(uint8_t times, uint16_t on_ms, uint16_t off_ms) {
    for (uint8_t i = 0; i < times; i++) {
        digitalWrite(LED, HIGH);
        delay(on_ms);
        digitalWrite(LED, LOW);
        if (i + 1 < times) delay(off_ms);
    }
}

static const uint32_t DRIFT_WARN_MS = 5;

// If millis() and the watch crystal RTC ever diverge, this would print a warning
static void checkClock(uint32_t ms0, uint32_t rtc0) {
    uint32_t dms  = millis() - ms0;
    uint32_t drtc = (uint32_t)TimerGetCurrentTime() - rtc0;
    if (drtc == 0) return;

    long diff  = (long)dms - (long)drtc;
    long adiff = diff < 0 ? -diff : diff;
    if (adiff < (long)DRIFT_WARN_MS) return;   // within quantisation — clocks agree

    long dppm = (long)((long long)diff * 1000000LL / (long long)drtc);
    Serial.printf("WARNING: millis() vs RTC diverged: millis=%lu RTC=%lu ms (%+ld ppm) — "
                  "RX windows may drift; raise scanGuard.\r\n",
                  (unsigned long)dms, (unsigned long)drtc, dppm);
}

// This prints a warning when delay() is inaccurate
static void checkDelayClock(void) {
    uint32_t rtc0 = (uint32_t)TimerGetCurrentTime();
    delay(1000);
    uint32_t drtc = (uint32_t)TimerGetCurrentTime() - rtc0;
    long dppm = (long)((long long)((long)drtc - 1000) * 1000000LL / 1000LL);
    Serial.printf("delay(1000) = %lu ms by the RTC (%+ld ppm)\r\n", (unsigned long)drtc, dppm);
}

static void doWork(void) {

    // For checkClock()
    uint32_t ms0  = millis();
    uint32_t rtc0 = (uint32_t)TimerGetCurrentTime();

    bool ok = false;

    // (Re)init the SX1262 after radio sleep
    int16_t s = radio.begin();
    if (s != RADIOLIB_ERR_NONE) {
        Serial.printf("radio.begin() failed: %d\r\n", s);
        radio.sleep();
        return;
    }

    // OTAA and uplink
    if (ensureJoined())
        ok = sendUplink();

    // Verify millis() still tracks the RTC after radio activity
    checkClock(ms0, rtc0);

    // Put SX1262 into its own low-power sleep
    radio.sleep();

    // Visual status
    if (ok)
        blink(2, 40, 120);
}

void setup(void) {
    Serial.begin(115200);
    EEPROM.begin(EEPROM_SIZE);
    TimerInit(&sleepTimer, onSleepTimer);

    pinMode(LED, OUTPUT);
    digitalWrite(LED, LOW);
    blink(1, 40, 0); // single flash

    Serial.println(joinedThisBoot ? "=== Wake from deep sleep ===" : "=== Cold boot ===");

    checkDelayClock();

    hexToBytes(APP_KEY_STR, APP_KEY, 16);
    hexToBytes(NWK_KEY_STR, NWK_KEY, 16);

    // Extend RX window a bit, from the default 10 ms.
    node.scanGuard = 30;

    // Register our sleep function
    node.setSleepFunction(radioSleepDelay);

    doWork();
}

void loop(void) {
    deepSleepMs(SLEEP_MS);
    doWork();
}
