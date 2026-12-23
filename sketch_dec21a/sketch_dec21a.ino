#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <WiFiUdp.h>

// ======================================================
// CONFIGURATION
// ======================================================

const char* ssid = "Poultries-DMX";
#include "wifi_local.h"

const uint16_t ARTNET_PORT = 6454;
const unsigned long DIAGNOSTIC_INTERVAL = 5000;

// ======================================================
// SERVEURS ET VARIABLES
// ======================================================

ESP8266WebServer server(80);
WiFiUDP udp;

uint8_t packetBuffer[600];
uint8_t dmxData[512] = {0};

unsigned long packetCount = 0;
unsigned long lastPacketTime = 0;
unsigned long lastLedUpdate = 0;
unsigned long lastDiagnosticUpdate = 0;

int previousClients = 0;

bool ledState = false;
bool wifiStarted = false;
bool udpStarted = false;

// ======================================================
// GESTION DE LA LED
// ======================================================

// LOW = allumee, HIGH = eteinte
void setLed(bool enabled)
{
    ledState = enabled;

    digitalWrite(
        LED_BUILTIN,
        enabled ? LOW : HIGH
    );
}

void updateLed()
{
    unsigned long now = millis();

    bool clientConnected =
        WiFi.softAPgetStationNum() > 0;

    bool artNetActive =
        packetCount > 0 &&
        (now - lastPacketTime < 1000);

    unsigned long interval;

    if (!wifiStarted || !udpStarted)
    {
        // Erreur : clignotement tres rapide
        interval = 50;
    }
    else if (artNetActive)
    {
        // Reception Art-Net
        interval = 100;
    }
    else if (clientConnected)
    {
        // Client Wi-Fi connecte
        setLed(true);
        lastLedUpdate = now;
        return;
    }
    else
    {
        // En attente de connexion
        interval = 1000;
    }

    if (now - lastLedUpdate >= interval)
    {
        setLed(!ledState);
        lastLedUpdate = now;
    }
}

// ======================================================
// SURVEILLANCE DES CLIENTS WIFI
// ======================================================

void checkWifiClients()
{
    int clients = WiFi.softAPgetStationNum();

    if (clients == previousClients)
        return;

    if (clients > previousClients)
    {
        Serial.println();
        Serial.println("[WIFI] Nouveau client connecte");
    }
    else
    {
        Serial.println();
        Serial.println("[WIFI] Client deconnecte");
    }

    Serial.print("[WIFI] Nombre de clients : ");
    Serial.println(clients);

    previousClients = clients;
}

// ======================================================
// DIAGNOSTICS PERIODIQUES
// ======================================================

void printDiagnostics()
{
    unsigned long now = millis();

    if (now - lastDiagnosticUpdate < DIAGNOSTIC_INTERVAL)
        return;

    lastDiagnosticUpdate = now;

    Serial.print("[STATUS] Uptime : ");
    Serial.print(now / 1000);
    Serial.print("s");

    Serial.print(" | WiFi : ");
    Serial.print(wifiStarted ? "OK" : "ERROR");

    Serial.print(" | Clients : ");
    Serial.print(WiFi.softAPgetStationNum());

    Serial.print(" | ArtNet packets : ");
    Serial.print(packetCount);

    Serial.print(" | RAM libre : ");
    Serial.print(ESP.getFreeHeap());
    Serial.print(" octets");

    Serial.print(" | ArtNet actif : ");

    bool artNetActive =
        packetCount > 0 &&
        (now - lastPacketTime < 1000);

    Serial.println(artNetActive ? "OUI" : "NON");
}

// ======================================================
// SERVEUR HTTP
// ======================================================

void configureHttpServer()
{
    server.on("/", []()
    {
        Serial.println("[HTTP] GET /");

        server.send(
            200,
            "text/plain",
            "The Poultries - Art-Net Controller OK"
        );
    });

    server.on("/status", []()
    {
        Serial.println("[HTTP] GET /status");

        String json = "{";

        json += "\"name\":\"Poultries-DMX\",";
        json += "\"version\":\"1.0.0\",";
        json += "\"protocol\":\"Art-Net\",";
        json += "\"port\":6454,";

        json += "\"ip\":\"";
        json += WiFi.softAPIP().toString();
        json += "\",";

        json += "\"clients\":";
        json += String(WiFi.softAPgetStationNum());

        json += ",\"packets\":";
        json += String(packetCount);

        json += ",\"uptimeSeconds\":";
        json += String(millis() / 1000);

        json += ",\"freeHeap\":";
        json += String(ESP.getFreeHeap());

        json += ",\"artNetActive\":";

        bool artNetActive =
            packetCount > 0 &&
            (millis() - lastPacketTime < 1000);

        json += (artNetActive ? "true" : "false");

        json += ",\"dmxOutput\":false";

        json += "}";

        server.send(
            200,
            "application/json",
            json
        );
    });

    server.onNotFound([]()
    {
        Serial.print("[HTTP] Page inconnue : ");
        Serial.println(server.uri());

        server.send(
            404,
            "text/plain",
            "Not found"
        );
    });

    server.begin();

    Serial.println("[HTTP] Serveur HTTP actif");
}

