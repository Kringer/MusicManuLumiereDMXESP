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

## LilyGo TTGO T-Display V1.1 · version 1.10.0

- Sketch autonome dans TTGO_T_Display. Suivre les étapes Wi-Fi ci-dessus dans ce dossier. Le réseau utilise le même nom que le XIAO. Pour utiliser les deux boîtiers ensemble, donner un SSID distinct à chacun.
- Choisir **LilyGo T-Display** (ESP32 classique, écran ST7789 135 × 240, hors S3) avec Espressif 3.3.12. Installer Adafruit ST7735 and ST7789 Library 1.12.0, Adafruit GFX Library 2.0.1 et Adafruit BusIO 1.17.4.
- Sortie DMX UART1 sur **GPIO 27** vers DI du MAX485. Relier les masses, alimenter le MAX485 en 5 V, mettre DE et /RE au niveau haut et laisser RO déconnecté. Le moniteur série UART0 à 115200 bauds reste activé car le pont USB ne signale pas son ouverture.
- Les deux vues affichent le même plan de 0 à 16 spots. GPIO 35 bascule entre les diagnostics et la grille des couleurs avec adresse du rouge. Les valeurs sont simulées, sans retour des appareils.
- Sur la page web, **+ Ajouter** puis **Remplacer par 2 CLB2.4 + 2 PAR** prépare les barres en mode 14 canaux aux adresses 001 et 015 et les PAR RGB en 029 et 032. **Afficher sur le TTGO** enregistre ce plan dans le boîtier. Les anciens réglages sont conservés à la mise à jour. La rangée « Écran TTGO » reflète le plan partagé, les fiches détaillées restent locales au navigateur.

### Synchroniser une application Art-Net

Envoyer un POST JSON (Content-Type application/json) à http://192.168.4.1/api/patch à la sélection du scénario, uniquement si le plan change. Exemple complet dans [patch-10.json](TTGO_T_Display/patch-10.json). GET à la même adresse renvoie le plan actif. Le dernier envoi valide est mémorisé après redémarrage, indépendamment de la priorité Art-Net. Ce réglage ne pilote aucun canal et ne modifie pas les trames UDP.

Format minimal pour un spot : `{"universe":0,"spots":[{"r":2,"g":3,"b":4,"dimmer":1}]}`. Numéros absolus de 1 à 512, r/g/b obligatoires, w et dimmer facultatifs (0 si absents). Ordre du tableau conservé, gradateur partageable entre spots. Maximum 16, liste vide pour masquer les pastilles. Réponse 200 avec le plan, 400 si invalide, 413 au-delà de 2048 octets. Utiliser uniquement les champs numériques décrits, sans chaînes échappées. La régie manuelle reste disponible sans modification de l’application.
- Validation de l’écran, du bouton et du signal DMX sur matériel à effectuer.

## Historique des versions

### 1.10.0 — LilyGo TTGO T-Display

Deux vues dynamiques, 16 spots maximum, profil CLB2.4 et synchronisation des canaux RGB, blanc et gradateur par HTTP.

### 1.9.0 — LilyGo TTGO T-Display

Ajout de huit pastilles au maximum en bas des diagnostics. La sélection des profils se fait depuis la page web du TTGO et reste enregistrée dans sa mémoire.

### 1.8.0 — LilyGo TTGO T-Display

Nouvelle variante dérivée du XIAO 1.7.0 avec écran de diagnostic, aperçu des huit spots et sortie DMX sur GPIO 27. Le sketch XIAO conserve sa version.

### 1.7.0 — XIAO ESP32-S3

Ajout de l’émission continue des 512 canaux DMX sur D6 et du suivi de la cadence et des erreurs UART dans la régie web. Le contrôleur démarre avec tous les canaux à zéro et conserve les dernières valeurs si le flux Art-Net s’interrompt.
