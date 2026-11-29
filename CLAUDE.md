# SentinelDrive — agent instructions

Read `PLAN.md` first (architecture, decisions, status tracker), then `docs/mqtt-contract.md`.
Pick the first unchecked item in PLAN.md §9, do it, verify it, tick it, add a Log line.
Everything communicates via MQTT only; never change the contract without updating every producer/consumer.
Windows dev box: Python 3.14, Docker (broker + ESP-IDF image `espressif/idf:v5.4.1`), RTX 4060.
