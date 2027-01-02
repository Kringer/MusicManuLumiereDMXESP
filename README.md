# The Poultries DMX

Les trois sketches actifs sont indépendants. Choisir le fichier du dossier correspondant à la carte. Le projet A et la copie historique de B imbriquée dans le dossier XIAO restent inchangés.

| Carte | Version | Sortie DMX vers DI du MAX485 |
|---|---|---|
| [ESP8266 B](sketch_dec21b/sketch_dec21b.ino) | 1.2.0 | GPIO 2 (TX1) |
| [XIAO ESP32-S3](sketch_dec21c-esp32s3/sketch_dec21c-esp32s3.ino) | 1.15.0 | D6 (GPIO 43) |
| [TTGO T-Display](TTGO_T_Display/TTGO_T_Display.ino) | 1.18.0 | GPIO 27 |

Tous reçoivent Art-Net sur l’univers 0, arbitrent les commandes par IP, transmettent les 512 canaux DMX et proposent la régie web avec CLB5, CLB2.4, RGB et RGBW. Seul le TTGO possède un écran physique. La ligne des pastilles web des autres cartes affiche le plan partagé, indépendant des fiches locales de chaque navigateur. Donner des SSID distincts aux appareils utilisés ensemble.

## Installation Arduino

1. Copier [wifi_local.h.example](wifi_local.h.example) dans le dossier du sketch choisi et renommer la copie en wifi_local.h.
2. Choisir un mot de passe Wi-Fi unique de 8 à 63 caractères dans cette copie. Git ignore les fichiers wifi_local.h.
3. Ouvrir le fichier .ino dans Arduino IDE. Pour la version S3, sélectionner XIAO_ESP32S3 avec USB CDC On Boot activé (compilation vérifiée avec Espressif 3.3.12).
4. Téléverser, rejoindre le réseau Poultries-DMX, puis ouvrir [la régie locale](http://192.168.4.1/).

## ESP8266 B · version 1.2.0

- Installer ESP8266 3.1.2 et ArduinoJson 6.21.5. Le profil de compilation de référence est Generic ESP8266 Module. Adapter le profil et la taille de flash au matériel avant téléversement.
- La sortie série DMX utilise GPIO 2 (UART1) et le moniteur série UART0 à 115200 bauds reste actif. Ne pas forcer GPIO 2 à zéro au démarrage. Sur les cartes où la LED intégrée partage GPIO 2, son activité suit le signal série. Le voyant web reste indépendant.
- Le plan partagé utilise le secteur EEPROM Arduino. La boucle remplit la FIFO entre les traitements réseau. La cible de 40 trames/s peut varier sous charge. Vérifier la cadence, le câblage et les temporisations sur le matériel.

## Voyants de façade facultatifs

Couper l’alimentation avant câblage. Pour chaque LED ordinaire, relier la broche indiquée à une résistance individuelle de 330 Ω ou 470 Ω, puis à l’anode (+). Relier la cathode (−) à GND. Les résistances sont distinctes et la masse est commune. Les deux sketches fonctionnent aussi sans ces LED.

| LED | XIAO ESP32-S3 | TTGO T-Display | Indication |
|---|---|---|---|
| Verte | 3V3 | 3V3 | Présence du 3,3 V, indépendamment du programme |
| Bleue | D0 / GPIO 1 | GPIO 25 | Éteinte si le Wi-Fi a échoué, clignote en attente, fixe dès qu’un appareil est connecté |
| Jaune | D1 / GPIO 2 | GPIO 26 | ArtDmx reçu depuis moins d’une seconde, cinq impulsions en 500 ms à la première trame ou lors de changements |
| Rouge | D3 / GPIO 4 | GPIO 33 | Éteinte en fonctionnement normal, clignotement lent pour échec Wi-Fi ou UDP, rapide pour échec de démarrage DMX ou erreur UART dans les trois dernières secondes |

Au démarrage, la rouge reste allumée pendant l’initialisation puis la bleue et la jaune sont testées successivement pendant 250 ms chacune. La rouge donne priorité aux erreurs DMX. Aucun voyant ne confirme la réception par les projecteurs. La LED intégrée du XIAO et l’écran du TTGO gardent leur fonctionnement. Aucun micro nécessaire.

## Statut du boîtier sur XIAO et TTGO

Les compteurs indiquent les appareils et spots configurés dans ce navigateur, les 512 canaux disponibles et la durée depuis le démarrage. Les compteurs restent visibles dans les trois onglets. **Projecteurs** regroupe la visualisation et la synchronisation des profils. Deux PAR individuels RGB ou RGBW tiennent côte à côte dès 340 pixels de largeur disponible. Les barres de plusieurs spots occupent toute la ligne en dessous de 720 pixels. Un appareil seul garde toute la largeur. Toucher le titre d’un appareil pour replier ou ouvrir sa scène et son tableau RGB ou RGBW. Le bouton moins juste avant le chevron retire le profil local, même quand la carte est repliée. La vignette reprend la couleur du premier spot. Dans **Système**, vérifier le plan enregistré sur le boîtier, le Wi-Fi et les diagnostics Art-Net et DMX. Le nombre de clients Wi-Fi est indépendant du nombre de projecteurs.

### Statistiques sur 1 minute, 1 heure ou 24 heures

Le boîtier échantillonne les valeurs DMX retenues une fois par seconde, même sans navigateur connecté. Enregistrer le plan dans le boîtier avant la répétition. Les spots partageant un gradateur sont regroupés sous son adresse DMX, les autres sont identifiés par leur canal rouge. La durée observée exclut les mesures manquantes. Un appareil est actif si au moins un spot émet une couleur après application de l’intensité simulée. La palette compte chaque spot allumé à chaque mesure, par famille de couleur. Le classement utilise la durée allumée de chaque appareil. La scène est variable quand la famille de couleur ou l’état allumé/éteint change entre deux mesures consécutives. Les effets rapides peuvent échapper à la mesure. Art-Net ne fournit ni nom de scénario ni retour physique des lampes.

Le boîtier conserve en RAM trois historiques circulaires (moins de 32 Kio au total) de 60 secondes, 60 minutes et 288 blocs de cinq minutes, bloc en cours compris. La vue quotidienne couvre donc entre 23 h 55 et 24 h à régime établi. Aucune écriture de statistiques en flash. Les tablettes partagent les mêmes mesures via GET /api/stats?period=60 (ou 3600, 86400). Les trames et erreurs sont calculées par différence entre relevés consécutifs. Fermer ou recharger la page ne réinitialise rien. Un redémarrage ou un changement du plan enregistré efface les statistiques. L’’aperçu HTML sans carte conserve uniquement une simulation locale.

## XIAO ESP32-S3 · version 1.15.0

Dans le statut du boîtier, ouvrir **Appareils Wi-Fi connectés** pour voir les IP connues, le signal en dBm et les barres de réception. La liste se rafraîchit chaque seconde. **Priorité** indique la source qui pilote les lumières, **Art-Net** une autre source récente et **Wi-Fi** les autres appareils. **Tout retirer** puis **Confirmer le retrait** efface les profils de ce navigateur et le plan du XIAO sans modifier la sortie DMX ni le réseau.

- Réception Art-Net sur le port UDP 6454, univers 0. La dernière source qui modifie les valeurs prend la main.
- Sortie DMX512 sur D6 (GPIO 43) vers DI du MAX485, 40 trames/s ciblées. Validation électrique sur projecteurs à réaliser.
- [Aperçu HTML](sketch_dec21c-esp32s3/Apercu-DMX.html) à ouvrir localement pour voir une simulation.

## LilyGo TTGO T-Display V1.1 · version 1.18.0

- Sketch autonome dans TTGO_T_Display. Suivre les étapes Wi-Fi ci-dessus dans ce dossier. Le réseau utilise le même nom que le XIAO. Pour utiliser les deux boîtiers ensemble, donner un SSID distinct à chacun.
- Choisir **LilyGo T-Display** (ESP32 classique, écran ST7789 135 × 240, hors S3) avec Espressif 3.3.12. Installer Adafruit ST7735 and ST7789 Library 1.12.0, Adafruit GFX Library 2.0.1 et Adafruit BusIO 1.17.4.
- Sortie DMX UART1 sur **GPIO 27** vers DI du MAX485. Relier les masses, alimenter le MAX485 en 5 V, mettre DE et /RE au niveau haut et laisser RO déconnecté. Le moniteur série UART0 à 115200 bauds reste activé car le pont USB ne signale pas son ouverture.
- Chaque pression sur GPIO 35 passe du diagnostic à la grille des couleurs, puis aux clients Wi-Fi et revient au diagnostic. Les deux premières vues utilisent le même plan de 0 à 16 spots. La grille affiche les adresses du rouge. Les valeurs sont simulées, sans retour des appareils.
- Sur la page web, **+ Ajouter** puis **Remplacer par 2 CLB2.4 + 2 PAR** prépare les barres en mode 14 canaux aux adresses 001 et 015 et les PAR RGB en 029 et 032. **Afficher sur le TTGO** enregistre ce plan dans le boîtier. Les anciens réglages sont conservés à la mise à jour. La rangée « Écran TTGO » reflète le plan partagé, les fiches détaillées restent locales au navigateur.

**Tout retirer** puis **Confirmer le retrait** vide les profils de ce navigateur et les pastilles du TTGO, même après redémarrage. Le Wi-Fi et la sortie DMX restent inchangés. Pour deux PAR RGB, ajouter les adresses 001 et 004 puis cliquer sur **Afficher sur le TTGO**. Une application peut ensuite remplacer les pastilles via /api/patch.

La troisième page affiche jusqu’à quatre appareils et le canal Wi-Fi. Une fois par seconde, elle consulte les stations associées et les adresses DHCP. Si une IP manque, les deux derniers octets de l’adresse MAC permettent de distinguer les appareils. Le signal est indiqué en dBm et par des barres. « Priorite » désigne la source qui a la main, « Art-Net » une autre source ArtDmx vue depuis moins de 15 secondes et « Wi-Fi » un appareil sans source identifiée. Ces indications ne permettent pas de reconnaître le rôle Android. Aucun contenu échangé entre clients n’est lu.

## Synchroniser une application Art-Net avec les trois cartes

Dans la page web, le bouton **+ Ajouter** propose le préréglage des dix spots. Valider avec **Enregistrer sur le boîtier** (ou **Afficher sur le TTGO**). Sans configuration enregistrée, le plan initial utilise deux CLB2.4 aux adresses 001 et 015 et deux PAR RGB aux adresses 029 et 032.

Envoyer un POST JSON (Content-Type application/json) à http://192.168.4.1/api/patch à la sélection du scénario, uniquement si le plan change. Exemple complet dans [patch-10.json](TTGO_T_Display/patch-10.json). GET à la même adresse renvoie le plan actif. Le dernier envoi valide est mémorisé après redémarrage, indépendamment de la priorité Art-Net. Ce réglage ne pilote aucun canal et ne modifie pas les trames UDP.

Format minimal pour un spot : `{"universe":0,"spots":[{"r":2,"g":3,"b":4,"dimmer":1}]}`. Numéros absolus de 1 à 512, r/g/b obligatoires, w et dimmer facultatifs (0 si absents). Ordre du tableau conservé, gradateur partageable entre spots. Maximum 16, liste vide pour masquer les pastilles. Réponse 200 avec le plan, 400 si invalide, 413 au-delà de 2048 octets. Utiliser uniquement les champs numériques décrits, sans chaînes échappées. La régie manuelle reste disponible sans modification de l’application.
- Validation de l’écran, du bouton et du signal DMX sur matériel à effectuer.

## Archives et historique des versions

- [Avant alignement](https://github.com/Kringer/MusicManuLumiereDMXESP/tree/archive/avant-alignement-7a76db7) — ESP8266 B 1.1.0, XIAO 1.7.0, TTGO 1.10.0.
- Les archives Git excluent les mots de passe. Conserver une copie privée de wifi_local.h pour chaque carte.

### 1.18.0 TTGO et 1.15.0 XIAO

Ajout des voyants de façade Wi-Fi, activité Art-Net et diagnostic avec test au démarrage.

### 1.17.0 TTGO et 1.14.0 XIAO

Collecte autonome des statistiques DMX en mémoire circulaire sur les deux cartes, même sans page ouverte.

### 1.16.0 TTGO et 1.13.0 XIAO

Ajout de la vue 24 h avec résumés par minute en mémoire circulaire dans le navigateur.

### 1.15.0 TTGO et 1.12.0 XIAO

Onglet Statistiques avec historique glissant local, palette, classement des projecteurs et compteurs de trafic.

### 1.14.3 TTGO et 1.11.3 XIAO

Déplacement du bouton de retrait dans le titre des projecteurs pour gagner de la place sous les tableaux des PAR.

### 1.14.2 TTGO et 1.11.2 XIAO

Icônes intégrées aux onglets Projecteurs et Système et aux boutons de synchronisation, de retrait individuel et de retrait groupé. Les libellés restent visibles et les icônes fonctionnent sans Internet.

### 1.14.1 TTGO et 1.11.1 XIAO

Cartes compactes pour les PAR individuels et icônes des quatre compteurs visibles aussi sur petit écran.

### 1.14.0 TTGO et 1.11.0 XIAO

Onglets Projecteurs et Système avec compteurs communs. Affichage des projecteurs sur deux colonnes lorsque la largeur le permet, avec des cartes repliables indépendamment.

### 1.13.0 TTGO et 1.10.0 XIAO

Tableau de bord sombre avec compteurs, cartes de projecteurs repliables, valeurs RGB et RGBW en couleur, diagnostics regroupés et aperçu local interactif.

### 1.9.0 — XIAO ESP32-S3

Liste des clients Wi-Fi avec signal et activité Art-Net dans la page web, et retrait groupé des projecteurs avec confirmation.

### 1.12.0 — LilyGo TTGO T-Display

Retrait en une opération de tous les profils locaux et des pastilles du TTGO, avec confirmation. Le diagnostic indique « 0 spot » quand le plan est vide.

### 1.11.0 — LilyGo TTGO T-Display

Nouvelle troisième vue des clients Wi-Fi avec IP, signal et activité Art-Net. Le bouton GPIO 35 parcourt les trois vues.

### 1.8.0 XIAO et 1.2.0 ESP8266 B

Alignement sur les profils web, le préréglage de dix spots et l’API de configuration du TTGO 1.10.0. Ajout sur B de l’arbitrage entre huit sources, des diagnostics web et série et de la sortie DMX continue. Aucune modification du sketch TTGO.


### 1.10.0 — LilyGo TTGO T-Display

Deux vues dynamiques, 16 spots maximum, profil CLB2.4 et synchronisation des canaux RGB, blanc et gradateur par HTTP.

### 1.9.0 — LilyGo TTGO T-Display

Ajout de huit pastilles au maximum en bas des diagnostics. La sélection des profils se fait depuis la page web du TTGO et reste enregistrée dans sa mémoire.

### 1.8.0 — LilyGo TTGO T-Display

Nouvelle variante dérivée du XIAO 1.7.0 avec écran de diagnostic, aperçu des huit spots et sortie DMX sur GPIO 27. Le sketch XIAO conserve sa version.

### 1.7.0 — XIAO ESP32-S3

Ajout de l’émission continue des 512 canaux DMX sur D6 et du suivi de la cadence et des erreurs UART dans la régie web. Le contrôleur démarre avec tous les canaux à zéro et conserve les dernières valeurs si le flux Art-Net s’interrompt.
