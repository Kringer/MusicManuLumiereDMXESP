#include <WiFi.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <esp_wifi_ap_get_sta_list.h>
#include <WebServer.h>
#include <WiFiUdp.h>
#include <driver/uart.h>
#include <atomic>

#include <SPI.h>
#include <Preferences.h>
#include <cJSON.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#if !defined(ARDUINO_LILYGO_T_DISPLAY)
#error "Selectionner LilyGo T-Display (ESP32 classique)"
#endif

// ======================================================
// CONFIGURATION
// ======================================================

const char* ssid = "Poultries-DMX";
#include "wifi_local.h"

const char* nodeName = "Poultries-TTGO";
const char* nodeLongName = "The Poultries - Wireless DMX Controller";
const char* firmwareVersion = "1.18.0";


const uint16_t ARTNET_PORT = 6454;
const uint16_t ARTNET_UNIVERSE = 0;

const uint16_t OP_ARTPOLL = 0x2000;
const uint16_t OP_ARTPOLLREPLY = 0x2100;
const uint16_t OP_ARTDMX = 0x5000;

const unsigned long DIAGNOSTIC_INTERVAL = 5000;

// ======================================================
// SERVEURS ET VARIABLES
// ======================================================

WebServer server(80);
WiFiUDP udp;

uint8_t packetBuffer[600];
uint8_t dmxData[512] = {0};

// Un seul univers. Les sources ArtDmx sont distinctes des stations Wi-Fi.
constexpr uint32_t SOURCE_TIMEOUT_MS = 15000;
struct Light;
struct Patch; // Type utilise par les prototypes generes par Arduino
struct DmxSource {
    IPAddress ip;
    uint32_t lastSeen;
    uint16_t length; // zero = emplacement libre
    uint8_t values[512];
};
DmxSource sources[8] = {};
DmxSource* prioritySource = nullptr;

unsigned long packetCount = 0;
unsigned long pollCount = 0;
unsigned long pollReplyCount = 0;
unsigned long lastPacketTime = 0;
unsigned long lastLedUpdate = 0;
unsigned long lastDiagnosticUpdate = 0;
constexpr unsigned long FLASH_DURATION_MS = 500;
constexpr unsigned long FLASH_STEP_MS = 50;
unsigned long flashStart = 0;
bool flashing = false;

int previousClients = 0;

bool ledState = false;
bool wifiStarted = false;
bool udpStarted = false;
bool serialReady = false;
float receiveRate = 0;

// TTGO T-Display : GPIO27 -> DI du MAX485, DE et /RE hauts, RO non connecte.
// UART1 reste independant du moniteur USB. Une seule sortie, univers 0.
constexpr uart_port_t DMX_UART = UART_NUM_1;
constexpr int DMX_TX_PIN = 27;
constexpr uint32_t DMX_PERIOD_MS = 25;
constexpr uint32_t DMX_BREAK_US = 120;
constexpr uint32_t DMX_MAB_US = 16;
static_assert(513 * 44 + DMX_BREAK_US + DMX_MAB_US < DMX_PERIOD_MS * 1000);
portMUX_TYPE dmxLock = portMUX_INITIALIZER_UNLOCKED;
std::atomic<uint32_t> txFrames{0}, txErrors{0};
float txRate = 0;
bool txStarted = false;

bool sendDmxFrame()
{
    uint8_t frame[513] = {}; // Code de depart nul puis canaux 1 a 512.
    portENTER_CRITICAL(&dmxLock);
    memcpy(frame + 1, dmxData, sizeof(dmxData));
    portEXIT_CRITICAL(&dmxLock);

    // Au repos TX est haut. L'inversion produit le BREAK, puis le MAB.
    if (uart_set_line_inverse(DMX_UART, UART_SIGNAL_TXD_INV) != ESP_OK)
        return false;
    delayMicroseconds(DMX_BREAK_US);
    if (uart_set_line_inverse(DMX_UART, UART_SIGNAL_INV_DISABLE) != ESP_OK)
        return false;
    delayMicroseconds(DMX_MAB_US);
    int written = uart_write_bytes(DMX_UART, frame, sizeof(frame));
    esp_err_t done = uart_wait_tx_done(DMX_UART, pdMS_TO_TICKS(40));
    return written == sizeof(frame) && done == ESP_OK;
}

void dmxTask(void*)
{
    TickType_t start = xTaskGetTickCount();
    for (;;) {
        // Ne pas couper une trame si l'envoi precedent a depasse le delai.
        if (uart_wait_tx_done(DMX_UART, pdMS_TO_TICKS(5)) == ESP_OK && sendDmxFrame())
            ++txFrames;
        else
            ++txErrors;
        if (xTaskDelayUntil(&start, pdMS_TO_TICKS(DMX_PERIOD_MS)) == pdFALSE)
            start = xTaskGetTickCount();
    }
}

