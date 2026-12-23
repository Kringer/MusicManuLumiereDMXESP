#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <WiFiUdp.h>

// ======================================================
// CONFIGURATION
// ======================================================

const char* ssid = "Poultries-DMX";
#include "wifi_local.h"

const char* nodeName = "Poultries-DMX-01";
const char* nodeLongName = "The Poultries - Wireless DMX Controller";
const char* firmwareVersion = "1.1.0";

const uint16_t ARTNET_PORT = 6454;
const uint16_t ARTNET_UNIVERSE = 0;

const uint16_t OP_ARTPOLL = 0x2000;
const uint16_t OP_ARTPOLLREPLY = 0x2100;
const uint16_t OP_ARTDMX = 0x5000;

const unsigned long DIAGNOSTIC_INTERVAL = 5000;

// ======================================================
// SERVEURS ET VARIABLES
// ======================================================

ESP8266WebServer server(80);
WiFiUDP udp;

uint8_t packetBuffer[600];
uint8_t dmxData[512] = {0};

unsigned long packetCount = 0;
unsigned long pollCount = 0;
unsigned long pollReplyCount = 0;
unsigned long lastPacketTime = 0;
unsigned long lastLedUpdate = 0;
unsigned long lastDiagnosticUpdate = 0;
unsigned long lastDiscoveryTime = 0;

int previousClients = 0;

bool ledState = false;
bool wifiStarted = false;
bool udpStarted = false;

// ======================================================
// GESTION DE LA LED
// ======================================================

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

    bool discoveryActive =
        pollCount > 0 &&
        (now - lastDiscoveryTime < 1000);

    unsigned long interval;

    if (!wifiStarted || !udpStarted)
    {
        interval = 50;
    }
    else if (artNetActive || discoveryActive)
    {
        interval = 100;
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

    Serial.println();

    if (clients > previousClients)
        Serial.println("[WIFI] Nouveau client connecte");
    else
        Serial.println("[WIFI] Client deconnecte");

    Serial.print("[WIFI] Nombre de clients : ");
    Serial.println(clients);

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

    Serial.print("[STATUS] Uptime : ");
    Serial.print(now / 1000);
    Serial.print("s");

    Serial.print(" | WiFi : ");
    Serial.print(wifiStarted ? "OK" : "ERROR");

    Serial.print(" | Clients : ");
    Serial.print(WiFi.softAPgetStationNum());

    Serial.print(" | DMX packets : ");
    Serial.print(packetCount);

    Serial.print(" | Poll : ");
    Serial.print(pollCount);

    Serial.print(" | Reply : ");
    Serial.print(pollReplyCount);

    Serial.print(" | RAM : ");
    Serial.print(ESP.getFreeHeap());

    Serial.print(" | ArtNet actif : ");

    bool active =
        packetCount > 0 &&
        (now - lastPacketTime < 1000);

    Serial.println(active ? "OUI" : "NON");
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
    reply[17] = 0x01;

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

    // GoodOutput : donnees Art-Net recues
    // Ne signifie pas encore une sortie physique DMX.
    reply[182] = 0x00;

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

        Serial.print("[ARTNET] ArtPollReply envoye vers ");
        Serial.println(destination);

        Serial.print("[ARTNET] Nom : ");
        Serial.println(nodeName);

        Serial.print("[ARTNET] Univers : ");
        Serial.println(ARTNET_UNIVERSE);
    }
    else
    {
        Serial.println(
            "[ERROR] Echec envoi ArtPollReply"
        );
    }
}

// ======================================================
// ART-NET : RECEPTION ARTPOLL
// ======================================================

void processArtPoll(IPAddress source)
{
    pollCount++;
    lastDiscoveryTime = millis();

    Serial.println();

    Serial.print("[ARTNET] ArtPoll #");
    Serial.print(pollCount);

    Serial.print(" recu depuis ");
    Serial.println(source);

    sendArtPollReply(source);
}

// ======================================================
// ART-NET : RECEPTION ARTDMX
// ======================================================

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
        Serial.println(
            "[ARTNET] Trame DMX invalide"
        );

        return;
    }

    memcpy(
        dmxData,
        packetBuffer + 18,
        dmxLength
    );

    packetCount++;
    lastPacketTime = millis();

    static unsigned long lastArtNetLog = 0;

    if (packetCount == 1 ||
        millis() - lastArtNetLog >= 500)
    {
        lastArtNetLog = millis();

        Serial.print("[ARTNET] Trame #");
        Serial.print(packetCount);

        Serial.print(" | Source : ");
        Serial.print(source);

        Serial.print(" | Univers : ");
        Serial.print(universe);

        Serial.print(" | Canaux : ");
        Serial.print(dmxLength);

        Serial.print(" | Valeurs : ");

        for (int i = 0;
             i < min((int)dmxLength, 8);
             i++)
        {
            Serial.print(dmxData[i]);
            Serial.print(" ");
        }

        Serial.println();
    }
}

// ======================================================
// ART-NET : TRAITEMENT DES PAQUETS
// ======================================================

void processArtNet()
{
    int packetSize = udp.parsePacket();

    if (packetSize <= 0)
        return;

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

            Serial.print(
                "[ARTNET] OpCode non gere : 0x"
            );

            Serial.println(opcode, HEX);

            break;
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
    Serial.println(" Firmware 1.1.0 - ESP8266");
    Serial.println("========================================");

    // Trois clignotements au demarrage
    for (int i = 0; i < 3; i++)
    {
        setLed(true);
        delay(150);

        setLed(false);
        delay(150);
    }

    // Initialisation Wi-Fi
    Serial.println("[INIT] Demarrage du WiFi...");

    WiFi.mode(WIFI_AP);

    wifiStarted = WiFi.softAP(ssid, password);

    if (wifiStarted)
    {
        Serial.println(
            "[WIFI] Point d'acces initialise"
        );

        Serial.print("[WIFI] SSID : ");
        Serial.println(ssid);

        Serial.print("[WIFI] Adresse IP : ");
        Serial.println(WiFi.softAPIP());

        Serial.print("[WIFI] Adresse MAC : ");
        Serial.println(WiFi.softAPmacAddress());
    }
    else
    {
        Serial.println(
            "[ERROR] Impossible de demarrer le WiFi"
        );
    }

    configureHttpServer();

    udpStarted = udp.begin(ARTNET_PORT) != 0;

    if (udpStarted)
    {
        Serial.print("[ARTNET] Port UDP : ");
        Serial.println(ARTNET_PORT);

        Serial.println("[ARTNET] ArtPoll actif");
        Serial.println("[ARTNET] ArtPollReply actif");
        Serial.println("[ARTNET] ArtDmx actif");
    }
    else
    {
        Serial.println(
            "[ERROR] Impossible de demarrer Art-Net"
        );
    }

    Serial.print("[SYSTEM] Nom : ");
    Serial.println(nodeName);

    Serial.print("[SYSTEM] Univers : ");
    Serial.println(ARTNET_UNIVERSE);

    Serial.print("[SYSTEM] RAM libre : ");
    Serial.println(ESP.getFreeHeap());

    Serial.println("========================================");

    if (wifiStarted && udpStarted)
        Serial.println(" CONTROLEUR PRET !");
    else
        Serial.println(" ERREUR INITIALISATION !");

    Serial.println("========================================");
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