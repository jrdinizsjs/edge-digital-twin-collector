# Edge Digital Twin PV — Edge Collector

Firmware ESP32-S3 para coleta de dados de sistemas fotovoltaicos, parte de uma pesquisa de mestrado (PPgSC/UFRN) sobre arquitetura Edge–Cloud para Gêmeos Digitais.

*English summary below.*

## O que faz
- Lê o inversor por Modbus RTU (RS-485)
- Envia os dados por MQTT com TLS
- Guarda as leituras em log circular na flash quando a rede cai e reenvia depois
- Atualização OTA com rollback
- Leitura de célula de referência e temperaturas (ADS1115), com calibração ainda pendente

## Hardware
ESP32-S3 N16R8, transceptor RS-485, RTC e, opcionalmente, ADS1115 com célula de referência e NTCs. O protocolo Modbus foi validado com um inversor Growatt MIN 3000TL-XH (firmware v0.11.1).

## Como compilar
1. Instale o [PlatformIO](https://platformio.org/).
2. Copie `src/mqtt_credentials.example.h` para `src/mqtt_credentials.h` e preencha.
3. Ajuste o broker em `src/mqtt_config.h`.
4. Para testar sem inversor, use `DEBUG_SIM_MODE 1` em `src/remote_actions.h` (o padrão `0` coleta apenas dados reais).
5. Execute `pio run -t upload`.

Redes Wi-Fi, token do OTA e senhas são configurados pelo console serial (digite `help`) ou pelo arquivo local acima. Nunca envie credenciais ao Git, e não publique o `firmware.bin` compilado com elas.

## Testes em bancada
`tools/growatt_simulator.py` simula o inversor por um conversor USB-RS485.

## Estado
Projeto em desenvolvimento.

## English
ESP32-S3 edge firmware for photovoltaic monitoring and digital twins: Modbus RTU inverter reading, MQTT over TLS, store-and-forward on flash, and OTA updates with rollback. Part of a Master's research project at UFRN, Brazil. Work in progress.

## Licença
MIT
