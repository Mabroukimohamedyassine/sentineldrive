---
title: "SentinelDrive — Boîtier intelligent de sécurité et de télématique pour véhicule"
subtitle: "Mini-projet Smart Devices — RT3, INSAT, 2026-2027"
authors: "Mohamed Yassine Mabrouki · Talel Boussetta · Yosr Dhouib · Rayen Bchir"
---

# Résumé

**SentinelDrive** est un *smart device* embarqué dans un véhicule, construit autour d'un **ESP32-S3 (N16R8)**. Il surveille en permanence l'habitacle et la conduite (choc, freinage brusque, monoxyde de carbone, enfant ou animal oublié dans un véhicule chaud, intrusion, obstacle au stationnement), réagit **localement** (buzzer, LED RGB, ventilation, feux) et publie ses données sur **MQTT**. Un tableau de bord web permet de consulter les mesures en direct et l'**historique horodaté stocké en Flash**, d'envoyer des commandes et de **modifier la configuration à distance** (persistée en NVS).

Le projet va au-delà du cahier des charges :

- **IA embarquée** : le modèle **YOLO11n** (quantifié int8, ESP-DL) détecte une *commande* à partir d'une image stockée en Flash, par exemple un panneau STOP qui déclenche l'alarme.
- **Vision par ordinateur avancée** en périphérie (*edge*) : alerte de collision avec suivi d'objets, distance et temps-avant-collision, détection de voie, et détection de somnolence du conducteur (PERCLOS, orientation de la tête).
- **Moteur de fusion** qui calcule un indice de risque de 0 à 100.
- **Commande vocale Alexa**.
- **Jumeau numérique** et **simulation Wokwi** du circuit.
- **Déploiement cloud sur AWS** (HTTPS, broker MQTT authentifié).

Le code source complet est public : <https://github.com/Mabroukimohamedyassine/sentineldrive>.

**Mots-clés :** ESP32-S3, ESP-IDF, MQTT, NVS/SPIFFS, deep sleep, YOLO11n, ESP-DL, OpenCV, ByteTrack, PERCLOS, AWS EC2, Wokwi.

# Sommaire

[TOC]

---

# Le projet en une page

**En une phrase :** SentinelDrive est un boîtier placé dans la voiture qui **mesure** (capteurs), **décide** (ESP32-S3), **réagit sur place** (buzzer, LED, ventilateur, feux) et **prévient à distance** (MQTT vers un tableau de bord web).

```mermaid
flowchart LR
  S["Capteurs<br/>choc · température · CO<br/>présence · distance · GPS"] --> E["ESP32-S3<br/>compare aux seuils<br/>enregistre en Flash"]
  E --> A["Actionneurs<br/>buzzer · LED RGB<br/>ventilateur · feux"]
  E <-- "MQTT sur Wi-Fi<br/>mesures, alertes / commandes" --> B[("Broker MQTT<br/>AWS")]
  B <-- "WebSocket (HTTPS)" --> D["Tableau de bord web<br/>PC / téléphone"]
  C["Caméras + PC (edge)<br/>somnolence · collision"] -- MQTT --> B
```

**Exemple de bout en bout : un enfant oublié dans la voiture.**

1. Le contact est coupé : l'optocoupleur sur la ligne ACC passe à 0, l'ESP32 sait que le moteur est arrêté.
2. Le capteur PIR détecte une présence dans l'habitacle.
3. Le DHT22 mesure une température supérieure au seuil `heat_c` (35 °C par défaut).
4. L'ESP32 déclenche **immédiatement** le buzzer et le ventilateur, sans attendre le réseau.
5. Il publie ensuite l'événement `HEATSTROKE_RISK` (gravité 3) sur MQTT avec une QoS 1 (livraison garantie).
6. Le tableau de bord affiche l'alerte. Le parent peut, à distance, modifier le seuil ; la nouvelle valeur est enregistrée en Flash (NVS) et survit à un redémarrage.

Les autres situations (choc, CO, vol, stationnement) suivent exactement le même schéma : **capteur → seuil → action locale → message MQTT**.

## Correspondance avec le cahier des charges

| Exigence | Section | Fichiers | État au 2 décembre 2026 |
|---|---|---|---|
| Acquisition et traitement des capteurs | §4 | `sensors.c`, `events.c` | compilé ; validé en simulation Wokwi |
| Flash : paramètres et historique horodaté | §5 | `storage.c` | compilé ; validé sous Wokwi (anneau NVS) |
| Accès distant : temps réel, historique, configuration | §6 | `net.c`, `dashboard/` | validé sous Wokwi et sur le cloud AWS |
| Optimisation de l'énergie | §7 | `power.c` | compilé ; mesures de courant à faire sur carte |
| A. Assistant vocal Alexa | §6.3 | `edge/alexa_bridge.py` | auto-test réussi ; test avec un Echo réel à faire |
| B. Plateforme matérielle | §2.2 | `docs/hardware.md` | câblage défini et simulé ; montage réel en cours |
| C. VS Code + ESP-IDF / CMake | §10 | `firmware/` | compilation ESP-IDF v5.4.1 validée en intégration continue |
| D. YOLO nano sur une image stockée en Flash | §8 | `ai_cmd.cpp`, `command_ai.py` | binaire généré ; même modèle validé sur PC et dans le cloud ; exécution sur carte à faire |

**Ce qui est réel et ce qui est simulé.** Le firmware ESP-IDF compile et a été validé sous Wokwi. Le « jumeau numérique » Python reproduit exactement le comportement MQTT de la carte : c'est lui qui alimente la démonstration en ligne. Comme tous les éléments partagent le même contrat MQTT, la carte réelle prend la place du jumeau sans rien changer au tableau de bord.

---

# 1. Besoins et public cible

## 1.1 Problématique

| Risque | Constat | Ce que fait SentinelDrive |
|---|---|---|
| Enfant / animal oublié dans un véhicule | Même par temps doux, l'habitacle fermé gagne en moyenne ≈ 22 °C en une heure, dont 80 % dans les 30 premières minutes [McLaren et al., 2005]. Un enfant y est exposé au coup de chaleur. | Présence (PIR) + moteur coupé + température > seuil : alarme, ventilation, alerte à distance. |
| Intoxication au CO | Fuite d'échappement, moteur tournant à l'arrêt dans un garage. | Capteur MQ-7 : ventilation + alarme + événement critique. |
| Accident | Le délai d'alerte des secours conditionne la survie. | Détection de choc (> 3 g) et notification avec position GPS. |
| Somnolence / distraction | Cause majeure d'accidents graves sur autoroute. | Caméra conducteur : PERCLOS, regard détourné, téléphone, puis alerte sonore. |
| Collision avant / sortie de voie | Distance de sécurité insuffisante. | Dashcam : détection, suivi, distance, TTC, puis alerte FCW. |
| Vol / intrusion | Véhicule stationné sans surveillance. | Mode « armé » : PIR ou mouvement de l'IMU déclenchent alarme + notification. |
| Manœuvres | Obstacles invisibles au stationnement. | Ultrason HC-SR04 : alerte de proximité. |