// ======================================================
// RECEPTION ART-NET
// ======================================================

void processArtNet()
{
    int packetSize = udp.parsePacket();

    if (packetSize <= 0)
        return;

    int len = udp.read(
        packetBuffer,
        sizeof(packetBuffer)
    );

    if (len < 18)
        return;

    // Verification de la signature Art-Net
    if (memcmp(packetBuffer, "Art-Net\0", 8) != 0)
        return;

    uint16_t opcode =
        packetBuffer[8] |
        (packetBuffer[9] << 8);

    // Pour le moment, seules les trames ArtDmx
    // sont traitees.
    if (opcode != 0x5000)
        return;

    uint16_t universe =
        packetBuffer[14] |
        ((packetBuffer[15] & 0x7F) << 8);

    uint16_t dmxLength =
        (packetBuffer[16] << 8) |
        packetBuffer[17];

    if (dmxLength < 2 ||
        dmxLength > 512 ||
        dmxLength % 2 != 0 ||
        len < 18 + dmxLength)
    {
        Serial.println("[ARTNET] Trame DMX invalide");
        return;
    }

    memcpy(
        dmxData,
        packetBuffer + 18,
        dmxLength
    );

    packetCount++;
    lastPacketTime = millis();

    // Limitation des logs pour ne pas saturer
    // le moniteur serie.
    static unsigned long lastArtNetLog = 0;

    if (packetCount == 1 ||
        millis() - lastArtNetLog >= 500)
    {
        lastArtNetLog = millis();

        Serial.print("[ARTNET] Trame #");
        Serial.print(packetCount);

        Serial.print(" | Source : ");
        Serial.print(udp.remoteIP());

        Serial.print(" | Univers : ");
        Serial.print(universe);

        Serial.print(" | Canaux : ");
        Serial.print(dmxLength);

        Serial.print(" | Valeurs : ");

        for (int i = 0; i < min((int)dmxLength, 8); i++)
        {
            Serial.print(dmxData[i]);
            Serial.print(" ");
        }

        Serial.println();
    }
}

// ======================================================
// INITIALISATION
// ======================================================

void setup()
{
    Serial.begin(115200);

    pinMode(LED_BUILTIN, OUTPUT);
    setLed(false);

    Serial.println();
    Serial.println("========================================");
    Serial.println(" THE POULTRIES - DMX CONTROLLER");
    Serial.println(" Firmware 1.0.0 - ESP8266");
    Serial.println("========================================");

    // Trois clignotements au demarrage
    for (int i = 0; i < 3; i++)
    {
        setLed(true);
        delay(150);

        setLed(false);
        delay(150);
    }

    // Initialisation du Wi-Fi
    Serial.println("[INIT] Demarrage du WiFi...");

    WiFi.mode(WIFI_AP);

    wifiStarted = WiFi.softAP(ssid, password);

    if (wifiStarted)
    {
        Serial.println("[WIFI] Point d'acces initialise");

        Serial.print("[WIFI] SSID : ");
        Serial.println(ssid);

        Serial.print("[WIFI] Adresse IP : ");
        Serial.println(WiFi.softAPIP());

        Serial.print("[WIFI] Adresse MAC : ");
        Serial.println(WiFi.softAPmacAddress());
    }
    else
    {
        Serial.println("[ERROR] Impossible de demarrer le WiFi");
    }

    // Initialisation du serveur HTTP
    configureHttpServer();

    // Initialisation Art-Net
    udpStarted = udp.begin(ARTNET_PORT) != 0;

    if (udpStarted)
    {
        Serial.print("[ARTNET] Serveur UDP actif sur le port ");
        Serial.println(ARTNET_PORT);
    }
    else
    {
        Serial.println("[ERROR] Impossible de demarrer Art-Net");
    }

    Serial.print("[SYSTEM] RAM libre : ");
    Serial.print(ESP.getFreeHeap());
    Serial.println(" octets");

    Serial.println("========================================");

    if (wifiStarted && udpStarted)
    {
        Serial.println(" CONTROLEUR PRET !");
    }
    else
    {
        Serial.println(" ERREUR INITIALISATION !");
    }

    Serial.println("========================================");
    Serial.println();
}

// ======================================================
// BOUCLE PRINCIPALE
// ======================================================

void loop()
{
    server.handleClient();

    processArtNet();

    updateLed();

    checkWifiClients();

    printDiagnostics();

    yield();
}