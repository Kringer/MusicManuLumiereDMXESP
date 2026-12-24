# The Poultries DMX

Contrôleurs Wi-Fi Art-Net pour éclairage DMX. La version [LilyGo TTGO T-Display](TTGO_T_Display/TTGO_T_Display.ino) est indépendante de [celle du XIAO ESP32-S3](sketch_dec21c-esp32s3/sketch_dec21c-esp32s3.ino). Les dossiers sketch_dec21a et sketch_dec21b contiennent les versions ESP8266.

## Installation Arduino

1. Copier [wifi_local.h.example](wifi_local.h.example) dans le dossier du sketch choisi et renommer la copie en wifi_local.h.
2. Choisir un mot de passe Wi-Fi unique de 8 à 63 caractères dans cette copie. Git ignore les fichiers wifi_local.h.
3. Ouvrir le fichier .ino dans Arduino IDE. Pour la version S3, sélectionner XIAO_ESP32S3 avec USB CDC On Boot activé (compilation vérifiée avec Espressif 3.3.12).
4. Téléverser, rejoindre le réseau Poultries-DMX, puis ouvrir [la régie locale](http://192.168.4.1/).

## XIAO ESP32-S3 · version 1.7.0

- Réception Art-Net sur le port UDP 6454, univers 0. La dernière source qui modifie les valeurs prend la main.
- Sortie DMX512 sur D6 (GPIO 43) vers DI du MAX485, 40 trames/s ciblées. Validation électrique sur projecteurs à réaliser.
- [Aperçu HTML](sketch_dec21c-esp32s3/Apercu-DMX.html) à ouvrir localement pour voir une simulation.

## LilyGo TTGO T-Display V1.1 · version 1.9.0

- Sketch autonome dans TTGO_T_Display. Suivre les étapes Wi-Fi ci-dessus dans ce dossier. Le réseau utilise le même nom que le XIAO. Pour utiliser les deux boîtiers ensemble, donner un SSID distinct à chacun.
- Choisir **LilyGo T-Display** (ESP32 classique, écran ST7789 135 × 240, hors S3) avec Espressif 3.3.12. Installer Adafruit ST7735 and ST7789 Library 1.12.0, Adafruit GFX Library 2.0.1 et Adafruit BusIO 1.17.4.
- Sortie DMX UART1 sur **GPIO 27** vers DI du MAX485. Relier les masses, alimenter le MAX485 en 5 V, mettre DE et /RE au niveau haut et laisser RO déconnecté. Le moniteur série UART0 à 115200 bauds reste activé car le pont USB ne signale pas son ouverture.
- Écran principal avec IP du point d’accès, nombre de clients entre parenthèses, IP prioritaire, cadences de réception et émission. La ligne du bas affiche jusqu’à huit pastilles dans l’ordre des adresses DMX, par défaut les six spots de la CLB5 puis les deux PAR. Le point orange reprend le témoin d’activité.
- Appuyer sur le bouton GPIO 35 pour alterner avec l’aperçu fixe de la CLB5 en 001 et des PAR RGB en 027 et 030. Cette deuxième vue fixe indique aussi les erreurs UART et la durée en secondes. Dans la régie web, ajouter ou retirer des profils puis appuyer sur **Afficher sur le TTGO** pour mémoriser les pastilles de la première vue, même après redémarrage. Chaque CLB5 compte pour six spots, chaque PAR RGB ou RGBW pour un. Une liste vide masque les pastilles. Le dernier envoi manuel remplace la sélection du boîtier sans modifier les valeurs DMX. Les deux vues affichent des valeurs calculées, sans retour des projecteurs.
- Validation de l’écran, du bouton et du signal DMX sur matériel à effectuer.

## Historique des versions

### 1.9.0 — LilyGo TTGO T-Display

Ajout de huit pastilles au maximum en bas des diagnostics. La sélection des profils se fait depuis la page web du TTGO et reste enregistrée dans sa mémoire.

### 1.8.0 — LilyGo TTGO T-Display

Nouvelle variante dérivée du XIAO 1.7.0 avec écran de diagnostic, aperçu des huit spots et sortie DMX sur GPIO 27. Le sketch XIAO conserve sa version.

### 1.7.0 — XIAO ESP32-S3

Ajout de l’émission continue des 512 canaux DMX sur D6 et du suivi de la cadence et des erreurs UART dans la régie web. Le contrôleur démarre avec tous les canaux à zéro et conserve les dernières valeurs si le flux Art-Net s’interrompt.
