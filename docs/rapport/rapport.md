# Compte rendu — SentinelDrive (squelette à compléter)

> Statut : plan + diagrammes. Chaque section indique les fichiers sources à citer. Barème entre crochets.

## 1. Besoins & public cible [3.5 pt]
- Enfants/animaux oubliés dans un véhicule chaud (coup de chaleur en < 30 min, habitacle > 50 °C).
- Intoxication au CO (fuite d'échappement, moteur tournant à l'arrêt).
- Accidents : délai d'alerte des secours ; somnolence au volant (~20 % des accidents graves sur autoroute).
- Vol / intrusion, aide au stationnement, suivi de flotte et jeunes conducteurs.
- Avantages : alerte locale immédiate + notification à distance, historique horodaté, faible consommation sur batterie.

## 2. Présentation du Smart Device [3.5 pt]
Tâches : acquisition, détection d'événements, stockage Flash, communication MQTT, gestion énergie, IA.
Architecture matérielle : `docs/hardware.md`. Communication : Wi-Fi + MQTT (contrat `docs/mqtt-contract.md`), Alexa via pont local.

## 3. Modélisation [5 pts]

### 3.1 Activité — boucle principale
```mermaid
flowchart TD
  A[Boot / réveil] --> B{Cause du réveil}
  B -->|power-on / ignition| C[Init NVS, SPIFFS, capteurs, Wi-Fi, MQTT]
  B -->|timer| C
  B -->|PIR / mouvement| C
  C --> D[Lecture capteurs 10 Hz IMU / 1 Hz complet]
  D --> E{Seuils dépassés ?}
  E -->|oui| F[Action locale buzzer/LED/ventilo + event MQTT QoS1]
  E -->|non| G
  F --> G[Télémétrie selon période du mode]
  G --> H[Historique CSV SPIFFS]
  H --> I{Mode}
  I -->|ACTIVE/IDLE| D
  I -->|PARKED/ARMED > délai| J[MPU6050 cycle + ext1 + timer → deep sleep]
  J --> A
```

### 3.2 Séquence — commande IA depuis le tableau de bord
```mermaid
sequenceDiagram
  participant U as Utilisateur (dashboard)
  participant B as Broker MQTT
  participant D as ESP32-S3
  U->>B: ai/infer {"file":"stop.jpg"}
  B->>D: ai/infer
  D->>D: lecture /spiffs/img/stop.jpg, décodage JPEG (PSRAM)
  D->>D: YOLO11n int8 (ESP-DL) → "stop sign" 0.94
  D->>D: mapping → STOP → buzzer + LED rouge
  D->>B: ai/result {command:"STOP", executed:true}
  D->>B: event AI_COMMAND
  B->>U: résultat affiché
```

### 3.3 Séquence — mise à jour de configuration / historique
```mermaid
sequenceDiagram
  participant U as Dashboard
  participant B as Broker
  participant D as ESP32
  U->>B: config/set {"heat_c":33}
  B->>D: config/set
  D->>D: validation + nvs_set_blob + nvs_commit
  D->>B: config/state (retained) + ack
  U->>B: history/get {from,to}
  B->>D: history/get
  D->>D: lecture hist.old + hist.csv (SPIFFS)
  loop paquets de 100 lignes
    D->>B: history/data
  end
```

### 3.4 Séquence — fusion edge (vision + capteurs)
```mermaid
sequenceDiagram
  participant C as Caméra habitacle (driver_cv)
  participant R as Dashcam (road_cv)
  participant F as Fusion (edge)
  participant D as ESP32
  C->>F: vision/driver {perclos:0.32, drowsy:true}
  R->>F: vision/road {fcw:false, ttc:3.1}
  D->>F: telemetry {speed:92}
  F->>F: score = perclos + vitesse + ... = 71 (HIGH)
  F->>D: cmd buzzer 1200 ms + LED jaune
  F-->>Dashboard: risk {score:71, advice:"pause"}
```

## 4. Optimisation de la consommation [3 pt]
Code : `firmware/main/power.c`, `net.c` (`esp_wifi_set_ps`), `sdkconfig.defaults` (PM, tickless idle).
- DFS 240↔40 MHz + light sleep automatique (`esp_pm_configure`), verrou `ESP_PM_CPU_FREQ_MAX` pendant l'IA.
- Wi-Fi modem sleep (`WIFI_PS_MIN_MODEM` en conduite, `MAX_MODEM` à l'arrêt, `listen_interval=3`).
- Deep sleep stationné : réveil ext1 (PIR | INT MPU6050 | contact) + timer `park_wake_s` ; MPU6050 en mode cycle.
- Périodes adaptatives (télémétrie 2 s / 30 s, historique 5 s / 60 s), LED à 25 %.
- **À mesurer** (multimètre / INA219 en série) : actif Wi-Fi ≈ 80–120 mA, modem sleep ≈ 20–30 mA, deep sleep SoC ≈ 10–20 µA (+ capteurs : PIR ~60 µA, MPU cycle ~10 µA, LDO de la carte).

## 5. Modèle IA et détection [2 pts]
Code : `firmware/main/ai_cmd.cpp` (+ jumeau PC `vision/command_ai.py`).
Pourquoi ESP32-S3 : instructions vectorielles (PIE) exploitées par ESP-DL, PSRAM octale 8 Mo pour les activations,
16 Mo Flash pour le modèle (≈ 2.8 Mo int8 en rodata) + images SPIFFS. Image firmware mesurée : 5.2 Mo / partition 7 Mo.

## 6. ESP-IDF [3 pts]
- Installation extension VS Code, `ESP-IDF: Configure ESP-IDF Extension` (Express, v5.4), création projet, `set target esp32s3`, menuconfig, build/flash/monitor.
- CMake méta-build : `CMakeLists.txt` racine → `project.cmake` ; composants (`main/`, managed components via `idf_component.yml`) ; Kconfig → `sdkconfig` → `sdkconfig.h` ; CMake génère des fichiers Ninja ; `spiffs_create_partition_image` ajoute une cible.