## 1.2 Public cible

- **Parents et propriétaires d'animaux** : prévention du coup de chaleur.
- **Conducteurs particuliers et jeunes conducteurs** : aide à la conduite et suivi.
- **Gestionnaires de flotte** (taxis, VTC, livraison, location) : télémétrie, historique, géolocalisation, alertes centralisées dans le cloud.
- **Assureurs** (*pay-how-you-drive*) : indicateurs objectifs (freinages brusques, vitesse, fatigue).

## 1.3 Avantages

1. **Réaction locale immédiate**, même sans réseau : les seuils sont évalués sur l'ESP32.
2. **Accès à distance** aux données temps réel et à l'historique, et **configuration à distance**.
3. **Faible consommation** sur la batterie du véhicule (deep sleep quand il est stationné, réveil sur événement).
4. **Architecture ouverte** : tout passe par un contrat MQTT documenté, ce qui permet d'ajouter facilement de nouveaux consommateurs (cloud, Alexa, application mobile).
5. **Coût matériel faible** : uniquement des modules grand public (ESP32-S3, MPU6050, DHT22, MQ-7…), sans carte électronique spécifique.

---

# 2. Présentation du Smart Device

## 2.1 Fonctions réalisées

| Fonction | Réalisation |
|---|---|
| Acquisition | IMU MPU6050 (10 Hz), DHT22, MQ-7, LDR, tension batterie, HC-SR04, PIR, contact, GPS NEO-6M (1 Hz) |
| Traitement / détection | 8 types d'événements à seuils configurables, anti-rebond de 10 s par type |
| Actionneurs | Buzzer (PWM 2,7 kHz), LED RGB (PWM), relais ventilation, relais feux |
| Stockage Flash | NVS (configuration), SPIFFS (historique CSV horodaté + images pour l'IA) |
| Communication | Wi-Fi 802.11n, MQTT (QoS 0/1, messages retenus, *Last Will*) |
| Accès distant | Tableau de bord web (MQTT/WebSocket), commandes, historique, configuration |
| Énergie | DFS 240↔40 MHz, light sleep automatique, modem sleep Wi-Fi, deep sleep + réveil ext1/timer |
| IA embarquée | YOLO11n int8 (ESP-DL) sur image stockée en Flash, puis commande exécutée |
| Vision avancée (edge) | FCW/TTC/voie (dashcam), somnolence/distraction (caméra conducteur) |
| Assistant vocal | Alexa (émulation d'appareils WeMo sur le réseau local) |
| Cloud | AWS EC2 : broker authentifié, tableau de bord HTTPS, jumeau, fusion |

## 2.2 Architecture matérielle

| # | Composant | Rôle | Interface | Broche ESP32-S3 |
|---|---|---|---|---|
| 1 | ESP32-S3-DevKitC-1 **N16R8** (16 Mo Flash, 8 Mo PSRAM) | SoC, Wi-Fi, IA | — | — |
| 2 | MPU6050 | choc / freinage / mouvement, réveil (INT) | I²C 400 kHz | SDA 8, SCL 9, INT 4 (RTC) |
| 3 | DHT22 | température / humidité habitacle | 1-wire | 6 |
| 4 | MQ-7 | monoxyde de carbone | analogique (pont ÷1,5) | 1 (ADC1_CH0) |
| 5 | LDR GL5528 + 10 kΩ | luminosité, feux automatiques | analogique | 2 (ADC1_CH1) |
| 6 | Pont 100 kΩ / 22 kΩ | tension batterie 12 V | analogique | 3 (ADC1_CH2) |
| 7 | HC-SR04 | distance de stationnement | GPIO (écho via pont) | TRIG 15, ECHO 16 |
| 8 | PIR HC-SR501 | présence, réveil | GPIO | 5 (RTC) |
| 9 | Optocoupleur PC817 (ACC) | contact moteur, réveil | GPIO | 7 (RTC) |
| 10 | GPS NEO-6M | position, vitesse, heure | UART1 9600 | RX 18, TX 17 |
| 11 | Buzzer | alarmes | LEDC PWM | 38 |
| 12 | LED RGB (cathode commune) | état | LEDC PWM | 39, 40, 41 |
| 13 | Module relais 5 V | ventilation / vitre | GPIO | 42 |
| 14 | MOSFET / relais | feux / warning | GPIO | 21 |
| 15 | LM2596 12 V → 5 V | alimentation depuis la batterie | — | — |

Les capteurs de réveil (PIR, INT du MPU6050, contact) sont volontairement câblés sur des **GPIO RTC**, seuls utilisables comme source de réveil `ext1` en deep sleep.

![Simulation Wokwi du circuit (ESP32-S3, capteurs et actionneurs) — sortie série à droite](img/wokwi.png)

## 2.3 Architecture logicielle et système

```mermaid
flowchart LR
  subgraph Vehicule["Véhicule"]
    ESP["ESP32-S3<br/>firmware ESP-IDF<br/>capteurs · NVS · SPIFFS · YOLO11n"]
    CAM1["Caméra conducteur"]
    CAM2["Dashcam"]
  end
  subgraph Edge["PC / passerelle edge"]
    DRV["driver_cv.py<br/>PERCLOS · pose tête"]
    ROAD["road_cv.py<br/>YOLO11n + ByteTrack<br/>distance · TTC · voie"]
    FUS["fusion.py<br/>indice de risque 0-100"]
    ALX["alexa_bridge.py<br/>WeMo / SSDP"]
  end
  subgraph Cloud["AWS EC2 (eu-north-1)"]
    BRK[("Mosquitto<br/>MQTT 1883 / WSS")]
    CAD["Caddy HTTPS<br/>tableau de bord"]
    TWIN["Jumeau numérique<br/>+ YOLO ONNX"]
  end
  USER["Navigateur / smartphone"]
  ECHO["Amazon Echo"]
  ESP <-->|MQTT| BRK
  CAM1 --> DRV --> BRK
  CAM2 --> ROAD --> BRK
  FUS <-->|MQTT| BRK
  ALX <-->|MQTT| BRK
  ECHO <-->|UPnP local| ALX
  TWIN <--> BRK
  USER -->|HTTPS| CAD
  USER <-->|WSS /mqtt| BRK
```

**Principe de conception :** *tout communique uniquement par MQTT*, sous la racine `sentinel/<id_appareil>/`. La carte réelle, le jumeau Python et la simulation Wokwi parlent exactement le même protocole. Ils sont donc **interchangeables** vis-à-vis du tableau de bord, de la fusion et d'Alexa.

## 2.4 Contrat MQTT (extrait)

| Sens | Topic | QoS / R | Contenu |
|---|---|---|---|
| Appareil → monde | `status` | 1 / retenu | `{"online":true,"fw":"1.0.0","power_mode":"ACTIVE"}` ; LWT `{"online":false}` |
| | `telemetry` | 0 | température, humidité, CO, accélérations, distance, lux, GPS, vitesse, batterie, état des actionneurs |
| | `event` | 1 | `{"type":"CRASH","severity":3,"msg":"…","data":{lat,lon}}` |
| | `config/state` | 1 / retenu | configuration complète (sans le mot de passe Wi-Fi) |
| | `history/data` | 1 | lignes de l'historique Flash, par paquets de 100 |
| | `ai/result` | 1 | détections YOLO + commande retenue + latence |
| | `ack` | 1 | accusé de réception d'une commande (`req_id`) |
| Monde → appareil | `cmd` | 1 | `buzzer`, `led`, `fan`, `lights`, `arm`, `disarm`, `locate`, `sleep`, `reboot`… |
| | `config/set` / `config/get` | 1 | modification partielle validée et persistée en NVS / relecture |
| | `history/get` | 1 | `{from, to, limit}` |
| | `ai/infer` / `ai/list` | 1 | lancer YOLO sur `/spiffs/img/<fichier>` / lister les images |
| Edge → monde | `vision/driver`, `vision/road`, `risk`, `alert/notify` | 0–1 | sorties de la vision et de la fusion |

Événements détectés (seuils par défaut, tous modifiables à distance) :

| Type | Condition | Gravité |
|---|---|---|
| `CRASH` | ‖a‖ > `crash_g` (3 g) | 3 |
| `HARSH_BRAKE` | décélération > `brake_g` (0,45 g) | 1 |
| `CO_ALERT` | CO > `co_ppm_max` (35 ppm) | 3 |
| `HEATSTROKE_RISK` | moteur coupé ∧ présence ∧ T > `heat_c` (35 °C) | 3 |
| `THEFT` | armé ∧ (PIR ∨ \|‖a‖−1\| > 0,15 g) | 2 |
| `PARK_PROXIMITY` | vitesse < 8 km/h ∧ distance < `park_cm` (40 cm) | 1 |
| `LOW_BATTERY` | V<sub>batt</sub> < 11,6 V | 1 |
| `AI_COMMAND` | commande issue de l'inférence YOLO | 1 |

---

# 3. Modélisation

## 3.1 Diagramme de cas d'utilisation

```mermaid
flowchart LR
  P(["Propriétaire / conducteur"])
  G(["Gestionnaire de flotte"])
  A(["Alexa"])
  S(["Secours / contacts"])
  subgraph SD["SentinelDrive"]
    U1["Consulter données temps réel"]
    U2["Consulter l'historique"]
    U3["Modifier la configuration"]
    U4["Envoyer une commande<br/>(localiser, armer, ventiler…)"]
    U5["Être alerté d'un événement"]
    U6["Lancer une détection IA<br/>sur image en Flash"]
    U7["Commande vocale"]
  end
  P --- U1 & U2 & U3 & U4 & U5 & U6
  G --- U1 & U2 & U5
  A --- U7
  U7 -.include.-> U4
  U5 --- S
```

## 3.2 Diagramme d'activité — boucle principale du firmware

```mermaid
flowchart TD
  A["Boot / réveil"] --> B{"Cause du réveil ?"}
  B -->|mise sous tension / contact| C["Init NVS, SPIFFS, capteurs, Wi-Fi, MQTT"]
  B -->|timer park_wake_s| C
  B -->|PIR / mouvement IMU| C
  C --> D["Lecture capteurs<br/>IMU 10 Hz · reste 1 Hz"]
  D --> E{"Seuil dépassé ?"}
  E -->|oui| F["Action locale (buzzer, LED, ventilo, feux)<br/>+ event MQTT QoS 1"]
  E -->|non| G
  F --> G["Télémétrie selon la période du mode"]
  G --> H["Ligne d'historique horodatée → SPIFFS"]
  H --> I{"Mode d'énergie"}
  I -->|ACTIVE / IDLE| D
  I -->|PARKED / ARMED depuis > délai| J["MPU6050 en mode cycle<br/>ext1 + timer → deep sleep"]
  J --> A
```

## 3.3 Diagramme d'états — modes d'énergie

```mermaid
stateDiagram-v2
  [*] --> ACTIVE: contact ON
  ACTIVE --> IDLE: contact OFF, occupant présent
  IDLE --> ACTIVE: contact ON
  IDLE --> PARKED: plus de présence depuis 60 s
  PARKED --> ARMED: commande arm
  ARMED --> PARKED: commande disarm
  PARKED --> DEEP_SLEEP: délai d'inactivité
  ARMED --> DEEP_SLEEP: délai d'inactivité
  DEEP_SLEEP --> ACTIVE: ext1 contact
  DEEP_SLEEP --> IDLE: ext1 PIR / IMU
  DEEP_SLEEP --> PARKED: timer (contrôle périodique)
  note right of ACTIVE: 240 MHz possible, télémétrie 2 s, modem sleep MIN
  note right of PARKED: DFS 40 MHz + light sleep, télémétrie 30 s, modem sleep MAX
```

## 3.4 Séquence — commande IA depuis le tableau de bord

```mermaid
sequenceDiagram
  participant U as Utilisateur (dashboard)
  participant B as Broker MQTT
  participant D as ESP32-S3
  U->>B: ai/infer {"file":"stop.jpg","req_id":"r1"}
  B->>D: ai/infer
  D->>D: lecture /spiffs/img/stop.jpg → PSRAM
  D->>D: décodage JPEG → RGB888
  D->>D: verrou CPU 240 MHz · YOLO11n int8 (ESP-DL)
  D->>D: "stop sign" 0,94 → commande STOP
  D->>D: buzzer 1,5 s + LED rouge
  D->>B: ai/result {command:"STOP", executed:true, latency_ms}
  D->>B: event AI_COMMAND
  B->>U: résultat affiché
```

## 3.5 Séquence — configuration et historique à distance

```mermaid
sequenceDiagram
  participant U as Dashboard
  participant B as Broker
  participant D as ESP32
  U->>B: config/set {"heat_c":32,"req_id":"c1"}
  B->>D: config/set
  D->>D: validation + nvs_set_blob + nvs_commit
  D->>B: config/state (retenu)
  D->>B: ack {"req_id":"c1","ok":true}
  U->>B: history/get {from,to,limit}
  B->>D: history/get
  D->>D: lecture hist.old + hist.csv (SPIFFS)
  loop paquets de 100 lignes
    D->>B: history/data {chunk, last, rows}
  end
  B->>U: courbes historiques
```

## 3.6 Séquence — fusion edge (vision + capteurs)

```mermaid
sequenceDiagram
  participant C as Caméra conducteur (driver_cv)
  participant R as Dashcam (road_cv)
  participant F as Fusion (edge/cloud)
  participant D as ESP32
  participant W as Dashboard
  C->>F: vision/driver {perclos:0.32, drowsy:true}
  R->>F: vision/road {fcw:false, ttc:3.1}
  D->>F: telemetry {speed:92}
  F->>F: score = PERCLOS 32 + vitesse 21 + … = 71 (HIGH)
  F->>D: cmd buzzer 1200 ms + LED jaune
  F->>W: event DROWSY (source:"edge")
  F-->>W: risk {score:71, level:"HIGH", advice:"pause"}
```

---

# 4. Acquisition et traitement des données

- **IMU MPU6050** (±8 g, I²C 400 kHz) échantillonnée à 10 Hz. On calcule la norme ‖a‖ en g. Un choc correspond à ‖a‖ > 3 g, et la décélération longitudinale est dérivée de la vitesse GPS. En mode stationné, le MPU6050 passe en *cycle mode* avec interruption de mouvement câblée sur un GPIO RTC.
- **DHT22** lu à 1 Hz, en écartant les lectures invalides (NaN).
- **MQ-7** : la tension ADC (atténuation 11 dB) est convertie en ppm par la courbe R<sub>s</sub>/R<sub>0</sub> de la fiche technique (R<sub>L</sub> = 10 kΩ, sortie divisée par 2/3), puis lissée par un filtre exponentiel (α = 0,2). *Limite* : R<sub>0</sub> est fixé à 10 kΩ (valeur de la fiche technique) et le cycle de chauffe 5 V / 1,4 V préconisé pour le MQ-7 n'est pas appliqué. La valeur en ppm est donc **indicative** ; un usage réel demanderait un étalonnage de R<sub>0</sub> en air propre après préchauffage.
- **HC-SR04** : impulsion de 10 µs, mesure de l'écho par `pulseIn` avec un timeout de 30 ms (> 4 m considéré comme « libre »). L'écho 5 V passe par un pont diviseur.
- **GPS NEO-6M** : trames NMEA RMC (`$GPRMC` / `$GNRMC`) sur UART1. On en extrait la position, la vitesse et l'heure UTC, qui sert aussi à horodater l'historique quand le NTP n'est pas disponible. En intérieur (salle de TP), le module n'obtient pas de position : la vitesse reste nulle et le freinage brusque ne peut être testé qu'en extérieur ou avec le jumeau.
- **Anti-rebond des événements** : un même type d'événement n'est pas republié pendant 10 s, pour éviter d'inonder le réseau pendant une situation qui dure.
- **Réaction locale prioritaire** : l'action (buzzer, LED, ventilation) est déclenchée **avant** la publication MQTT, donc indépendamment de la connectivité.

---

# 5. Stockage en mémoire Flash

## 5.1 Table de partitions (16 Mo)

| Nom | Type | Sous-type | Offset | Taille | Usage |
|---|---|---|---|---|---|
| nvs | data | nvs | 0x9000 | 24 Ko | configuration (blob), compteurs, état |
| phy_init | data | phy | 0xF000 | 4 Ko | calibration RF |
| factory | app | factory | 0x10000 | 7 Mo | firmware + modèle YOLO11n (rodata) |
| storage | data | spiffs | 0x710000 | 8 Mo | historique CSV + images pour l'IA |

## 5.2 Configuration (NVS)

La configuration (`telemetry_s`, `crash_g`, `heat_c`, `co_ppm_max`, `park_cm`, `ai_min_score`, identifiants Wi-Fi et URI du broker, etc.) est une structure C stockée comme **blob NVS**. Chaque `config/set` est fusionné avec la configuration courante, **validé** (bornes), écrit (`nvs_set_blob` + `nvs_commit`), puis republié en `config/state` (message retenu). Le mot de passe Wi-Fi est accepté en écriture mais **jamais renvoyé**.

## 5.3 Historique horodaté (SPIFFS)

Une ligne CSV est ajoutée toutes les 5 s en conduite et toutes les 60 s à l'arrêt :
`ts,temp,hum,co_ppm,g,dist_cm,lux,lat,lon,speed_kmh,occupancy,batt_v,power_mode`.
Quand `hist.csv` atteint `CONFIG_SD_HIST_MAX_ROWS` lignes, il est renommé en `hist.old`. C'est une **rotation à deux fichiers** qui borne l'espace occupé et répartit l'usure de la Flash. La requête `history/get {from,to,limit}` relit les deux fichiers, filtre par date et renvoie des paquets de 100 lignes.

Dans la simulation Wokwi, la table de partitions par défaut n'a pas de système de fichiers. L'historique y est donc stocké dans un **anneau NVS** (espace de noms `hist`, clés `r<i>`, `head`, `n`), qui offre la même interface MQTT.

## 5.4 Images pour l'IA

Le dossier `firmware/spiffs_image/img/` (images JPEG de 320 px, 10–25 Ko) est intégré à l'image SPIFFS par `spiffs_create_partition_image(storage … FLASH_IN_PROJECT)`. Il est donc flashé en même temps que le firmware.

---

# 6. Communication et accès à distance

## 6.1 MQTT

- Client `esp-mqtt` avec reconnexion automatique, ***Last Will*** `{"online":false}` retenu (détection de perte de l'appareil) et statut retenu à la connexion.
- **QoS 0** pour la télémétrie, qui est fréquente et tolère les pertes. **QoS 1** pour les événements, commandes et configuration (livraison garantie, accusés `ack` corrélés par `req_id`).

## 6.2 Tableau de bord web

Une page statique (HTML/JS, **mqtt.js** sur WebSocket, Chart.js, Leaflet) fonctionne avec n'importe quel broker. Elle affiche :

- l'indice de risque ;
- la télémétrie en direct et les courbes ;
- la carte GPS ;
- les flux vision ;
- le journal d'événements ;
- les commandes à distance ;
- le panneau « IA embarquée » ;
- l'éditeur de configuration NVS ;
- la lecture de l'historique.

![Tableau de bord connecté au déploiement AWS (données temps réel du jumeau numérique)](img/dashboard_cloud.jpg)

## 6.3 Alexa

`edge/alexa_bridge.py` émule des prises **Belkin WeMo** (découverte SSDP sur UDP 1900 et service SOAP `basicevent`). Alexa découvre ainsi localement les appareils « car alarm », « car fan », « car lights », « car locator » et « car buzzer ». Une phrase comme *« Alexa, allume car fan »* est traduite en `cmd {"action":"fan","value":true}`, sans compte développeur ni skill cloud.

---

# 7. Optimisation de la consommation d'énergie

## 7.1 Techniques mises en œuvre (`firmware/main/power.c`, `net.c`, `sdkconfig.defaults`)

1. **DFS + light sleep automatique** : `esp_pm_configure({max 240 MHz, min 40 MHz, light_sleep_enable = true})` avec `CONFIG_FREERTOS_USE_TICKLESS_IDLE`. Le CPU dort dès que toutes les tâches sont bloquées.
2. **Verrou de performance pour l'IA** : `esp_pm_lock_acquire(ESP_PM_CPU_FREQ_MAX)` uniquement pendant l'inférence YOLO.
3. **Wi-Fi modem sleep** : `WIFI_PS_MIN_MODEM` en conduite, `WIFI_PS_MAX_MODEM` à l'arrêt, `listen_interval = 3` (réveil un beacon DTIM sur trois).
4. **Périodes adaptatives** : télémétrie toutes les 2 s en conduite contre 30 s à l'arrêt, historique toutes les 5 s contre 60 s.
5. **Deep sleep stationné** : réveil `ext1` (PIR, INT du MPU6050 ou contact ACC, front montant) et **timer** `park_wake_s` (300 s) pour un contrôle périodique (température, CO). Les variables d'état utiles sont conservées en `RTC_DATA_ATTR`. Le domaine RTC_PERIPH reste alimenté pour la détection ext1.
6. **Capteurs en basse consommation** : MPU6050 en cycle mode, LED à 25 %, relais au repos non alimentés.

## 7.2 Bilan énergétique et protocole de mesure

Mesure : ampèremètre (ou module **INA219**) en série sur l'alimentation 5 V de la carte, moyenne sur 60 s par mode.

| Mode | Courant typique attendu* | Commentaire |
|---|---|---|
| Actif, Wi-Fi connecté, 240 MHz | 80–120 mA | pics de 300 mA en émission |
| Conduite avec DFS + modem sleep | 20–40 mA | moyenne |
| Inférence YOLO11n | ≈ 150–200 mA pendant ≈ 1 s | CPU à 240 MHz, PSRAM active |
| Deep sleep (SoC seul) | 10–20 µA | RTC + ext1 |
| Deep sleep (capteurs de réveil seuls) | ≈ 0,1 mA | PIR ≈ 60 µA, MPU6050 en cycle ≈ 10 µA |
| Carte de développement en deep sleep | de l'ordre du mA | régulateur linéaire, LED d'alimentation, convertisseur USB-série |
| Chauffage du MQ-7 (s'il reste alimenté) | ≈ 150 mA | résistance de chauffe ≈ 33 Ω sous 5 V : poste dominant du bilan |

\* Valeurs issues des fiches techniques Espressif et des composants. **Elles restent à confirmer par la mesure sur la carte réelle**, qui n'a pas encore été faite (cf. §14).

**Autonomie à l'arrêt** (batterie de 60 Ah) :

| Hypothèse | Consommation par jour | Part de la batterie |
|---|---|---|
| Deep sleep optimisé, ≈ 1 mA en moyenne | 24 mAh | 0,04 % par jour |
| Sans deep sleep, ≈ 30 mA | 720 mAh | 1,2 % par jour |
| MQ-7 laissé sous tension, ≈ 150 mA | 3,6 Ah | 6 % par jour, soit 42 % en une semaine |

**Conséquence de conception** : le deep sleep n'apporte son gain que si les capteurs 5 V gourmands (MQ-7, HC-SR04) sont alimentés à travers un MOSFET coupé en stationnement, et sur un circuit sans les LED et le convertisseur USB de la carte de développement. Ce coupe-circuit n'est pas encore câblé ; il figure dans les perspectives (§14). Le contrôle périodique du CO en stationnement suppose de rallumer le MQ-7 quelques minutes avant la mesure.

---

# 8. Modèle d'IA embarquée — détection de commande depuis une image en Flash

## 8.1 Chaîne de traitement (`firmware/main/ai_cmd.cpp`)

1. La requête MQTT `ai/infer {"file":"stop.jpg"}` déclenche la lecture de `/spiffs/img/stop.jpg` dans un tampon **PSRAM**.
2. Décodage JPEG logiciel (`dl::image::sw_decode_jpeg`, composant `esp_new_jpeg`) en RGB888.
3. `COCODetect::run()` exécute **YOLO11n** (COCO, 80 classes), **quantifié int8** avec ESP-DL. Le modèle est chargé une seule fois depuis la Flash.
4. Filtrage par `ai_min_score`, puis **correspondance classe → commande** avec priorité :

| Classe COCO | Commande | Action |
|---|---|---|
| stop sign | `STOP` | buzzer + LED rouge |
| person | `PEDESTRIAN_ALERT` | buzzer + LED rouge |
| dog / cat | `PET_IN_CAR` | ventilation + LED bleue |
| cell phone | `PHONE_WARNING` | LED bleue |
| car / truck / bus / motorcycle | `VEHICLE_AHEAD` | LED jaune |
| traffic light | `SLOW` | LED jaune |
| bottle / wine glass | `DRINK_WARNING` | LED rouge |

Priorité : STOP > PEDESTRIAN_ALERT > PET_IN_CAR > PHONE_WARNING > VEHICLE_AHEAD > SLOW > DRINK_WARNING.

5. Exécution de la commande puis publication de `ai/result` (détections, commande, latence) et d'un événement `AI_COMMAND`.

## 8.2 Conditions matérielles : pourquoi l'ESP32-S3 ?

- **Instructions vectorielles (PIE, SIMD 128 bits)** propres à l'ESP32-S3. ESP-DL les exploite pour les convolutions int8, ce qui est impossible à performance comparable sur un ESP32 classique ou un ESP32-C3 (RISC-V sans extension vectorielle).
- **RAM** : la SRAM interne (512 Ko) ne suffit pas pour une image décodée (320×320×3 ≈ 300 Ko) plus les tenseurs d'activation de YOLO. La **PSRAM octale de 8 Mo** (80 MHz, `CONFIG_SPIRAM_MODE_OCT`) est indispensable.
- **Flash** : le modèle int8 occupe ≈ 2,8 Mo en *rodata*. Avec le firmware, l'image applicative mesurée fait **5,2 Mo (0x532650 octets)** dans une partition de 7 Mo (26 % de marge). Il faut donc une Flash de **16 Mo**, avec 8 Mo restants pour SPIFFS. D'où le choix du module **N16R8**.
- **Énergie** : l'inférence est ponctuelle et sur demande. La fréquence n'est forcée à 240 MHz que pendant le calcul.

## 8.3 Validation sur PC (jumeau `vision/command_ai.py`)

Même famille de modèle, même table de correspondance. Deux moteurs : PyTorch/Ultralytics (PC) et **ONNX Runtime** (cloud, sans torch).

| Image | Détection principale | Commande | Latence ONNX (CPU) |
|---|---|---|---|
| stop.jpg | stop sign 0,948 | **STOP** | ≈ 20 ms (premier appel 209 ms) |
| bus.jpg | bus 0,846, person 0,811 | **PEDESTRIAN_ALERT** (priorité) | 21 ms |
| pedestrians.jpg | person 0,89 | **PEDESTRIAN_ALERT** | 17 ms |
| empty_road.jpg | — | **NONE** | 18 ms |

Les deux moteurs donnent des résultats identiques (écarts de score < 0,04).

---

# 9. Vision par ordinateur avancée (edge)

## 9.1 Dashcam — `vision/road_cv.py`

- **Détection** : YOLO11n (classes véhicules, piétons, deux-roues).
- **Suivi multi-objets** : **ByteTrack**, qui donne des identifiants stables d'une image à l'autre.
- **Distance monoculaire** par modèle sténopé : d = H<sub>réelle</sub> · f / h<sub>pixels</sub>, avec f = (W/2)/tan(HFOV/2) et une hauteur de référence par classe (voiture 1,5 m, personne 1,7 m, bus 3,2 m, camion 3 m…), lissée par moyenne mobile exponentielle.
- **Temps avant collision (TTC)** : régression linéaire de la distance sur une fenêtre glissante, puis TTC = −d / ḋ si l'objet se rapproche.
- **Alerte de collision (FCW)** : objet dans le couloir de la voie et (TTC < 2,5 s ou d < 6 m).
- **Voie** : masque couleur HLS (blanc/jaune) ∪ contours de Canny, puis transformée de Hough probabiliste dans une région d'intérêt trapézoïdale. On sépare les lignes gauche et droite par la pente, puis on en déduit l'écart latéral normalisé. Une sortie de voie est signalée si |écart| > seuil.
- Performance mesurée : **≈ 17–20 FPS** sur CPU (640 px). Sur la vidéo de démonstration, l'alerte se déclenche à **9 m avec un TTC de 2,2 s**.

| Situation normale | Alerte de collision |
|---|---|
| ![](img/road_normal.jpg) | ![](img/road_fcw.jpg) |

## 9.2 Caméra conducteur — `vision/driver_cv.py`

- **YOLO11n-pose** fournit les points clés du visage (yeux, nez, oreilles).
- **Orientation de la tête** (lacet / tangage) estimée à partir de la géométrie nez–yeux–oreilles. « Regard détourné » si |lacet| > 30° pendant plus de 2 s.
- **Yeux fermés** : cascade de Haar sur la région des yeux, déduite des points clés.
- **PERCLOS** : proportion du temps avec les yeux fermés sur une fenêtre glissante de 20 s. **Somnolence si PERCLOS > 0,25** ou micro-sommeil (yeux fermés en continu).
- **Téléphone** : la classe *cell phone* de YOLO près de la tête indique une distraction.

## 9.3 Fusion et indice de risque — `edge/fusion.py`

Score = somme bornée à 100 de facteurs pondérés :

| Facteur | Contribution |
|---|---|
| Vitesse > 50 km/h | 0,5 × (v − 50) |
| PERCLOS | 40 × min(1, PERCLOS / 0,4) |
| Téléphone / regard détourné | 20 / 10 |
| FCW / TTC | 30 / 15 × (4 − TTC) / 4 |
| Sortie de voie / nuit | 10 / 5 |
| CO > seuil | 45 |
| Chaleur avec occupant | 30 + 4 × (T − seuil) |
| Événements récents (CRASH, HARSH_BRAKE…) | poids décroissant linéairement sur la fenêtre |

Niveau : **LOW** < 40 ≤ **MEDIUM** < 70 ≤ **HIGH**, avec un conseil textuel associé. La fusion **agit** aussi : elle envoie un `cmd` (buzzer, LED) en cas de somnolence ou de FCW, et en cas de CRASH elle publie `alert/notify` vers les contacts d'urgence avec la position GPS.

---

# 10. ESP-IDF et système de build CMake

## 10.1 Installation et utilisation (VS Code)

1. Installer **VS Code**, puis l'extension **Espressif IDF**.
2. `ESP-IDF: Configure ESP-IDF Extension`, mode *Express*, version **v5.4.x** : l'extension télécharge ESP-IDF, les chaînes de compilation (xtensa-esp32s3-elf), Python, CMake et Ninja.
3. Ouvrir le dossier `firmware/`, puis `ESP-IDF: Set Espressif Device Target` → **esp32s3**.
4. `ESP-IDF: SDK Configuration Editor` (menuconfig), menu **SentinelDrive** : SSID / mot de passe Wi-Fi, URI du broker, identifiant de l'appareil, activation de l'IA.
5. **Build**, **Flash** (port COM) et **Monitor**. `idf.py -p COM5 flash monitor` flashe aussi la partition SPIFFS.

Build reproductible sans installation locale (utilisé pour valider le projet) :

```bash
docker run --rm -v $PWD/firmware:/project -w /project espressif/idf:v5.4.1 \
  idf.py set-target esp32s3 build
```

## 10.2 Fonctionnement du méta-build CMake

```mermaid
flowchart TD
  A["CMakeLists.txt (racine)<br/>include($IDF_PATH/tools/cmake/project.cmake)<br/>project(sentineldrive)"] --> B["Découverte des composants<br/>main/ · composants IDF · managed_components/"]
  M["idf_component.yml<br/>espressif/coco_detect, esp_new_jpeg…"] -->|Component Manager télécharge| B
  K["Kconfig.projbuild + sdkconfig.defaults"] --> C["menuconfig → sdkconfig"]
  C --> D["sdkconfig.h (macros CONFIG_*)<br/>+ sdkconfig.cmake"]
  B --> E["idf_component_register(SRCS … REQUIRES …)<br/>par composant"]
  D --> E
  E --> F["CMake génère build.ninja"]
  F --> G["Ninja compile → bibliothèques .a par composant"]
  G --> H["Édition de liens → sentineldrive.elf → .bin"]
  P["partitions.csv"] --> I["partition-table.bin"]
  S["spiffs_create_partition_image(storage spiffs_image FLASH_IN_PROJECT)"] --> J["storage.bin"]
  H & I & J --> L["esptool.py : flash bootloader + table + app + storage"]
```

- **CMake n'est pas utilisé directement comme un build classique** : `project.cmake` d'ESP-IDF découvre les composants, résout leurs dépendances (`REQUIRES` / `PRIV_REQUIRES`), applique la configuration Kconfig et génère les fichiers **Ninja**.
- **Kconfig** : chaque composant peut déclarer des options. Notre `Kconfig.projbuild` ajoute le menu « SentinelDrive ». `sdkconfig.defaults` fixe nos valeurs par défaut (Flash 16 Mo, PSRAM octale, gestion d'énergie, tickless idle, table de partitions personnalisée).
- **Component Manager** : `main/idf_component.yml` déclare `espressif/coco_detect` (YOLO11n + ESP-DL) et `esp_new_jpeg`, téléchargés automatiquement dans `managed_components/`.
- **Cibles supplémentaires** : `spiffs_create_partition_image` ajoute la génération de `storage.bin` et l'inclut dans `idf.py flash`.

## 10.3 Résultat du build

| Élément | Valeur |
|---|---|
| Image applicative | 0x532650 octets (≈ 5,2 Mo) |
| Partition `factory` | 7 Mo → **26 % libre** |
| Chemin IA | présent dans le binaire (`coco_detect`, ESP-DL) |
| `storage.bin` | généré (images de commande) |

---

# 11. Simulation et validation

## 11.1 Jumeau numérique Python (`simulator/device_sim.py`)

Il reproduit le comportement MQTT de la carte : capteurs physiquement plausibles, Flash émulée (`nvs.json`, `hist.csv`) et scénarios (`tour` qui enchaîne `drive`, `harsh_brake`, `park`, `hot_car`, `co_leak`, `theft`, `crash`). C'est lui qui tourne dans le cloud (appareil `sd-cloud`).

## 11.2 Simulation Wokwi (`wokwi/`)

Le circuit complet (ESP32-S3, MPU6050, DHT22, HC-SR04, PIR, potentiomètre en guise de MQ-7, LDR, interrupteur de contact, buzzer, LED RGB, relais) a été simulé sur wokwi.com avec un croquis Arduino-ESP32 qui respecte le même contrat MQTT. Tests réalisés sur le broker public EMQX :

| Test | Résultat |
|---|---|
| Boot, détection MPU6050, connexion Wi-Fi (Wokwi-GUEST) | ✅ |
| Télémétrie publiée (24 °C, 45 %, ≈ 203 cm, 1,0 g) | ✅ |
| `cmd` arm / locate / buzzer / disarm → `ack` | ✅ |
| `config/set heat_c=32` → NVS + `config/state` retenu + `ack`, persistant après redémarrage | ✅ |
| `config/get`, `history/get` → `history/data` (anneau NVS) | ✅ |
| Mode armé + « Simulate motion » sur le PIR → événement `THEFT` reçu sur le broker | ✅ |

## 11.3 Tests du déploiement cloud

| Test | TCP 1883 | WSS 443 |
|---|---|---|
| Client anonyme : lecture de `status`, `telemetry`, `risk`, `config/state` | ✅ | ✅ |
| Client anonyme : commande refusée (ACL lecture seule) | ✅ | ✅ |
| `operator` : `cmd locate` → `ack` | ✅ | ✅ |
| `ai/infer stop.jpg` → `STOP` (0,948) via ONNX Runtime | ✅ | ✅ |
| Indice de risque publié par la fusion | ✅ | ✅ |
| Certificat HTTPS Let's Encrypt valide | ✅ | |

## 11.4 Qualité logicielle : tests automatisés et intégration continue

Une suite de **60 tests `pytest`** (`tests/`) est exécutée à chaque `git push` par **GitHub Actions** (`.github/workflows/ci.yml`) :

| Catégorie | Ce qui est vérifié |
|---|---|
| Tests unitaires | validation de la configuration (bornes, types, NaN, clés inconnues) ; priorité des commandes IA ; inférence ONNX sur les 4 images ; indice de risque (calme → LOW, somnolence + vitesse → HIGH, CRASH → alerte secours, plafond à 100, décroissance des événements, anti-rebond des actions) |
| Contrat (anti-dérive) | mêmes bornes de configuration dans le firmware, le jumeau et Wokwi ; mêmes topics et actions partout ; table classe → commande identique entre `ai_cmd.cpp` et `command_ai.py` ; toute donnée MQTT affichée par le tableau de bord est échappée |
| Intégration (broker réel) | jumeau + fusion lancés comme processus : télémétrie, risque, commandes et `ack`, `config/set` (valeur invalide rejetée, valeur valide appliquée), historique par paquets, `ai/infer` → STOP, refus d'un chemin `../` |

Le pipeline CI comporte trois jobs :

1. lint (`ruff`) + tests avec un Mosquitto lancé dans le runner ;
2. **compilation du firmware ESP-IDF v5.4.1 pour l'ESP32-S3** ;
3. validation et construction de la pile cloud (Compose + Caddy).

**Durcissement de sécurité** issu de la revue de code :

- échappement HTML de toutes les données MQTT dans le tableau de bord (anti-XSS) ;
- bibliothèques JavaScript hébergées localement et figées ;
- en-têtes CSP, HSTS et X-Frame-Options ;
- côté firmware : `ack` construits avec cJSON (pas d'injection JSON), noms de fichiers et `req_id` limités à `[A-Za-z0-9._-]`, vérification des allocations et des lectures, bornage de `limit` ;
- bornes de configuration identiques sur les trois implémentations.

---

# 12. Déploiement cloud sur AWS

```mermaid
flowchart LR
  subgraph EC2["EC2 t3.micro — Amazon Linux 2023 — eu-north-1"]
    direction TB
    CA["Caddy 2<br/>:80 :443<br/>TLS auto (Let's Encrypt)"]
    MQ[("Mosquitto 2<br/>:1883 MQTT · :9001 WS<br/>password_file + ACL")]
    TW["twin<br/>device_sim.py + YOLO ONNX"]
    FU["fusion<br/>fusion.py"]
    CA -->|/mqtt| MQ
    TW <--> MQ
    FU <--> MQ
  end
  N["Navigateur"] -->|"https://&lt;ip&gt;.sslip.io"| CA
  B["ESP32 / Wokwi"] -->|"MQTT 1883 (user device)"| MQ
```

- **Infrastructure** : une instance **EC2 t3.micro** (éligible à l'offre gratuite), un *security group* (80, 443, 1883 ouverts ; 22 limité à l'IP de l'administrateur) et IMDSv2 obligatoire.
- **Amorçage** : `deploy/user-data.sh` installe Docker, Compose et buildx, ajoute 1 Go de swap, clone le dépôt GitHub, génère `.env` puis lance `docker compose up -d --build`.
- **Nom de domaine et HTTPS sans achat de domaine** : `51-20-54-223.sslip.io` se résout vers l'IP publique, et Caddy obtient automatiquement un certificat Let's Encrypt.
- **Sécurité MQTT** : les clients anonymes sont en **lecture seule** (démonstration publique). L'écriture est réservée aux comptes `operator` (tableau de bord, fusion) et `device` (cartes), avec des mots de passe aléatoires générés au déploiement et jamais versionnés.
- **IA dans le cloud** : PyTorch est trop lourd pour 1 Go de RAM. YOLO11n est donc exporté en **ONNX** (10 Mo) et exécuté avec **ONNX Runtime + OpenCV**, avec des résultats identiques (§8.3).
- **Automatisation** : `deploy/aws.sh up` crée toute l'infrastructure, `deploy/aws.sh down` la supprime entièrement.
- **Coût** : 0 € dans l'offre gratuite (750 h/mois), sinon ≈ 9 $/mois pour l'instance et l'IPv4 publique.

**URL de démonstration :** <https://51-20-54-223.sslip.io/?device=sd-cloud>

---

# 13. Difficultés rencontrées et solutions

| Difficulté | Cause | Solution |
|---|---|---|
| Avertissement `format-truncation` traité comme erreur (build IDF) | `snprintf` vers un tampon jugé trop petit par GCC | tampon de 768 octets + `-Wno-format-truncation` ciblé sur `main` |
| Wi-Fi bloqué dans Wokwi | table de partitions personnalisée incompatible avec la simulation | partitions par défaut et historique en anneau NVS |
| Revue de code : XSS possible dans le tableau de bord, `telemetry_s = 0` accepté par le jumeau | données MQTT insérées sans échappement ; pas de bornes côté jumeau | `esc()` systématique + test automatique ; bornes partagées (`CONFIG_LIMITS`) |
| Commandes MQTT perdues, déconnexions (Wokwi) | ArduinoJson en mode *zero-copy* sur le tampon de PubSubClient, écrasé par la première publication dans le callback | `deserializeJson(doc, (const char*)payload, len)` pour forcer la copie |
| Simulation Wokwi qui « gèle » | Chrome ralentit l'onglet quand la fenêtre est masquée, donc keep-alive dépassé et LWT déclenché | fenêtre au premier plan, surveillance de l'indicateur de vitesse de simulation |
| Détection de voie inopérante sur la vidéo de démo | ROI trop étroite | ROI élargie, lignes de démo ajustées |
| Erreur numpy (`cross` 2D) dans driver_cv | API dépréciée dans numpy 2 | produit vectoriel 2D explicite |
| `compose build requires buildx` sur EC2 | Amazon Linux ne fournit pas le plugin buildx | installation de buildx dans le script d'amorçage |
| PyTorch trop lourd pour t3.micro | 1 Go de RAM | export ONNX + ONNX Runtime |

---

# 14. Conclusion et perspectives

SentinelDrive couvre l'ensemble du cahier des charges :

- acquisition et traitement multi-capteurs ;
- stockage Flash de la configuration (NVS) et de l'historique horodaté (SPIFFS) ;
- accès distant aux données temps réel et à l'historique, et configuration à distance ;
- optimisation énergétique (DFS, light sleep, modem sleep, deep sleep avec réveil sur événement) ;
- intégration d'Alexa ;
- développement sous ESP-IDF / CMake ;
- **IA embarquée YOLO-nano** détectant une commande à partir d'une image stockée en Flash.

Il ajoute une couche de **vision avancée**, un **moteur de fusion**, un **jumeau numérique**, une **simulation Wokwi** validée de bout en bout et un **déploiement cloud sécurisé sur AWS**.

**État et travaux restants (transparence) :**

- le firmware compile et a été validé en simulation, mais **il n'a pas encore été flashé sur une carte réelle** ;
- **les mesures de courant** du §7.2 sont donc à réaliser ;
- le test avec un **Amazon Echo** réel reste à faire (le pont passe son auto-test) ;
- l'étalonnage de la caméra conducteur sur webcam est également à faire ;
- le MQ-7 n'est pas étalonné : ses valeurs en ppm sont indicatives (§4).

**Perspectives :**

- MOSFET coupant l'alimentation des capteurs 5 V en stationnement, et carte dédiée sans convertisseur USB (§7.2) ;
- caméra OV2640 pour une capture d'image en direct sur l'ESP32-S3 ;
- TLS sur le port MQTT 1883 ;
- mises à jour OTA ;
- application mobile avec notifications push ;
- passerelle LTE-M pour la couverture hors Wi-Fi ;
- entraînement d'un modèle spécialisé (panneaux tunisiens, gestes du conducteur).

---

# Annexes

## A. Organisation du dépôt

```
firmware/    ESP-IDF v5.4 (ESP32-S3) : main/*.c, ai_cmd.cpp, partitions.csv, sdkconfig.defaults, spiffs_image/
simulator/   jumeau numérique Python (scénarios, Flash émulée)
edge/        fusion.py (indice de risque), alexa_bridge.py, common.py (client MQTT)
vision/      road_cv.py, driver_cv.py, command_ai.py, images/, models/yolo11n.onnx
dashboard/   console web (MQTT/WebSocket)
wokwi/       diagram.json, sketch.ino, libraries.txt
deploy/      docker-compose (Caddy, Mosquitto, twin, fusion), aws.sh, user-data.sh
broker/      Mosquitto local de développement
docs/        mqtt-contract.md, hardware.md, rapport/
```

## B. Démarrage rapide

```bash
pip install -r requirements.txt
docker compose -f broker/docker-compose.yml up -d     # broker local
python simulator/device_sim.py                         # jumeau
python edge/fusion.py                                  # fusion
python vision/road_cv.py                               # dashcam (vidéo de démo)
python -m http.server 8080 -d dashboard                # http://localhost:8080
```

## C. Références

- Espressif, *ESP32-S3 Technical Reference Manual* et *Datasheet*.
- Espressif, *ESP-IDF Programming Guide v5.4* (Power Management, Sleep Modes, NVS, SPIFFS, Build System).
- Espressif, *ESP-DL* et composant `coco_detect`.
- Ultralytics, *YOLO11* ; Zhang et al., *ByteTrack: Multi-Object Tracking by Associating Every Detection Box*, ECCV 2022.
- Wierwille et al., *PERCLOS: A Valid Psychophysiological Measure of Alertness*, FHWA, 1994.
- OASIS, *MQTT Version 3.1.1* ; Eclipse Mosquitto.
- McLaren C., Null J., Quinn J., *Heat stress from enclosed vehicles: moderate ambient temperatures cause significant temperature rise in enclosed vehicles*, Pediatrics 116(1), 2005.
- Hanwei Electronics, fiche technique du capteur *MQ-7* (cycle de chauffe, courbe R<sub>s</sub>/R<sub>0</sub>).

## D. Lexique

| Terme | Signification |
|---|---|
| MQTT | Protocole léger de messagerie publication / abonnement, très utilisé en IoT. |
| Broker | Serveur MQTT (ici Mosquitto) qui reçoit les messages et les redistribue aux abonnés. |
| Topic | « Adresse » d'un message, par exemple `sentinel/sd-001/telemetry`. |
| QoS 0 / 1 | Niveau de garantie : 0 = au plus une fois (peut se perdre), 1 = au moins une fois (accusé de réception). |
| Message retenu | Dernier message conservé par le broker et envoyé à tout nouvel abonné. |
| Last Will (LWT) | Message publié par le broker à la place de l'appareil si celui-ci se déconnecte brutalement. |
| NVS | Stockage clé-valeur en Flash de l'ESP32 (ici : la configuration). |
| SPIFFS | Petit système de fichiers en Flash (ici : historique CSV et images). |
| PSRAM | RAM externe de 8 Mo, nécessaire pour l'image décodée et les calculs de YOLO. |
| DFS | *Dynamic Frequency Scaling* : la fréquence du CPU baisse quand il y a peu de travail. |
| Light / deep sleep | Sommeil léger (RAM conservée, réveil rapide) / profond (presque tout éteint, redémarrage au réveil). |
| ext1 | Source de réveil du deep sleep par une ou plusieurs broches RTC. |
| YOLO11n | Réseau de détection d'objets en une passe, version « nano » adaptée aux petites cibles. |
| Quantification int8 | Poids et calculs en entiers 8 bits au lieu de flottants : modèle 4× plus petit et plus rapide. |
| ESP-DL / ONNX | Bibliothèque d'IA d'Espressif pour l'ESP32-S3 / format standard d'échange de modèles. |
| PERCLOS | Pourcentage du temps où les yeux sont fermés : indicateur reconnu de somnolence. |
| TTC / FCW | *Time To Collision* (temps avant collision) / *Forward Collision Warning* (alerte de collision avant). |
| Jumeau numérique | Programme qui se comporte, vu du réseau, exactement comme la carte réelle. |
| Edge | Calcul fait près de la source (PC dans le véhicule) plutôt que dans le cloud. |
