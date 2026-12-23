# The Poultries DMX

Contrôleurs Wi-Fi Art-Net pour éclairage DMX. Le projet actif est [celui du XIAO ESP32-S3](sketch_dec21c-esp32s3/sketch_dec21c-esp32s3.ino). Les dossiers sketch_dec21a et sketch_dec21b contiennent les versions ESP8266.

## Installation Arduino

1. Copier [wifi_local.h.example](wifi_local.h.example) dans le dossier du sketch choisi et renommer la copie en wifi_local.h.
2. Choisir un mot de passe Wi-Fi unique de 8 à 63 caractères dans cette copie. Git ignore les fichiers wifi_local.h.
3. Ouvrir le fichier .ino dans Arduino IDE. Pour la version S3, sélectionner XIAO_ESP32S3 avec USB CDC On Boot activé (compilation vérifiée avec Espressif 3.3.12).
4. Téléverser, rejoindre le réseau Poultries-DMX, puis ouvrir [la régie locale](http://192.168.4.1/).

## XIAO ESP32-S3 · version 1.7.0

- Réception Art-Net sur le port UDP 6454, univers 0. La dernière source qui modifie les valeurs prend la main.
- Sortie DMX512 sur D6 (GPIO 43) vers DI du MAX485, 40 trames/s ciblées. Validation électrique sur projecteurs à réaliser.
- [Aperçu HTML](sketch_dec21c-esp32s3/Apercu-DMX.html) à ouvrir localement pour voir une simulation.

## Historique des versions

### 1.7.0 — XIAO ESP32-S3

Ajout de l’émission continue des 512 canaux DMX sur D6 et du suivi de la cadence et des erreurs UART dans la régie web. Le contrôleur démarre avec tous les canaux à zéro et conserve les dernières valeurs si le flux Art-Net s’interrompt.