bool startDmx()
{
    uart_config_t cfg = {};
    cfg.baud_rate = 250000;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_2;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;
    if (uart_driver_install(DMX_UART, 256, 1024, 0, nullptr, 0) != ESP_OK)
        return false;
    if (uart_param_config(DMX_UART, &cfg) != ESP_OK ||
        uart_set_pin(DMX_UART, DMX_TX_PIN, UART_PIN_NO_CHANGE,
                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK ||
        xTaskCreate(dmxTask, "dmxTx", 4096, nullptr, 3, nullptr) != pdPASS) {
        uart_driver_delete(DMX_UART);
        return false;
    }
    return true;
}

// UART0 via pont USB : ouverture du moniteur non detectable.
#define LOG_USB(call) do { if (serialReady) Serial.call; } while (0)

void updateTelemetry()
{
    static uint32_t lastSample = 0, lastCount = 0;
    uint32_t now = millis();
    uint32_t elapsed = now - lastSample;
    if (elapsed >= 1000) {
        static uint32_t previousTx = 0;
        uint32_t count = txFrames.load();
        txRate = uint32_t(count - previousTx) * 1000.0f / elapsed;
        previousTx = count;
        receiveRate = uint32_t(packetCount - lastCount) * 1000.0f / elapsed;
        lastCount = packetCount;
        lastSample = now;
    }
}


// ======================================================
// GESTION DE LA LED
// ======================================================

void setLed(bool enabled)
{
    ledState = enabled;



}

// Voyants externes actifs a HIGH, chacun avec sa propre resistance vers GND.
constexpr uint8_t PANEL_WIFI = 25, PANEL_DATA = 26, PANEL_ERROR = 33;

void beginPanel()
{
    pinMode(PANEL_ERROR, OUTPUT);
    digitalWrite(PANEL_ERROR, HIGH);
    pinMode(PANEL_WIFI, OUTPUT);
    pinMode(PANEL_DATA, OUTPUT);
    digitalWrite(PANEL_WIFI, LOW);
    digitalWrite(PANEL_DATA, LOW);
}

void updatePanel(uint32_t now, bool connected)
{
    // La rouge est deja allumee depuis setup. Tester les deux autres sans delay.
    static uint32_t first = now;
    static bool testing = true;
    static uint32_t previousErrors = 0, lastFault = 0;
    static bool recentFault = false;
    const uint32_t errors = txErrors.load();
    if (errors != previousErrors) {
        previousErrors = errors;
        recentFault = true;
        lastFault = now;
    }
    if (now - lastFault >= 3000) recentFault = false;

    const uint32_t elapsed = now - first;
    if (testing && elapsed < 500) {
        digitalWrite(PANEL_ERROR, LOW);
        digitalWrite(PANEL_WIFI, elapsed < 250);
        digitalWrite(PANEL_DATA, elapsed >= 250);
        return;
    }
    testing = false;
    const bool slow = (now / 500) % 2 == 0;
    const bool fast = (now / 100) % 2 == 0;
    const bool txFault = !txStarted || recentFault;
    const bool networkFault = !wifiStarted || !udpStarted;
    const bool active = packetCount && now - lastPacketTime < 1000;
    const bool pulse = ((now - flashStart) / FLASH_STEP_MS) % 2 != 0;
    digitalWrite(PANEL_WIFI, wifiStarted && (connected || slow));
    digitalWrite(PANEL_DATA, active && (!flashing || pulse));
    digitalWrite(PANEL_ERROR, txFault ? fast : (networkFault && slow));
}

void updateLed()
{
    unsigned long now = millis();

    bool clientConnected =
        WiFi.softAPgetStationNum() > 0;

    const unsigned long elapsed = now - flashStart;
    if (elapsed >= FLASH_DURATION_MS)
        flashing = false;

    updatePanel(now, clientConnected);
    unsigned long interval;

    if (!wifiStarted || !udpStarted)
    {
        interval = 50;
    }
    else if (flashing)
    {
        // Cinq impulsions en 500 ms, sans bloquer la reception.
        setLed((elapsed / FLASH_STEP_MS) % 2 != 0);
        lastLedUpdate = now;
        return;
    }
    else if (clientConnected)
    {
        setLed(true);
        lastLedUpdate = now;
        return;
    }
    else
    {
        interval = 1000;
    }

    if (now - lastLedUpdate >= interval)
    {
        setLed(!ledState);
        lastLedUpdate = now;
    }
}

// ======================================================
// SURVEILLANCE WIFI
// ======================================================

void checkWifiClients()
{
    int clients = WiFi.softAPgetStationNum();

    if (clients == previousClients)
        return;

    LOG_USB(println());

    if (clients > previousClients)
        LOG_USB(println("[WIFI] Nouveau client connecte"));
    else
        LOG_USB(println("[WIFI] Client deconnecte"));

    LOG_USB(print("[WIFI] Nombre de clients : "));
    LOG_USB(println(clients));

    previousClients = clients;
}

// ======================================================
// DIAGNOSTICS
// ======================================================

void printDiagnostics()
{
    unsigned long now = millis();

    if (now - lastDiagnosticUpdate < DIAGNOSTIC_INTERVAL)
        return;

    lastDiagnosticUpdate = now;

    LOG_USB(print("[STATUS] Uptime : "));
    LOG_USB(print(now / 1000));
    LOG_USB(print("s"));

    LOG_USB(print(" | WiFi : "));
    LOG_USB(print(wifiStarted ? "OK" : "ERROR"));

    LOG_USB(print(" | Clients : "));
    LOG_USB(print(WiFi.softAPgetStationNum()));

    LOG_USB(print(" | DMX packets : "));
    LOG_USB(print(packetCount));

    LOG_USB(print(" | Poll : "));
    LOG_USB(print(pollCount));

    LOG_USB(print(" | Reply : "));
    LOG_USB(print(pollReplyCount));

    LOG_USB(print(" | RAM : "));
    LOG_USB(print(ESP.getFreeHeap()));

    LOG_USB(print(" | ArtNet actif : "));

    bool active =
        packetCount > 0 &&
        (now - lastPacketTime < 1000);

    LOG_USB(println(active ? "OUI" : "NON"));
}

// ======================================================
// SERVEUR HTTP
// ======================================================

const char dashboard[] PROGMEM = R"WEB(
<!doctype html>
<html lang="fr"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Poultries DMX · Régie</title>
<style>
:root{color-scheme:dark;--line:#283b4b;--mint:#6af2cb;--dim:#aebfcc}
*{box-sizing:border-box}
body{margin:0;background:#080f17;color:#f1f6fc;font:15px system-ui,sans-serif;font-variant-numeric:tabular-nums}
main{width:min(1060px,95%);margin:auto;padding-bottom:26px}
header,.row,.stats,form,footer,.title,h1,.device{display:flex;align-items:center;gap:12px;justify-content:space-between}
header{padding:21px 0;border-bottom:1px solid var(--line)}
h1,h2,h3{margin:0;letter-spacing:-.04em}
h1{font-size:clamp(16px,3.3vw,32px);font-weight:850;gap:.32em}
h1 svg{height:1.12em;margin-right:.24em;padding-right:.54em;border-right:1px solid #536674}
h1 span,a{color:var(--mint)}
#link{color:#ffcb72;font-weight:650;font-size:clamp(11px,1.9vw,16px)}
#link.live{color:#80ef9b}
.stats{padding:17px 0;gap:0}
.stats div{padding:0 3%;flex:auto;border-left:1px solid var(--line);display:flex;flex-wrap:wrap;gap:3px 9px;align-items:baseline;color:var(--dim);font-size:14px}
.stats div:first-child{padding-left:0;border:0}
.stats div:last-child{padding-right:0}
b{color:#fff;font-size:1.15em}
.row,form,footer,.device{flex-wrap:wrap}
.notice{border:1px solid #715932;background:#261f15;color:#ffce78;border-radius:9px;padding:12px 15px;gap:5px 16px}
.notice.active{background:#0d2627;border-color:#23554e;color:#89efd4}
#source:empty,#warning:empty{display:none}
#source{font-size:13px;margin:6px 0 0}
.title{margin:24px 0 14px}
h2{font-size:clamp(24px,3.5vw,32px)}
section{margin-bottom:20px}
.device,form{padding:12px 16px;background:#132331;border:1px solid var(--line);border-radius:10px}
h3{font-size:clamp(15px,2.1vw,20px);padding-left:12px;border-left:3px solid var(--mint);letter-spacing:-.02em}
.device small{margin-left:auto;color:#d4e0ea}
button,input,select{background:#0b1520;border:1px solid #405566;color:inherit;border-radius:8px;padding:9px 13px;font:inherit}
button,summary{cursor:pointer}button:hover{border-color:var(--mint)}
.primary{background:var(--mint);color:#08241c;font-weight:750;border-color:transparent}
.remove{padding:4px 9px;color:var(--dim);font-size:13px;background:transparent}
.stage{position:relative;isolation:isolate;overflow:hidden;display:flex;justify-content:center;margin:10px 0;background:linear-gradient(#05080c,#0b1017 72%,#151c25 76%,#090f16 96%);border-radius:10px;border:1px solid #263442}
.rig{position:absolute;top:3%;width:100%;height:13%;z-index:-1}
.spot{position:relative;flex:0 0 16.66666%;text-align:center;height:clamp(182px,36vw,385px);font-size:clamp(10px,1.8vw,18px)}
.lamp{position:absolute;width:100%;height:23%;top:6%;left:0;z-index:2}
.light{position:absolute;inset:0;mix-blend-mode:screen;opacity:0}
.cone{position:absolute;top:24%;height:55%;left:-20%;width:140%;filter:blur(clamp(3px,.85vw,10px))}
.cone:before{content:"";display:block;width:100%;height:100%;clip-path:polygon(45% 0,55% 0,98% 100%,2% 100%);background:linear-gradient(90deg,transparent,currentColor 48%,currentColor 52%,transparent);mask-image:linear-gradient(black,#0005);-webkit-mask-image:linear-gradient(black,#0005)}
.pool{position:absolute;top:68%;height:18%;left:-15%;width:130%;background:radial-gradient(ellipse,currentColor 4%,transparent 69%)}
.pool:after{content:"";position:absolute;inset:29% 26%;background:radial-gradient(ellipse,#fff8,transparent 70%)}
.spot span{position:absolute;inset:auto 0 3%;line-height:1.3;color:#afbfcb}
.spot strong{display:block;color:white}
.single .spot{flex-basis:min(40%,170px);height:255px}
table{width:100%;table-layout:fixed;border-spacing:0;border:1px solid var(--line);border-radius:10px;overflow:hidden;text-align:center;font-size:clamp(11px,1.7vw,16px)}
th,td{padding:7px 0;border-right:1px solid var(--line);border-bottom:1px solid var(--line)}
tr:last-child>*{border-bottom:0}tr>*:last-child{border-right:0}
thead,tbody tr:nth-child(even){background:#101b27}thead th{font-weight:600;color:#d8e4ed}
tbody th:before,#led{content:"";display:inline-block;width:.68em;height:.68em;border-radius:50%;background:var(--dot);margin-right:.45em}
#led{background:#475769}#led.on{background:#ffad43;box-shadow:0 0 10px #fa9326}
form{justify-content:start;align-items:end}form[hidden]{display:none}
label{color:var(--dim);font-size:13px}label:first-child{flex:auto}
label>*{display:block;margin-top:5px;font-size:16px;width:100%}input{width:88px}
#warning{color:#ffbf78}small,footer,details{font-size:14px;color:var(--dim)}
details,.info,footer{padding:15px 0;border-top:1px solid var(--line)}
summary{font-weight:650;color:white}#raw{display:block;white-space:pre;overflow:auto;max-height:300px}
@media(max-width:680px){
.stats{display:grid;grid-template-columns:1fr 1fr;gap:12px 0}.stats div{padding:0 8px;flex-direction:column;font-size:13px}.stats div:nth-child(odd){border:0;padding:0}
.device{padding:10px;gap:8px}.device small{order:3;width:100%}small,footer{font-size:12px}
header,.title{gap:4px}header{padding:14px 0}.notice{font-size:13px;padding:9px}
.primary{padding:8px 11px}form{padding:10px}label:first-child{flex-basis:100%}
}

body{background:radial-gradient(ellipse at 70% 0,#141b30,transparent 55%),#080b13;--line:#35425c;--dim:#bac6db;--mint:#93bbff}
main{width:min(960px,95%)}
header{border:0;padding:20px 0 14px;justify-content:start}
header small{display:block;margin-top:3px}
.brand{width:clamp(34px,6vw,57px);border-radius:25%;background:linear-gradient(145deg,#283245,#08090e);border:1px solid #536280;padding:4px}
#link{margin-left:auto;background:#182330;padding:6px 10px;border:1px solid #36485a;border-radius:22px;text-align:center}
.stats{display:grid;grid-template-columns:repeat(4,1fr);gap:clamp(4px,1vw,12px);padding:0}
.stats article,footer,.panel,.system details,.info,.plan{background:linear-gradient(140deg,#1d2739,#0d1320);border:1px solid #404f69;border-radius:13px}
.stats article{padding:10px 2px;display:flex;align-items:center;justify-content:center;gap:8%;color:var(--dim);font-size:clamp(11px,1.7vw,16px)}
.stats b{display:block;font-size:clamp(14px,2.7vw,25px);line-height:1.2}
.stats svg,.plan svg{width:19%;max-width:38px;stroke:#9ebcf1;stroke-width:1.7;fill:none;stroke-linecap:round;stroke-linejoin:round}
.title{margin:16px 0 10px}h2{font-size:clamp(18px,2.6vw,24px)}
#fixtures{display:grid;grid-template-columns:minmax(0,1fr);align-items:start;gap:12px}
@media(min-width:720px){
 #fixtures{grid-template-columns:repeat(2,minmax(0,1fr))}
 #fixtures .panel:only-child{grid-column:1/-1}
 #fixtures .panel:not(:only-child) summary{font-size:clamp(16px,2vw,20px);padding:10px;gap:8px}
 #fixtures .panel:not(:only-child) .mini{width:15%}
 #fixtures .panel:not(:only-child) .spot{height:160px;font-size:12px}
 #fixtures .panel:not(:only-child) table{font-size:13px;border-spacing:2px 3px}
}
.panel{margin:0;padding:0;border:2px solid transparent;border-radius:19px;background:linear-gradient(145deg,#212942,#101727 70%) padding-box,linear-gradient(125deg,#d782ff,#7771ec 42%,#619efa) border-box}
.panel[open]{background:linear-gradient(155deg,#292644,#10182a 45%,#111825) padding-box,linear-gradient(125deg,#e17fff,#7a68ea 42%,#6399ff) border-box}
summary{list-style:none}summary::-webkit-details-marker{display:none}
summary:after{content:"";width:9px;height:9px;border:solid #e5ebff;border-width:0 2px 2px 0;transform:rotate(45deg);margin:0 6px 4px auto;flex:none}
details[open]>summary:after{transform:rotate(225deg);margin-bottom:-4px}
summary,.plan{display:flex;align-items:center;gap:12px}
.panel summary{padding:12px 14px;font-size:clamp(16px,2.6vw,23px);letter-spacing:-.02em}
.panel summary small{display:block;color:#cad3e7;margin-top:2px;font-weight:450;letter-spacing:0}
.mini{width:clamp(40px,8vw,72px);filter:drop-shadow(0 3px 4px #060813);color:#545f79}
.inside{margin:0 8px 8px;padding:0 8px 7px;background:#080e1a;border:1px solid #364769;border-radius:14px}
.stage{margin:0;border:0;background:radial-gradient(ellipse at center,#17192e,#080e1a)}
.spot,.single .spot{height:clamp(150px,22vw,203px);font-size:clamp(10px,1.6vw,15px)}
.spot span{bottom:4%;text-shadow:0 1px 5px #000}.lamp{height:31%;top:5%}
.cone{top:29%;height:43%}.pool{top:62%;height:14%}.light{filter:opacity(.78)}
table{font-size:clamp(12px,1.65vw,16px);border-spacing:4px 3px;background:#0d1220}
th,td{border:0;padding:2px 0}tbody th{width:9%}td{border-radius:6px;font-weight:600;background:var(--tint);box-shadow:inset 0 0 0 1px #ffffff12}
tbody tr:nth-child(n){background:none}
.inside .row{padding-top:6px;gap:4px}.inside .row small{font-size:12px}.remove{margin-left:auto}
.system{padding:14px;margin:17px 0;background:linear-gradient(135deg,#171f30,#0c111d);border:1px solid var(--line);border-radius:18px}
.system h2{margin-bottom:12px}.system h2:before{content:"ⓘ";color:#92aaff;margin-right:10px}
.system details,.plan,.info,footer{margin-top:10px;padding:12px}
.plan{flex-wrap:wrap}.plan svg{width:32px}.plan b{font-size:16px}
#preview{display:flex;flex-wrap:wrap;align-items:center;flex:1;min-width:100px}
.actions{justify-content:flex-start;margin:10px 0}
.info small{color:#e1e9fa}.network{display:flex;flex-wrap:wrap;gap:6px 20px;font-size:13px;color:var(--dim);margin:12px 0}
.network b{font-size:inherit}.notice{font-size:13px}footer a{color:#9df699}
@media(max-width:600px){
.stats article{display:block;text-align:center;font-size:11px;padding:9px 0}.stats svg{display:block;width:22px;height:22px;margin:0 auto 4px}
header small{font-size:11px}.brand{margin-right:4px}#link{padding:5px 7px}
.panel summary{padding:9px;gap:7px}.inside{margin:0 4px 4px;padding:0 3px 5px}
table{border-spacing:2px}.system{padding:8px}.info{gap:7px}.plan{gap:6px}
.inside .row{padding:5px 3px 0}.inside .row small{font-size:11px}
}
.tabs{display:flex;align-items:center;gap:8px;margin:12px 0}
[role=tablist]{flex:1;display:flex;background:#0b111f;border:1px solid #35425c;border-radius:12px;padding:3px}
[role=tab]{flex:1;background:none;border:1px solid transparent;color:#b5c3de;font-weight:650;padding:9px 3px}
[role=tab][aria-selected=true]{background:linear-gradient(115deg,#42376d,#233d68);border-color:#8789de;color:white}
[role=tabpanel][hidden],#toggle[hidden]{display:none}
#toggle{min-height:44px}
@media(max-width:420px){.tabs button{font-size:13px}.tabs{gap:4px}#toggle{padding:6px}}
.stats article:nth-child(2) svg{stroke:#c6a4ff}
.stats article:nth-child(3) svg{stroke:#60d4ff;stroke-width:3}
.stats article:nth-child(4) svg{stroke:#80e3cb}
@media(min-width:340px) and (max-width:719px){
 #fixtures{grid-template-columns:repeat(2,minmax(0,1fr));gap:8px}
 #fixtures .panel:not(.par),#fixtures .panel:only-child{grid-column:1/-1}
 .par summary{padding:9px 7px;gap:6px;font-size:15px}
 .par summary small{font-size:11px}
 .par .mini{width:36px}
 .par .inside{margin:0 4px 4px;padding:0 3px 4px}
 .par .spot{height:142px;font-size:11px}
 .par table{font-size:12px;border-spacing:2px}
 .par th:first-child{width:35%}
 .par .remove{padding:6px 10px}
}
@media(max-width:469px){
 .par .mini{display:none}
 .par summary{font-size:14px}
 .par summary small{font-size:10px}
 .par summary:after{width:7px;height:7px;margin-right:3px}
}
.ui-icon{width:1.2em;height:1.2em;margin-right:.42em;vertical-align:-.23em;fill:none;stroke:currentColor;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round}
#lightsTab .ui-icon{color:#d7afff}
#systemTab .ui-icon{color:#99d9ff}
#sync .ui-icon{color:#82ebce}
#clearAll .ui-icon,.remove .ui-icon{color:#ff9f9e}
@media(max-width:420px){
 [role=tab] .ui-icon{width:15px;height:15px;margin-right:3px}
 .actions{gap:6px}.actions button{font-size:13px;padding:9px 7px}
}
@media(max-width:359px){.tabs button{font-size:12px}}
.panel summary:after{margin-left:0}
.panel summary .remove{flex:none;width:34px;height:34px;padding:0;border-color:#805160;background:#361d2b}
.remove .ui-icon{margin:0;width:19px;height:19px}
.remove:hover,.remove:focus-visible{border-color:#ff9f9e}
.par .inside .row{display:none}
@media(min-width:340px) and (max-width:469px){
 .par summary{gap:4px;padding:7px 5px}
 .par summary .remove{width:28px;height:32px}
 .par summary small{line-height:1.3}
}
#historyTab .ui-icon{color:#86e6cf}
#history{margin-top:16px}
#history h3{margin-bottom:5px}
#coverage,#history article,#history small{font-size:13px;color:var(--dim)}
.period{display:flex;gap:4px}
.period button{padding:7px 10px}
.period [aria-pressed=true]{background:#244846;border-color:#76dfcc;color:#acffea}
.metrics{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:7px}
.metrics article{padding:12px 8px;border-radius:12px;border:1px solid var(--line);background:#131e30}
.metrics b{display:block;color:#a1e5fa;font-size:clamp(16px,3vw,23px);margin-top:5px}
#ranking,#palette{max-height:330px;overflow:auto}
.rank{display:grid;grid-template-columns:minmax(104px,30%) 1fr auto;align-items:center;gap:9px;margin:12px 0 3px;font-size:13px}
.rank i{background:#080e1a;border-radius:5px;overflow:hidden;height:9px}
.rank i:before{content:"";display:block;width:var(--pct);height:100%;border-radius:5px;background:var(--color)}
.rank b{font-size:13px}
@media(max-width:540px){
 [role=tab]{display:flex;flex-direction:column;align-items:center;gap:3px;font-size:13px}
 [role=tab] .ui-icon{margin:0;width:17px;height:17px}
 .tabs{gap:4px}
 #toggle{padding:7px 5px}
 .metrics article{font-size:12px;padding:9px 5px}
}
@media(max-width:380px){.tabs button{font-size:11px}[role=tab]{padding:6px 1px}}
</style></head>
<body>
<svg width="0" height="0" style="position:absolute" aria-hidden="true"><defs>
<linearGradient id="steel" x2="0" y2="1"><stop stop-color="#303843"/><stop offset=".3" stop-color="#939ca3"/><stop offset=".55" stop-color="#414652"/><stop offset="1" stop-color="#090b10"/></linearGradient>
<linearGradient id="shell"><stop stop-color="#05070b"/><stop offset=".22" stop-color="#3e464e"/><stop offset=".46" stop-color="#171b20"/><stop offset=".86" stop-color="#07080a"/><stop offset="1" stop-color="#454a50"/></linearGradient>
<pattern id="cross" width="100" height="30" patternUnits="userSpaceOnUse"><path d="M-2 2L50 28 102 2M-2 28L50 2 102 28" stroke="#424955" stroke-width="3" fill="none"/></pattern>
<symbol id="head" viewBox="0 0 80 90">
<path d="M24 3V49Q24 54 32 54H48Q56 54 56 49V3" stroke="#07090c" stroke-width="7" fill="none"/>
<path d="M23 3V49M55 3V49" stroke="#606770" stroke-width="2"/>
<rect x="18" y="0" width="44" height="12" rx="4" fill="url(#steel)"/>
<rect x="17" y="28" width="46" height="37" rx="9" fill="url(#shell)" stroke="#404650"/>
<path d="M20 36H60M20 40H60M20 44H60" stroke="#080b0f" stroke-width="2"/>
<ellipse cx="40" cy="63" rx="23" ry="15" fill="#06090d" stroke="#444d59" stroke-width="2"/>
<g fill="currentColor"><ellipse cx="40" cy="64" rx="20" ry="12"/><g fill="#fff" opacity="var(--shine,0)">
<circle cx="40" cy="64" r="4"/><circle cx="27" cy="64" r="3.6"/><circle cx="53" cy="64" r="3.6"/>
<circle cx="33" cy="57" r="3.6"/><circle cx="47" cy="57" r="3.6"/><circle cx="33" cy="71" r="3.6"/><circle cx="47" cy="71" r="3.6"/></g></g>
</symbol></defs></svg>
<main>
<header>
<svg class="brand" viewBox="0 0 50 50" fill="none" stroke="#f8fafc" stroke-width="3" stroke-linecap="round"><circle cx="25" cy="25" r="21" stroke="#fd4450"/><path d="M12 28Q15 16 24 20Q31 6 36 18L41 21L36 23Q35 34 25 36Q16 36 12 28ZM27 15L25 11M30 14L31 9M33 15L36 12M14 25L8 16M14 25L8 23M21 36V40M27 36V40"/><circle cx="32" cy="19" r="1"/></svg>
<div><h1>The Poultries – DMX</h1><small>Régie · <span id="host">—</span></small></div><span id="link" role="status">Connexion…</span></header>
<div class="stats"><article><svg aria-hidden="true" viewBox="0 0 32 32"><path d="M4 6h24v17H4z M10 27h12 M16 23v4 M8 10h6v9H8z M18 10h6v9h-6z"/></svg><span><b id="devices">—</b>Appareils</span></article>
<article><svg aria-hidden="true" viewBox="0 0 32 32"><path d="M2 10l14-7 14 7-14 7z M2 16l14 7 14-7 M2 22l14 7 14-7"/></svg><span><b id="spots">—</b>Spots</span></article>
<article><svg aria-hidden="true" viewBox="0 0 32 32"><path d="M4 19v5 M10 10v15 M16 4v24 M22 9v14 M28 16v4"/></svg><span><b id="capacity">512</b>Canaux</span></article>
<article><svg aria-hidden="true" viewBox="0 0 32 32"><path d="M12 3h8 M16 3v4 M16 7a11 11 0 1 1-.01 0 M16 11v7l4 2 M24 9l2-2"/></svg><span><b id="time">—</b>Durée</span></article>
</div>
<div class="tabs">
<div role="tablist" aria-label="Statut du boîtier">
<button id="lightsTab" role="tab" aria-selected="true" aria-controls="lights"><svg class="ui-icon" viewBox="0 0 24 24" aria-hidden="true"><path d="M5 3h14v4a7 7 0 0 1-14 0z M2 5v2a10 10 0 0 0 20 0V5 M9 17l-3 5 M12 18v4 M15 17l3 5"/></svg>Projecteurs</button>
<button id="systemTab" role="tab" aria-selected="false" aria-controls="diagnostics" tabindex="-1"><svg class="ui-icon" viewBox="0 0 24 24" aria-hidden="true"><path d="M9.6 2h4.8l.5 2.5 2 .9 2.2-1.3 2.4 4.1-1.9 1.7v4.2l1.9 1.7-2.4 4.1-2.2-1.3-2 .9-.5 2.5H9.6l-.5-2.5-2-.9-2.2 1.3-2.4-4.1 1.9-1.7V9.9L2.5 8.2l2.4-4.1 2.2 1.3 2-.9z M15.5 12a3.5 3.5 0 1 1-7 0 3.5 3.5 0 1 1 7 0"/></svg>Système</button>
<button id="historyTab" role="tab" aria-selected="false" aria-controls="history" tabindex="-1"><svg class="ui-icon" viewBox="0 0 24 24" aria-hidden="true"><path d="M3 3v18h18M8 16v-5m5 5V4m5 12V8"/></svg>Statistiques</button>
</div>
<button class="primary" id="toggle" aria-expanded="false" aria-controls="add">+ Ajouter</button></div>
<div role="tabpanel" id="lights" aria-labelledby="lightsTab">
<form id="add" hidden>
<label>Profil<select id="type"><option value="14">Stairville CLB2.4 · 14 canaux</option><option value="26">Stairville CLB5 · 26 canaux</option><option value="3">PAR RGB · 3 canaux</option><option value="4">PAR RGBW · 4 canaux</option></select></label>
<label>Adresse<input type="number" id="addr" min="1" max="512" value="27" required></label>
<button class="primary" type="submit">Valider</button><button type="button" id="preset">Remplacer par 2 CLB2.4 + 2 PAR</button>
<small>Profils enregistrés dans ce navigateur uniquement. Aucun ordre envoyé aux projecteurs.</small></form>
<p id="warning" role="alert"></p>
<div id="fixtures"></div>
<div class="row actions"><button id="sync"><svg class="ui-icon" viewBox="0 0 24 24" aria-hidden="true"><path d="M2 4h20v13H2z M12 17v4 M7 21h10 M12 14V7 M9 10l3-3 3 3"/></svg>Afficher sur le TTGO</button><button id="clearAll"><svg class="ui-icon" viewBox="0 0 24 24" aria-hidden="true"><path d="M3 6h18 M9 6V3h6v3 M5 6l1 15h12l1-15 M10 10v7 M14 10v7"/></svg>Tout retirer</button><small id="result" role="status">16 spots maximum, par adresse DMX</small></div>
<div id="confirmClear" hidden>
 <p>Retirer tous les projecteurs de ce navigateur et toutes les pastilles du TTGO ? Les lumières resteront inchangées.</p>
 <div class="row"><button id="cancelClear">Annuler</button><button id="acceptClear" style="color:#ff998e">Confirmer le retrait</button></div>
</div>
</div>
<div role="tabpanel" id="diagnostics" aria-labelledby="systemTab" hidden>
<section class="system"><h2>Système</h2><div class="plan"><svg aria-hidden="true" viewBox="0 0 32 32"><path d="M2 4h28v19H2z M16 23v5 M9 28h14"/></svg><b>Écran TTGO</b><small>Canaux rouges</small><div id="preview"></div></div>
<div class="row info"><small><i id="led"></i><span id="mode">LED</span></small><small>Aperçu DMX · Stroboscope sans flash</small><small id="usb"></small></div>
<div class="network"><span>Wi-Fi · <b id="clients"></b> connecté(s)</span><span>IP prioritaire · <b id="ip"></b></span><span>Art-Net · <b id="rate"></b></span></div><div class="notice" id="notice"><div class="row"><strong id="activity">En attente du T-Display</strong><span id="count"></span></div><div id="source"></div></div>
<details id="channels"><summary>512 canaux DMX</summary><code id="raw"></code></details>
</section><footer><span id="version"></span><a href="/status">Données JSON</a></footer>
</div>
<div role="tabpanel" id="history" aria-labelledby="historyTab" hidden>
<div class="row"><h2>Statistiques</h2><div class="period"><button id="minute" aria-pressed="true">1 min</button><button id="hour" aria-pressed="false">1 h</button><button id="day" aria-pressed="false">24 h</button></div></div>
<p id="coverage">Lecture du boîtier…</p>
<div class="metrics">
<article>Scène allumée<b id="litTime">—</b></article>
<article>Scène variable<b id="motion">—</b></article>
<article>Noir complet<b id="darkTime">—</b></article>
</div>
<section class="system"><h3>Couleurs dominantes</h3><small>Part des spots allumés, toutes secondes observées confondues</small><div id="palette"></div></section>
<section class="system"><h3>Temps allumé par projecteur</h3><small>Du plus au moins utilisé · au moins un spot allumé</small><div id="ranking"></div></section>
<div class="metrics">
<article>Art-Net reçu<b id="received">—</b></article>
<article>DMX émis<b id="sent">—</b></article>
<article>Erreurs UART<b id="faults">—</b></article>
</div>
<details><summary>Comment lire ces chiffres ?</summary>
<p>Le boîtier mesure chaque seconde, même page fermée. Les spots avec le même gradateur sont regroupés. Les valeurs DMX retenues comptent aussi quand la dernière couleur reste fixe. La scène est variable si une famille de couleur change ou si un spot s’allume ou s’éteint entre deux mesures consécutives.</p>
<p>Les effets rapides peuvent passer entre deux mesures. Le nom des effets et l’état physique des lampes sont inconnus. Les compteurs de trames portent sur les intervalles suivis sans interruption.</p>
<p>Historique en mémoire du boîtier, remis à zéro au redémarrage ou si le plan enregistré change. Les fenêtres incluent le bloc en cours.</p></details>
</div>
</main>

<script>
const el=id=>document.getElementById(id), pad=(x,n=2)=>String(x).padStart(n,'0');
const tabs=[el('lightsTab'),el('systemTab'),el('historyTab')];
function selectTab(active){
 for(const tab of tabs){
  const selected=tab===active;
  tab.setAttribute('aria-selected',String(selected));
  tab.tabIndex=selected?0:-1;
  el(tab.getAttribute('aria-controls')).hidden=!selected;
 }
 el('toggle').hidden=active!==tabs[0];
 if(active===tabs[2])showHistory();
}
for(const tab of tabs){
 tab.onclick=()=>selectTab(tab);
 tab.onkeydown=e=>{
  if(!['ArrowLeft','ArrowRight','Home','End'].includes(e.key))return;
  e.preventDefault();
  const next=e.key==='Home'?tabs[0]:e.key==='End'?tabs[tabs.length-1]:tabs[(tabs.indexOf(tab)+(e.key==='ArrowRight'?1:-1)+tabs.length)%tabs.length];
  selectTab(next);next.focus();
 };
}
let list=[], data=null, views=[];
function valid(a,w){
 return Number.isInteger(a)&&[3,4,14,26].includes(w)&&a>=1&&a+w<=513&&!list.some(([b,v])=>a<b+v&&b<a+w);
}
try{
 const saved=JSON.parse(localStorage.getItem('poultries.profiles')||'null');
 if(!Array.isArray(saved))throw Error();
 for(const [a,w] of saved)if(valid(a,w))list.push([a,w]);
}catch{list=[[1,14],[15,14],[29,3],[32,3]]}
const folded=new Set();
const families=['Noir','Rouge','Orange','Jaune','Vert','Cyan','Bleu','Violet','Rose','Blanc'];
const swatches=['','#ff636d','#ff9e50','#ffdf59','#55df97','#52e5ed','#518aff','#b484ff','#ff72bf','#eef5ff'];
let period=60;
function duration(n){
 if(n>=3600)return Math.floor(n/3600)+' h '+pad(Math.floor(n/60)%60)+' min';
 return n<60?n+' s':Math.floor(n/60)+' min '+pad(n%60)+' s';
}
function bars(id,rows,empty){
 const box=el(id),scroll=box.scrollTop;
 box.replaceChildren();
 if(!rows.length)box.textContent=empty;
 for(const [name,ratio,color,value] of rows){
  const row=document.createElement('div');
  row.className='rank';
  row.innerHTML='<span></span><i></i><b></b>';
  row.firstChild.textContent=name;row.lastChild.textContent=value;
  row.style.setProperty('--color',color);row.style.setProperty('--pct',ratio*100+'%');
  box.append(row);
 }
 box.scrollTop=scroll;
}
let pendingStats=false;
async function showHistory(){
 if(el('history').hidden||document.hidden||pendingStats)return;
 pendingStats=true;
 const requested=period,control=new AbortController(),timer=setTimeout(()=>control.abort(),3000);
 try{
  const res=await fetch('/api/stats?period='+requested,{cache:'no-store',signal:control.signal});
  if(!res.ok)throw Error();
  const {samples,lit,changes:changed,intervals,colors,fixtures,packets,frames,errors}=await res.json();
  if(requested!==period)return;
  const on=colors.reduce((a,b)=>a+b,0),totals=[packets,frames,errors];
  el('coverage').textContent=duration(samples)+' de mesures · '+(period===60?'60 secondes':period===3600?'60 minutes':'24 h · blocs de 5 min')+' · plan du boîtier';
  const valid=samples&&fixtures.length;
  const pct=r=>Math.round(r*100)+' %';
  el('litTime').textContent=valid?duration(lit):'—';
  el('darkTime').textContent=valid?duration(samples-lit):'—';
  el('motion').textContent=valid&&intervals?pct(changed/intervals):'—';
  const sorted=rows=>rows.sort((a,b)=>b[1]-a[1]);
  bars('palette',on?sorted(colors.map((n,i)=>[families[i],n/on,swatches[i],pct(n/on)]).filter(row=>row[1]>0)):[],valid?'Aucune couleur allumée':'Aucune mesure de couleur');
  bars('ranking',valid?sorted(fixtures.map(([a,n])=>['DMX · '+pad(a,3),n/samples,'linear-gradient(90deg,#9673ef,#65dbe7)',duration(n)])):[],fixtures.length?'En attente de mesures':'Enregistre les projecteurs sur le boîtier pour les suivre.');
  ['received','sent','faults'].forEach((id,i)=>el(id).textContent=intervals?totals[i].toLocaleString('fr'):'—');
 }catch{
  el('coverage').textContent='Statistiques indisponibles · valeurs figées';
 }finally{
  clearTimeout(timer);pendingStats=false;
  if(requested!==period)showHistory();
 }
}

for(const [id,n] of [['minute',60],['hour',3600],['day',86400]])el(id).onclick=()=>{
 period=n;
 el('minute').setAttribute('aria-pressed',String(n===60));
 el('day').setAttribute('aria-pressed',String(n===86400));
 el('hour').setAttribute('aria-pressed',String(n===3600));
 showHistory();
};
setInterval(()=>{if(!document.hidden)showHistory()},1000);
function layout(save){
 list.sort((a,b)=>a[0]-b[0]);el('warning').textContent='';
 if(save)el('result').textContent='Profils modifiés · synchronisation manuelle';
 if(save)try{localStorage.setItem('poultries.profiles',JSON.stringify(list))}catch{el('warning').textContent='Profils conservés pour cette session uniquement.'}
 el('fixtures').replaceChildren();views=[];
 el('devices').textContent=list.length;
 el('spots').textContent=list.reduce((n,[a,w])=>n+(w===26?6:w===14?4:1),0);
 const numbers={};
 list.forEach(([a,w],idx)=>{
  const bar=w===26||w===14, box=document.createElement('details');
  const n=w===14?4:bar?6:1, channels=(w===3||w===14)?'RGB':'RGBW';
  const name=w===14?'Stairville CLB2.4':bar?'Stairville CLB5':w===3?'PAR RGB':'PAR RGBW';
  numbers[w]=(numbers[w]||0)+1;
  box.className=bar?'panel':'panel par';box.open=!folded.has(a);
  box.ontoggle=()=>{if(box.isConnected)box.open?folded.delete(a):folded.add(a)};
  box.innerHTML='<summary><svg class="mini" viewBox="0 0 72 54" aria-hidden="true"><g transform="rotate(-12 36 27)"><path d="M6 24v19h59V24" fill="none" stroke="#75829f" stroke-width="4"/><rect x="7" y="7" width="57" height="32" rx="8" fill="#060911" stroke="#939fba"/><rect x="11" y="10" width="49" height="24" rx="6" fill="currentColor"/><path d="M18 18h35M18 26h35" stroke="white" opacity=".8" stroke-width="5" stroke-dasharray=".1 11" stroke-linecap="round"/></g></svg><span>'+name+' #'+numbers[w]+'<small>DMX '+pad(a,3)+' – '+pad(a+w-1,3)+' · '+n+(bar?' spots':' spot')+'</small></span><button type="button" class="remove" title="Retirer"><svg class="ui-icon" viewBox="0 0 24 24" aria-hidden="true"><path d="M21 12a9 9 0 1 1-18 0 9 9 0 1 1 18 0 M8 12h8"/></svg></button></summary><div class="inside"><div class="stage'+(bar?'':' single')+'"><svg class="rig" viewBox="0 0 1000 50" preserveAspectRatio="none" aria-hidden="true"><rect width="1000" height="30" fill="url(#cross)"/><rect width="1000" height="6" fill="url(#steel)"/><rect y="27" width="1000" height="8" fill="url(#steel)"/></svg></div><div class="row"><small></small></div></div>';
  const remove=box.querySelector('.remove');
  remove.setAttribute('aria-label','Retirer '+name+' DMX '+pad(a,3));
  remove.onclick=e=>{
   e.preventDefault();e.stopPropagation();
   folded.delete(a);list.splice(idx,1);layout(true);
  };
  const stage=box.querySelector('.stage'),cells=[], table=document.createElement('table');
  table.innerHTML='<thead><tr><th>DMX</th>'+Array.from({length:n},(_,i)=>'<th>Spot '+(i+1)+'</th>').join('')+'</tr></thead><tbody></tbody>';
  const rows=Array.from(channels,(ch,i)=>{
   const row=table.tBodies[0].insertRow();
   row.innerHTML='<th scope="row" style="--dot:'+['#ff5555','#50ed84','#4a90ff','#fff'][i]+'">'+ch+'</th>';
   row.style.setProperty('--tint',['#42202b','#123528','#172e64','#414550'][i]);
   return row;
  });
  for(let k=0;k<n;k++){
   const j=bar?a+channels.length*k:a-1,c=document.createElement('div');c.className='spot';if(w===14)c.style.flexBasis='25%';
   c.innerHTML='<svg class="lamp" viewBox="0 0 80 90" style="color:#202631" aria-hidden="true"><use href="#head" width="80" height="90"/></svg><div class="light"><div class="cone"></div><div class="pool"></div></div><span><strong>Spot '+(k+1)+'</strong>'+pad(j+1,3)+'</span>';
   stage.append(c);
   cells.push([j,c.firstElementChild,c.querySelector('.light'),rows.map(row=>{const cell=row.insertCell();cell.textContent='—';return cell})]);
  }
  stage.after(table);

  el('fixtures').append(box);views.push({a,w,cells,label:box.querySelector('.row small'),icon:box.querySelector('.mini')});
 });

 const next=list.reduce((n,[a,w])=>Math.max(n,a+w),1);
 el('addr').value=next>512?1:next;paint();
}
let patchVersion=null,ttgo=[];
async function readPatch(s,controlSignal){
 if(patchVersion===s.patchId)return;
 const res=await fetch('/api/patch',{cache:'no-store',signal:controlSignal});
 if(!res.ok)throw Error();
 const patch=await res.json();
 ttgo=patch.spots;patchVersion=s.patchId;
 el('preview').replaceChildren();
 for(const v of ttgo){
  const cell=document.createElement('span');
  cell.style.cssText='display:inline-block;text-align:center;margin:5px;font-size:12px';
  cell.innerHTML='<i style="display:block;border-radius:50%;width:22px;height:22px;border:1px solid #778899"></i>'+pad(v.r,3);
  el('preview').append(cell);
 }
 if(!ttgo.length)el('preview').textContent='Aucun spot configuré';
}
el('preset').onclick=()=>{
 list=[[1,14],[15,14],[29,3],[32,3]];layout(true);
};

el('clearAll').onclick=()=>{el('confirmClear').hidden=false};
el('cancelClear').onclick=()=>{el('confirmClear').hidden=true};
el('acceptClear').onclick=()=>saveScreen(true);
el('sync').onclick=()=>saveScreen(false);
async function saveScreen(clear){
 el('confirmClear').hidden=true;
 const items=clear?[]:list;
 const count=items.reduce((n,[a,w])=>n+(w===26?6:w===14?4:1),0);
 if(count>16){el('result').textContent='Maximum 16 spots sur le TTGO';return}
 const profiles=items.map(pair=>pair.join(':')).join(',')||'none';
 const controls=document.querySelectorAll('#sync,#clearAll,#fixtures button,#preset,button[type=submit]');
 controls.forEach(b=>b.disabled=true);
 const controller=new AbortController();
 const timer=setTimeout(()=>controller.abort(),5000);
 try{
  const res=await fetch('/screen',{method:'POST',signal:controller.signal,headers:{'X-DMX-Screen':'1','Content-Type':'application/x-www-form-urlencoded'},body:'profiles='+encodeURIComponent(profiles)});
  if(!res.ok)throw Error();
  if(clear){
   list=[];layout(true);
   el('result').textContent='Projecteurs retirés · 0 pastille sur le TTGO';
  }else el('result').textContent=count+' pastille(s) enregistrée(s) sur le TTGO';
 }catch{el('result').textContent='Enregistrement non confirmé. Vérifier la connexion et réessayer.'}
 finally{clearTimeout(timer);controls.forEach(b=>b.disabled=false)}
}
el('toggle').onclick=()=>{
 const form=el('add');form.hidden=!form.hidden;
 el('toggle').setAttribute('aria-expanded',String(!form.hidden));
 el('toggle').textContent=form.hidden?'+ Ajouter':'Fermer';
 if(form.hidden)el('warning').textContent='';
};
el('add').onsubmit=e=>{
 e.preventDefault();const a=Number(el('addr').value),w=Number(el('type').value);
 if(!valid(a,w)){el('warning').textContent='Canaux déjà utilisés ou au-delà du canal 512.';return}
 list.push([a,w]);el('toggle').click();layout(true);
};
function paint(){
 if(!data)return;
 ttgo.forEach((v,i)=>{
  const m=v.dimmer?data[v.dimmer-1]/255:1,W=v.w?data[v.w-1]:0;
  const rgb=[data[v.r-1]+W,data[v.g-1]+W*.84,data[v.b-1]+W*.62].map(x=>Math.floor(Math.min(255,Math.floor(x))*m));
  el('preview').children[i].firstElementChild.style.background='rgb('+rgb.join(',')+')';
 });
 for(const {a,w,cells,label,icon} of views){
  const m=(w===26||w===14)?data[a-1]/255:1;
  if(w===26||w===14)label.textContent='Intensité '+Math.round(m*100)+' % · Stroboscope '+data[a+w-2]+'/255';
  for(const [j,lamp,light,values] of cells){
   const r=data[j],g=data[j+1],b=data[j+2],white=values.length===3?0:data[j+3];
   const rgb=[r+white,g+white*(w===26?.84:1),b+white*(w===26?.62:1)].map(x=>Math.min(x,255));
   const peak=Math.max(...rgb),power=peak*m/255;
   light.style.color='rgb('+rgb.map(x=>Math.round(x*255/(peak||1))).join(',')+')';
   light.style.opacity=power;
   lamp.style.color='rgb('+rgb.map(x=>Math.round(15+x*m*.94)).join(',')+')';
   if(lamp===cells[0][1])icon.style.color=lamp.style.color;
   lamp.style.setProperty('--shine',power*.88);
   values.forEach((v,i)=>{if(v.textContent!==String(data[j+i]))v.textContent=data[j+i]});
  }
 }

 if(el('channels').open)el('raw').textContent=Array.from({length:64},(_,i)=>pad(i*8+1,3)+' │ '+data.slice(i*8,i*8+8).map(x=>pad(x,3)).join('  ')).join('\n');
}
el('channels').ontoggle=paint;
function render(s){
 if(!/^[a-f0-9]{1024}$/i.test(s.dmx))throw Error();
 data=s.dmx.match(/../g).map(x=>parseInt(x,16));
 el('link').className=s.wifi?'live':'';el('link').textContent=s.wifi?'● En ligne':'Wi-Fi indisponible';
 el('host').textContent=s.ip||location.hostname;
 el('clients').textContent=s.clients;el('ip').textContent=s.priorityIp||'Aucune';
 el('rate').textContent=s.fps.toFixed(1)+' tr/s';
 const t=s.uptimeSeconds;
 el('time').textContent=[Math.floor(t/3600),Math.floor(t/60)%60,t%60].map(x=>pad(x)).join(':');
 el('notice').classList.toggle('active',s.udp&&s.packets>0&&s.ageMs<2000);
 el('activity').textContent=!s.udp?'Erreur UDP':!s.packets?'En attente de trames':s.ageMs<2000?'Art-Net en réception':'Dernière trame il y a '+Math.floor(s.ageMs/1000)+' s';
 el('count').textContent='Univers '+s.universe+' · '+s.packets.toLocaleString('fr')+' trames';
 el('source').textContent=s.sources.map(c=>c.ip+' · '+c.length+' canaux').join('   /   ')||'Aucune source active';
 el('led').className=s.led?'on':'';
 el('mode').textContent='LED · '+(!s.wifi||!s.udp?'erreur':s.flash?'commande reçue':s.clients?'fixe':'attente');
 el('usb').textContent='Série '+(s.serial?'active':'en veille');

 el('version').textContent=s.name+' · v'+s.version+' · '+(s.dmxStarted?'DMX GPIO27 · '+s.dmxFps.toFixed(1)+' tr/s · '+s.dmxErrors+' erreur(s) UART':'Échec du démarrage DMX');
 paint();
}
async function refresh(){
 if(document.hidden)return setTimeout(refresh,1000);
 const control=new AbortController(),timeout=setTimeout(()=>control.abort(),2500);
 try{
  const res=await fetch('/status?live=1',{cache:'no-store',signal:control.signal});
  if(!res.ok)throw Error();const status=await res.json();await readPatch(status,control.signal);render(status);
 }catch{
  el('notice').classList.remove('active');el('link').className='';el('link').textContent='Hors ligne · valeurs figées';
  el('activity').textContent='Connexion au T-Display interrompue';el('rate').textContent='—';
 }finally{clearTimeout(timeout);setTimeout(refresh,el('link').className?250:1200)}
}
layout(false);refresh();
</script></body></html>
)WEB";

// Canaux DMX numerotes de 1 a 512. Zero indique une fonction absente.
struct Light { uint16_t r,g,b,w,dimmer; };
struct Patch { Light spots[16]; };
#include "DmxHistory.h"
Patch currentPatch = {};
static DmxHistory statsLog;

uint32_t historySecond() {
    return uint32_t(esp_timer_get_time()/1000000ULL);
}

void recordStatistics() {
    statsLog.sample(historySecond(),currentPatch,dmxData,packetCount,txFrames.load(),txErrors.load());
}

void sendStatistics() {
    const String window=server.arg("period");
    if(window!="60" && window!="3600" && window!="86400") {
        server.send(400,"text/plain","Invalid period");
        return;
    }
    const auto t=statsLog.read(historySecond(),window.toInt());
    String json;
    json.reserve(640);
    json="{\"samples\":"; json+=t.samples;
    json+=",\"lit\":"; json+=t.lit;
    json+=",\"changes\":"; json+=t.changes;
    json+=",\"intervals\":"; json+=t.intervals;
    json+=",\"packets\":"; json+=t.packets;
    json+=",\"frames\":"; json+=t.frames;
    json+=",\"errors\":"; json+=t.errors;
    json+=",\"colors\":[";
    for(int i=0;i<10;i++){ if(i) json+=','; json+=t.colors[i]; }
    json+="],\"fixtures\":[";
    for(int i=0;i<statsLog.count;i++){
        if(i) json+=',';
        json+='['; json+=statsLog.addresses[i]; json+=','; json+=t.hits[i]; json+=']';
    }
    json+="]}";
    server.sendHeader("Cache-Control","no-store");
    server.send(200,"application/json",json);
}

String patchJson;
uint32_t patchId = 0;

bool validPatch(const Patch& p)
{
    bool end = false;
    for (auto v : p.spots) {
        if (!v.r && !v.g && !v.b && !v.w && !v.dimmer) { end = true; continue; }
        if (end || !v.r || !v.g || !v.b) return false;
        uint16_t channels[] = {v.r,v.g,v.b,v.w,v.dimmer};
        for (int i=0;i<5;i++) {
            if (channels[i]>512) return false;
            for (int j=0;j<i;j++)
                if (channels[i] && channels[i]==channels[j]) return false;
        }
    }
    return true;
}

// Convertit les profils de la regie et de la version 1.9 en canaux explicites.
bool addFixture(Patch& p, int& count, int& next, int a, int width)
{
    if (width!=3 && width!=4 && width!=14 && width!=26) return false;
    int n = width==26 ? 6 : width==14 ? 4 : 1;
    int stride = width==26 || width==4 ? 4 : 3;
    if (a<next || a+width>513 || count+n>16) return false;
    next = a+width;
    for (int i=0;i<n;i++) {
        int base = a+(n>1)+i*stride;
        Light& v = p.spots[count++];
        v.r=base; v.g=base+1; v.b=base+2;
        v.w=stride==4 ? base+3 : 0;
        v.dimmer=n>1 ? a : 0;
    }
    return true;
}

void publishPatch(const Patch& p)
{
    currentPatch=p;
    statsLog.reset(p);
    patchJson="{\"universe\":0,\"spots\":[";
    char line[90];
    for (auto v : p.spots) {
        if (!v.r) break;
        snprintf(line,sizeof(line),"{\"r\":%u,\"g\":%u,\"b\":%u,\"w\":%u,\"dimmer\":%u}",v.r,v.g,v.b,v.w,v.dimmer);
        if (!patchJson.endsWith("[")) patchJson+=',';
        patchJson+=line;
    }
    patchJson+="]}";
    ++patchId;
}

void loadDots()
{
    Patch p = {};
    Preferences prefs;
    if (prefs.begin("dmxscreen",true)) {
        if (prefs.getBytesLength("patch2")==sizeof(p) &&
            prefs.getBytes("patch2",&p,sizeof(p))==sizeof(p) && validPatch(p)) {
            prefs.end();
            publishPatch(p);
            return;
        }
        uint16_t old[8][2] = {};
        if (prefs.getBytesLength("dots")==sizeof(old) &&
            prefs.getBytes("dots",old,sizeof(old))==sizeof(old)) {
            p = {};
            int count=0,next=1;
            for (auto& pair : old)
                if (pair[0] && !addFixture(p,count,next,pair[0],pair[1])) break;
            prefs.end();
            publishPatch(p);
            return;
        }
        prefs.end();
    }
    p = {};
    int count=0,next=1;
    addFixture(p,count,next,1,14);
    addFixture(p,count,next,15,14);
    addFixture(p,count,next,29,3);
    addFixture(p,count,next,32,3);
    publishPatch(p);
}

void storePatch(const Patch& p)
{
    if (memcmp(&p,&currentPatch,sizeof(p))) {
        Preferences prefs;
        if (!prefs.begin("dmxscreen",false) || prefs.putBytes("patch2",&p,sizeof(p))!=sizeof(p)) {
            server.send(500,"text/plain","Storage error");
            return;
        }
        prefs.end();
        publishPatch(p);
    }
    server.send(200,"application/json",patchJson);
}

void saveDots()
{
    Patch p = {};
    String input=server.arg("profiles");
    bool valid=server.hasHeader("X-DMX-Screen") && input.length()<=112;
    int pos=0,count=0,next=1;
    if (input!="none") while (valid) {
        unsigned a,w;
        int used=0;
        if (sscanf(input.c_str()+pos,"%3u:%2u%n",&a,&w,&used)!=2 || !used ||
            a>512 || w>26 || !addFixture(p,count,next,a,w)) {valid=false;break;}
        pos+=used;
        if (pos==input.length()) break;
        if (input[pos++]!=',') valid=false;
    }
    if (!valid) {server.send(400,"text/plain","Invalid profiles");return;}
    storePatch(p);
}

bool decodePatch(const cJSON* root, Patch& p)
{
    const cJSON* universe=cJSON_GetObjectItemCaseSensitive(root,"universe");
    if (universe && (!cJSON_IsNumber(universe) || universe->valuedouble!=ARTNET_UNIVERSE)) return false;
    const cJSON* spots=cJSON_GetObjectItemCaseSensitive(root,"spots");
    if (!cJSON_IsArray(spots) || cJSON_GetArraySize(spots)>16) return false;
    int i=0;
    for (const cJSON* item=spots->child;item;item=item->next) {
        if (!cJSON_IsObject(item)) return false;
        Light& v=p.spots[i++];
        const char* keys[]={"r","g","b","w","dimmer"};
        uint16_t* values[]={&v.r,&v.g,&v.b,&v.w,&v.dimmer};
        for (int j=0;j<5;j++) {
            const cJSON* ch=cJSON_GetObjectItemCaseSensitive(item,keys[j]);
            if (!ch && j>=3) continue;
            if (!cJSON_IsNumber(ch) || ch->valueint<(j<3?1:0) ||
                ch->valueint>512 || ch->valuedouble!=ch->valueint) return false;
            *values[j]=ch->valueint;
        }
    }
    return validPatch(p);
}

void receivePatch()
{
    String body=server.arg("plain");
    if (body.length()>2048) {server.send(413,"text/plain","Max 2048 bytes");return;}
    // Borne la recursion de cJSON sur la pile du serveur embarque.
    int depth=0;
    for (size_t i=0;i<body.length();i++) {
        char c=body[i];
        if (c=='[' || c=='{') ++depth;
        if (c==']' || c=='}') --depth;
        if (depth>3 || depth<0 || c=='\\' || c==0) {
            server.send(400,"text/plain","Invalid structure");return;
        }
    }
    Patch p={};
    cJSON* root=cJSON_ParseWithOpts(body.c_str(),nullptr,true);
    bool valid=cJSON_IsObject(root) && decodePatch(root,p);
    cJSON_Delete(root);
    if (!valid) {server.send(400,"text/plain","Invalid DMX patch");return;}
    storePatch(p);
}

void configureHttpServer()
{
    const char* headers[] = {"X-DMX-Screen"};
    server.collectHeaders(headers,1);
    server.on("/api/stats", HTTP_GET, sendStatistics);
    server.on("/screen", HTTP_POST, saveDots);
    server.on("/api/patch", HTTP_POST, receivePatch);
    server.on("/api/patch", HTTP_GET, [](){
        server.sendHeader("Cache-Control","no-store");
        server.send(200,"application/json",patchJson);
    });
    server.on("/", HTTP_GET, []() {
        server.sendHeader("Cache-Control", "no-store");
        server.send_P(200, "text/html; charset=utf-8", dashboard);
    });

    server.on("/status", HTTP_GET, []() {
        const bool live = server.hasArg("live");
        String json;
        json.reserve(live ? 2100 : 1050);
        json = "{";

        json += "\"name\":\"";
        json += nodeName;
        json += "\",";

        json += "\"version\":\"";
        json += firmwareVersion;
        json += "\",";

        json += "\"protocol\":\"Art-Net\",";
        json += "\"port\":6454,";

        json += "\"universe\":";
        json += String(ARTNET_UNIVERSE);

        json += ",\"ip\":\"";
        json += WiFi.softAPIP().toString();
        json += "\"";

        json += ",\"clients\":";
        json += String(WiFi.softAPgetStationNum());

        json += ",\"packets\":";
        json += String(packetCount);

        json += ",\"priorityIp\":";
        if (prioritySource) {
            json += "\"";
            json += prioritySource->ip.toString();
            json += "\"";
        } else {
            json += "null";
        }

        json += ",\"polls\":";
        json += String(pollCount);

        json += ",\"pollReplies\":";
        json += String(pollReplyCount);

        json += ",\"uptimeSeconds\":";
        json += String(millis() / 1000);

        json += ",\"freeHeap\":";
        json += String(ESP.getFreeHeap());

        json += ",\"artNetActive\":";

        bool active =
            packetCount > 0 &&
            (millis() - lastPacketTime < 1000);

        json += active ? "true" : "false";

        json += ",\"patchId\":"; json += String(patchId);
        json += ",\"dmxStarted\":"; json += txStarted ? "true" : "false";
        json += ",\"dmxOutput\":"; json += txRate > 0 ? "true" : "false";
        json += ",\"dmxFps\":"; json += String(txRate, 1);
        json += ",\"dmxFrames\":"; json += String(txFrames.load());
        json += ",\"dmxErrors\":"; json += String(txErrors.load());

        json += ",\"wifi\":"; json += wifiStarted ? "true" : "false";
        json += ",\"udp\":"; json += udpStarted ? "true" : "false";
        json += ",\"led\":"; json += ledState ? "true" : "false";
        json += ",\"flash\":"; json += flashing ? "true" : "false";
        json += ",\"serial\":"; json += serialReady ? "true" : "false";
        json += ",\"fps\":"; json += String(receiveRate, 1);
        json += ",\"ageMs\":";
        if (packetCount) json += String(millis() - lastPacketTime);
        else json += "null";
        json += ",\"sources\":[";
        bool comma = false;
        for (const auto& client : sources) {
            if (!client.length) continue;
            if (comma) json += ',';
            json += "{\"ip\":\"";
            json += client.ip.toString();
            json += "\",\"length\":";
            json += String(client.length);
            json += '}';
            comma = true;
        }
        json += ']';
        if (live) {
            const char hex[] = "0123456789abcdef";
            json += ",\"dmx\":\"";
            for (uint8_t value : dmxData) {
                json += hex[value >> 4];
                json += hex[value & 15];
            }
            json += '"';
        }
        server.sendHeader("Cache-Control", "no-store");

        json += "}";

        server.send(
            200,
            "application/json",
            json
        );
    });

    server.onNotFound([]()
    {
        LOG_USB(print("[HTTP] Page inconnue : "));
        LOG_USB(println(server.uri()));

        server.send(
            404,
            "text/plain",
            "Not found"
        );
    });

    server.begin();

    LOG_USB(println("[HTTP] Serveur HTTP actif"));
}

// ======================================================
// ART-NET : ENVOI ARTPOLLREPLY
// ======================================================

void sendArtPollReply(IPAddress destination)
{
    uint8_t reply[239] = {0};

    IPAddress ip = WiFi.softAPIP();

    uint8_t mac[6];
    WiFi.softAPmacAddress(mac);

    // Signature Art-Net
    memcpy(reply, "Art-Net\0", 8);

    // OpCode ArtPollReply : 0x2100
    reply[8] = 0x00;
    reply[9] = 0x21;

    // Adresse IP du controleur
    reply[10] = ip[0];
    reply[11] = ip[1];
    reply[12] = ip[2];
    reply[13] = ip[3];

    // Port Art-Net : 6454
    reply[14] = 0x36;
    reply[15] = 0x19;

    // Version du firmware
    reply[16] = 0x01;
    reply[17] = 0x12;

    // NetSwitch et SubSwitch
    reply[18] = (ARTNET_UNIVERSE >> 8) & 0x7F;
    reply[19] = (ARTNET_UNIVERSE >> 4) & 0x0F;

    // Status1 : configuration par interface Web
    reply[23] = 0xD0;

    // Nom court : 18 octets
    strncpy(
        (char*)&reply[26],
        nodeName,
        17
    );

    // Nom long : 64 octets
    strncpy(
        (char*)&reply[44],
        nodeLongName,
        63
    );

    // Rapport du controleur
    snprintf(
        (char*)&reply[108],
        64,
        "#0001 [%04lu] Poultries DMX ready",
        pollReplyCount % 10000
    );

    // Nombre de ports DMX annonces : 1
    reply[172] = 0x00;
    reply[173] = 0x01;

    // PortTypes : sortie DMX512
    reply[174] = 0x80;

    // GoodOutput : emission sur le port, sans retour du projecteur.
    reply[182] = txRate > 0 ? 0x80 : 0x00;

    // SwOut : numero d'univers du port
    reply[190] = ARTNET_UNIVERSE & 0x0F;

    // Style : Art-Net Node
    reply[200] = 0x00;

    // Adresse MAC
    memcpy(&reply[201], mac, 6);

    // BindIp
    reply[207] = ip[0];
    reply[208] = ip[1];
    reply[209] = ip[2];
    reply[210] = ip[3];

    // BindIndex
    reply[211] = 0x01;

    // Status2 :
    // Interface Web et adressage Art-Net 15 bits
    reply[212] = 0x09;

    // Envoi de la reponse au demandeur
    bool success = false;

    if (udp.beginPacket(destination, ARTNET_PORT))
    {
        udp.write(reply, sizeof(reply));
        success = udp.endPacket() == 1;
    }

    if (success)
    {
        pollReplyCount++;

        LOG_USB(print("[ARTNET] ArtPollReply envoye vers "));
        LOG_USB(println(destination));

        LOG_USB(print("[ARTNET] Nom : "));
        LOG_USB(println(nodeName));

        LOG_USB(print("[ARTNET] Univers : "));
        LOG_USB(println(ARTNET_UNIVERSE));
    }
    else
    {
        LOG_USB(println(
            "[ERROR] Echec envoi ArtPollReply"
        ));
    }
}

// ======================================================
// ART-NET : RECEPTION ARTPOLL
// ======================================================

void processArtPoll(IPAddress source)
{
    pollCount++;

    LOG_USB(println());

    LOG_USB(print("[ARTNET] ArtPoll #"));
    LOG_USB(print(pollCount));

    LOG_USB(print(" recu depuis "));
    LOG_USB(println(source));

    sendArtPollReply(source);
}

// ======================================================
// ART-NET : RECEPTION ARTDMX
// ======================================================

void expireSources(uint32_t now)
{
    for (auto& client : sources) {
        if (!client.length || uint32_t(now - client.lastSeen) < SOURCE_TIMEOUT_MS)
            continue;
        if (prioritySource == &client) {
            prioritySource = nullptr;
            LOG_USB(println("[ARTNET] Priorite expiree, sortie conservee"));
        }
        client.length = 0;
    }
}

bool applyCommand(IPAddress ip, const uint8_t* data, uint16_t length, uint32_t now)
{
    expireSources(now);
    DmxSource* client = nullptr;
    for (auto& entry : sources) {
        if (entry.length && entry.ip == ip) {
            client = &entry;
            break;
        }
        if (!entry.length && !client)
            client = &entry;
    }
    // Ne jamais evincer un flux actif pour une neuvieme source.
    if (!client)
        return false;

    client->lastSeen = now;
    if (client->length == length && memcmp(client->values, data, length) == 0)
        return false;

    client->ip = ip;
    client->length = length;
    memcpy(client->values, data, length);

    // Une commande identique a la sortie ne vole pas la priorite.
    bool changed = memcmp(dmxData, data, length) != 0;
    if (!changed && prioritySource)
        return false;

    // Les canaux absents d'une trame courte conservent leur valeur.
    portENTER_CRITICAL(&dmxLock);
    memcpy(dmxData, data, length);
    portEXIT_CRITICAL(&dmxLock);
    if (prioritySource != client) {
        prioritySource = client;
        LOG_USB(print("[ARTNET] Priorite : "));
        LOG_USB(println(ip));
    }
    return changed;
}

// Moniteur serie : ArtDmx transporte des valeurs, sans profil de projecteur.
// Chaque entree indique la largeur du profil a son adresse de depart.
uint8_t profiles[512] = {};
uint8_t displayed[512] = {};
uint8_t snapshot[512];
bool monitorPending = false;
bool fullReport = false;
bool firstReport = true;
uint32_t lastReport = 0;
int nextChannel = 512;
int spot = 0;

void monitorCommand(char* cmd)
{
    for (char* p = cmd; *p; ++p) *p = toupper((unsigned char)*p);
    if (!strcmp(cmd, "RAW")) {
        memset(profiles, 0, sizeof(profiles));
    } else if (strcmp(cmd, "SHOW")) {
        char name[8], extra;
        unsigned address;
        if (sscanf(cmd, "%7s %3u %c", name, &address, &extra) != 2) {
            LOG_USB(println("[MON] CLB 1 | RGB 27 | RGBW 30 | RAW | SHOW"));
            return;
        }
        int width = !strcmp(name, "CLB") ? 26 : !strcmp(name, "RGBW") ? 4 :
                    !strcmp(name, "RGB") ? 3 : 0;
        if (!width || address < 1 || address > 513u - width) {
            LOG_USB(println("[MON] Profil ou adresse invalide"));
            return;
        }
        int start = address - 1;
        for (int i = 0; i < start + width; ++i) {
            if (profiles[i] && i + profiles[i] > start) {
                LOG_USB(println("[MON] Chevauchement : RAW pour effacer les profils"));
                return;
            }
        }
        profiles[start] = width;
    }
    LOG_USB(println("[MON] OK"));
    nextChannel = 512;
    spot = 0;
    fullReport = !strcmp(cmd, "SHOW");
    firstReport = true;
    monitorPending = true;
}

void updateMonitor()
{
    // Commandes terminees par CR ou LF. Lecture bornee, sans attente.
    static char line[24];
    static unsigned used = 0;
    if (!serialReady) {
        used = 0;
        return;
    }
    for (int n = 0; n < 32 && Serial.available(); ++n) {
        int c = Serial.read();
        if (c < 0) break;
        if (c == 10 || c == 13) {
            if (used && used < sizeof(line)) {
                line[used] = 0;
                monitorCommand(line);
            }
            used = 0;
        } else if (used < sizeof(line)) {
            line[used++] = char(c);
        }
    }

    // Une ligne par tour. Une animation ne bloque pas la reception UDP.
    if (Serial.availableForWrite() < 96) return;
    if (nextChannel == 512) {
        uint32_t now = millis();
        if (!monitorPending || (!firstReport && now - lastReport < 500)) return;
        monitorPending = false;
        if (!firstReport && !memcmp(displayed, dmxData, 512)) return;
        memcpy(snapshot, dmxData, 512);
        lastReport = now;
        nextChannel = 0;
        LOG_USB(printf("[DMX] Univers %u | Trames recues %lu | Priorite ",
                      ARTNET_UNIVERSE, packetCount));
        if (prioritySource) LOG_USB(println(prioritySource->ip));
        else LOG_USB(println("aucune"));
        return;
    }

    while (nextChannel < 512) {
        int i = nextChannel;
        int width = profiles[i];
        if (!width) {
            // Les canaux non affectes restent visibles, meme a l'adresse 512.
            while (nextChannel < 512 && !profiles[nextChannel] && nextChannel < i + 8)
                ++nextChannel;
            char out[80];
            int pos = 0;
            for (int j = i; j < nextChannel; ++j) {
                if (fullReport || snapshot[j] != (firstReport ? 0 : displayed[j]))
                    pos += snprintf(out + pos, sizeof(out) - pos, " %03d=%03u", j+1, snapshot[j]);
            }
            memcpy(displayed+i, snapshot+i, nextChannel-i);
            if (!pos) continue;
            LOG_USB(printf("[DMX]%s\n", out));
            break;
        }
        // CLB en mode 26 : master, six groupes RGBW, stroboscope.

        if (!spot && !firstReport && !memcmp(displayed+i, snapshot+i, width)) {
            nextChannel += width;
            continue;
        }
        if (width == 26 && !spot) {
            LOG_USB(printf("[CLB %03d] Master=%u Strobe=%u\n", i+1, snapshot[i], snapshot[i+25]));
            spot = 1;
            return;
        }
        int j = width == 26 ? i + 1 + (spot-1)*4 : i;
        if (width == 26) LOG_USB(printf("  Spot %d ", spot));
        LOG_USB(printf("[%03d] R=%03u G=%03u B=%03u", j+1, snapshot[j], snapshot[j+1], snapshot[j+2]));
        if (width != 3) LOG_USB(printf(" W=%03u", snapshot[j+3]));
        LOG_USB(println());
        if (width == 26 && ++spot <= 6) return;
        spot = 0;
        memcpy(displayed+i, snapshot+i, width);
        nextChannel += width;
        break;
    }
    if (nextChannel == 512) {
        firstReport = false;
        fullReport = false;
    }
}

void processArtDmx(
    int len,
    IPAddress source
)
{
    if (len < 18)
        return;

    uint16_t universe =
        packetBuffer[14] |
        ((packetBuffer[15] & 0x7F) << 8);

    // Ne traiter que notre univers DMX
    if (universe != ARTNET_UNIVERSE)
        return;

    uint16_t dmxLength =
        (packetBuffer[16] << 8) |
        packetBuffer[17];

    if (dmxLength < 2 ||
        dmxLength > 512 ||
        dmxLength % 2 != 0 ||
        len < 18 + dmxLength)
    {
        LOG_USB(println(
            "[ARTNET] Trame DMX invalide"
        ));

        return;
    }

    const uint32_t now = millis();
    const bool changed = applyCommand(source, packetBuffer + 18, dmxLength, now);
    if (!flashing && (packetCount == 0 || changed))
    {
        flashStart = now;
        flashing = true;
    }

    packetCount++;
    lastPacketTime = now;

    if (changed || packetCount == 1) monitorPending = true;
}

// ======================================================
// ART-NET : TRAITEMENT DES PAQUETS
// ======================================================

void processArtNet()
{
    int packetSize = udp.parsePacket();

    if (packetSize <= 0)
        return;

    if (packetSize > (int)sizeof(packetBuffer))
    {
        udp.clear();
        return;
    }

    IPAddress source = udp.remoteIP();

    int len = udp.read(
        packetBuffer,
        sizeof(packetBuffer)
    );

    // En-tete Art-Net minimal
    if (len < 10)
        return;

    if (memcmp(packetBuffer, "Art-Net\0", 8) != 0)
        return;

    uint16_t opcode =
        packetBuffer[8] |
        (packetBuffer[9] << 8);

    switch (opcode)
    {
        case OP_ARTPOLL:

            if (len >= 14)
                processArtPoll(source);

            break;

        case OP_ARTDMX:

            processArtDmx(len, source);

            break;

        case OP_ARTPOLLREPLY:

            // Reponse provenant d'un autre controleur.
            break;

        default:

            LOG_USB(print(
                "[ARTNET] OpCode non gere : 0x"
            ));

            LOG_USB(println(opcode, HEX));

            break;
    }
}

// ======================================================
// INITIALISATION
// ======================================================

// Ecran ST7789 du TTGO T-Display classique. Une bande limite la RAM a 9,6 ko.
Adafruit_ST7789 display(&SPI, 5, 16, 23);
GFXcanvas16 band(240, 20);
constexpr int BACKLIGHT = 4;
constexpr int PAGE_BUTTON = 35;

void beginScreen()
{
    pinMode(PAGE_BUTTON, INPUT); // Resistance sur la carte
    pinMode(BACKLIGHT, OUTPUT);
    digitalWrite(BACKLIGHT, LOW);
    SPI.begin(18, -1, 19, 5);
    display.init(135, 240);
    display.setRotation(1);
    display.fillScreen(ST77XX_BLACK);
    display.setTextSize(2);
    display.setTextColor(0x5FF9);
    display.setCursor(12, 55);
    display.print("POULTRIES / DMX");
    digitalWrite(BACKLIGHT, HIGH);
}

void screenRow(int y, const char* text, uint16_t color, int size = 2)
{
    band.fillScreen(0x0862);
    band.setTextColor(color);
    band.setTextSize(size);
    band.setTextWrap(false);
    band.setCursor(5, size == 2 ? 2 : 6);
    band.print(text);
    display.drawRGBBitmap(0, y, band.getBuffer(), 240, 20);
}

// Apercu local du patch de scene. Ne change jamais les donnees transmises.
uint16_t spotColor(const Light& v)
{
    int master=v.dimmer ? dmxData[v.dimmer-1] : 255;
    int white=v.w ? dmxData[v.w-1] : 0;
    int r=min(255,dmxData[v.r-1]+white)*master/255;
    int g=min(255,dmxData[v.g-1]+white*84/100)*master/255;
    int b=min(255,dmxData[v.b-1]+white*62/100)*master/255;
    return display.color565(r,g,b);
}

int spotCount()
{
    int n=0;
    while (n<16 && currentPatch.spots[n].r) ++n;
    return n;
}

void drawDots()
{
    int count=spotCount();
    if (!count) { screenRow(115,"0 spot - Configurer via la page web",0xFDC6,1); return; }
    band.fillScreen(0x0862);
    if (count) {
        int step=min(30,232/count), radius=min(8,(step-3)/2);
        for (int i=0;i<count;i++) {
            int x=120+step*(2*i-count+1)/2;
            band.fillCircle(x,10,radius,spotColor(currentPatch.spots[i]));
            band.drawCircle(x,10,radius,0x8430);
        }
    }
    display.drawRGBBitmap(0,115,band.getBuffer(),240,20);
}

void drawGrid()
{
    int count=spotCount(), cols=count>8 ? (count+1)/2 : max(1,count);
    int width=240/cols;
    for (int row=0; row<2; ++row) {
        int y=22+row*44;
        band.fillScreen(0x0862);
        band.setTextSize(1);
        band.setTextColor(0xBDF7);
        for (int i=0; i<cols && row*cols+i<count; ++i) {
            band.setCursor(i*width+width/2-9,6);
            band.printf("%03u",currentPatch.spots[row*cols+i].r);
        }
        display.drawRGBBitmap(0,y,band.getBuffer(),240,20);
        band.fillScreen(0x0862);
        for (int i=0; i<cols && row*cols+i<count; ++i) {
            band.fillRoundRect(i*width+2,1,width-4,18,4,spotColor(currentPatch.spots[row*cols+i]));
            band.drawRoundRect(i*width+2,1,width-4,18,4,0x632C);
        }
        display.drawRGBBitmap(0,y+20,band.getBuffer(),240,20);
    }
}

// Lecture locale des associations Wi-Fi, uniquement sur la page 3.
// Le serveur DHCP peut ne pas encore connaitre l'adresse d'une station.
void drawClients()
{
    wifi_sta_list_t stations = {};
    wifi_sta_mac_ip_list_t leases = {};
    const bool ready = wifiStarted && esp_wifi_ap_get_sta_list(&stations) == ESP_OK;
    const bool haveIPs = ready && stations.num &&
        esp_wifi_ap_get_sta_list_with_ip(&stations, &leases) == ESP_OK;
    const uint16_t mint=0x5FF9, light=0xBDF7, amber=0xFDC6;
    char line[40];
    snprintf(line,sizeof(line),"CLIENTS WI-FI   %d/4             3/3",stations.num);
    screenRow(0,ready ? line : "Wi-Fi indisponible              3/3",ready ? mint : amber,1);

    for (int i=0; i<4; ++i) {
        const int y=22+i*22;
        if (!ready || i>=stations.num) {
            screenRow(y,ready && !stations.num && i==0 ? "Aucun appareil" : "",light);
            continue;
        }
        const auto& sta=stations.sta[i];
        uint32_t address=0;
        if (haveIPs) {
            for (int j=0; j<leases.num; ++j) {
                if (memcmp(sta.mac,leases.sta[j].mac,6)==0) {
                    address=leases.sta[j].ip.addr;
                    break;
                }
            }
        }
        IPAddress ip(address);
        const char* role="Wi-Fi";
        uint16_t color=light;
        if (address) {
            snprintf(line,sizeof(line),"%u.%u.%u.%u",ip[0],ip[1],ip[2],ip[3]);
            for (const auto& source : sources) {
                if (!source.length || source.ip!=ip) continue;
                bool owner=prioritySource==&source;
                role=owner ? "Priorite" : "Art-Net";
                color=owner ? mint : 0x65FF;
                break;
            }
        } else {
            snprintf(line,sizeof(line),"IP ?   %02X:%02X",sta.mac[4],sta.mac[5]);
        }
        band.fillScreen(0x0862);
        band.setTextSize(strlen(line)<=13 ? 2 : 1);
        band.setTextColor(ST77XX_WHITE);
        band.setCursor(3,strlen(line)<=13 ? 2 : 6);
        band.print(line);
        band.setTextSize(1);
        band.setCursor(164,1);
        band.setTextColor(color);
        band.print(role);
        band.setCursor(164,11);
        band.setTextColor(light);
        int rssi=sta.rssi;
        if (rssi<0 && rssi>-127) {
            band.printf("%d dBm",rssi);
            int bars=rssi>=-55 ? 4 : rssi>=-67 ? 3 : rssi>=-75 ? 2 : 1;
            for (int k=0;k<4;k++)
                band.fillRect(216+k*6,15-4*k,4,4+4*k,k<bars ? (bars<3 ? amber : mint) : 0x2945);
        } else band.print("-- dBm");
        display.drawRGBBitmap(0,y,band.getBuffer(),240,20);
    }
    snprintf(line,sizeof(line),"Canal %d     GPIO 35 : diagnostic",WiFi.channel());
    screenRow(115,line,light,1);
}

void updateScreen()
{
    static uint8_t page = 0;
    static bool previous = false, stable = false, redraw = true;
    static uint32_t lastEdge = 0, lastDraw = 0;
    uint32_t now = millis();
    bool down = digitalRead(PAGE_BUTTON) == LOW;
    if (down != previous) { previous = down; lastEdge = now; }
    if (down != stable && now - lastEdge >= 35) {
        stable = down;
        if (down) { page = (page+1)%3; redraw = true; }
    }
    const uint32_t interval = page==2 ? 1000 : 125;
    if (!band.getBuffer() || (!redraw && now-lastDraw<interval)) return;
    if (redraw) display.fillRect(0,20,240,95,0x0862);
    redraw=false;
    lastDraw = now;
    if (page==2) { drawClients(); return; }
    const uint16_t mint = 0x5FF9, light = 0xBDF7, amber = 0xFDC6;
    char line[48];
    snprintf(line,sizeof(line),"POULTRIES / DMX   v%s        U%u", firmwareVersion, ARTNET_UNIVERSE);
    screenRow(0,line,mint,1);
    display.fillCircle(228,10,5,ledState ? amber : 0x2945);
    if (page==1) {
        drawGrid();
        snprintf(line,sizeof(line),"%d spots  TX27 Err%lu %lus",spotCount(),(unsigned long)txErrors.load(),millis()/1000);
        screenRow(115,line,light,1);
    } else {
        IPAddress ip = WiFi.softAPIP();
        snprintf(line,sizeof(line),"AP %u.%u.%u.%u (%u)",ip[0],ip[1],ip[2],ip[3],WiFi.softAPgetStationNum());
        screenRow(22,wifiStarted ? line : "Erreur Wi-Fi",wifiStarted ? ST77XX_WHITE : amber);
        if (prioritySource) {
            ip = prioritySource->ip;
            snprintf(line,sizeof(line),"IP %u.%u.%u.%u",ip[0],ip[1],ip[2],ip[3]);
        } else strcpy(line,"Aucune priorite");
        screenRow(44,line,light);
        snprintf(line,sizeof(line),"Art-Net %5.1f tr/s",receiveRate);
        screenRow(66,udpStarted ? line : "Erreur UDP",receiveRate>0 ? mint : amber);
        snprintf(line,sizeof(line),"DMX     %5.1f tr/s",txRate);
        screenRow(88,txStarted ? line : "Erreur UART",txRate>0 ? mint : amber);
        drawDots();
    }
}

void setup()
{
    beginPanel();
    Serial.begin(115200);
    serialReady = true;
    txStarted = startDmx();

    beginScreen();
    loadDots();
    setLed(false);

    LOG_USB(println());
    LOG_USB(println("========================================"));
    LOG_USB(println(" THE POULTRIES - DMX CONTROLLER"));
    LOG_USB(print(" Firmware "));
    LOG_USB(print(firmwareVersion));
    LOG_USB(println(" - TTGO T-Display"));
    LOG_USB(println("========================================"));

    // Initialisation Wi-Fi
    LOG_USB(println("[INIT] Demarrage du WiFi..."));

    WiFi.mode(WIFI_AP);

    wifiStarted = WiFi.softAP(ssid, password);

    if (wifiStarted)
    {
        LOG_USB(println(
            "[WIFI] Point d'acces initialise"
        ));

        LOG_USB(print("[WIFI] SSID : "));
        LOG_USB(println(ssid));

        LOG_USB(print("[WIFI] Adresse IP : "));
        LOG_USB(println(WiFi.softAPIP()));

        LOG_USB(print("[WIFI] Adresse MAC : "));
        LOG_USB(println(WiFi.softAPmacAddress()));
    }
    else
    {
        LOG_USB(println(
            "[ERROR] Impossible de demarrer le WiFi"
        ));
    }

    configureHttpServer();

    udpStarted = udp.begin(ARTNET_PORT) != 0;

    if (udpStarted)
    {
        LOG_USB(print("[ARTNET] Port UDP : "));
        LOG_USB(println(ARTNET_PORT));

        LOG_USB(println("[ARTNET] ArtPoll actif"));
        LOG_USB(println("[ARTNET] ArtPollReply actif"));
        LOG_USB(println("[ARTNET] ArtDmx actif"));
    }
    else
    {
        LOG_USB(println(
            "[ERROR] Impossible de demarrer Art-Net"
        ));
    }

    LOG_USB(print("[SYSTEM] Nom : "));
    LOG_USB(println(nodeName));

    LOG_USB(print("[SYSTEM] Univers : "));
    LOG_USB(println(ARTNET_UNIVERSE));

    LOG_USB(print("[SYSTEM] RAM libre : "));
    LOG_USB(println(ESP.getFreeHeap()));

    LOG_USB(println("========================================"));

    if (wifiStarted && udpStarted && txStarted)
        LOG_USB(println(" CONTROLEUR PRET !"));
    else
        LOG_USB(println(" ERREUR INITIALISATION !"));

    LOG_USB(println("========================================"));
}

// ======================================================
// BOUCLE PRINCIPALE
// ======================================================

void loop()
{
    updateTelemetry();
    expireSources(millis());
    server.handleClient();

    processArtNet();
    recordStatistics();
    updateMonitor();

    updateLed();
    updateScreen();

    if (serialReady) checkWifiClients();

    if (serialReady) printDiagnostics();

    delay(1);
}
