// =============================================================================
// mqtt_config.h  -  Parametros do MQTT PROPRIO (Mosquitto) - v0.12.7
// =============================================================================
// Nada aqui e segredo: o usuario/senha ficam em mqtt_credentials.h (fora do Git)
// ou na NVS (comando "mqtt user/pass" do console).
// =============================================================================
#pragma once

// ---- Broker -----------------------------------------------------------------
// O TLS valida o NOME do certificado: usar sempre o dominio, nunca o IP.
#define MQTT_HOST_DEFAULT   "seu-broker.exemplo.org"
#define MQTT_PORT           8883
#define MQTT_CLIENT_ID      "edge-pv-001"   // fixo e unico (dois clientes iguais se derrubam)
#define MQTT_SERIAL         "edt-pv-001"    // compoe os topicos

// ---- Tempos -----------------------------------------------------------------
#define MQTT_KEEPALIVE_S      45     // queda detectada pelo broker em ~1,5 x 45 s
#define MQTT_TIMEOUT_MS       8000   // limite de cada operacao MQTT (inclui esperar o PUBACK)
#define MQTT_TLS_HANDSHAKE_S  20     // limite do handshake TLS
#define MQTT_TCP_TIMEOUT_S    10     // limite da conexao TCP

// ---- Buffers do cliente MQTT --------------------------------------------------
// O payload do PUBLISH NAO passa pelo buffer de escrita (a biblioteca o envia
// direto pela rede); o buffer so guarda cabecalho + topico. O de leitura guarda
// as mensagens recebidas (rho e eco, ambas pequenas).
#define MQTT_READ_BUF   1024
#define MQTT_WRITE_BUF  1024

// ---- Papel da TagoIO ----------------------------------------------------------
//   0 = nunca usa a TagoIO
//   1 = RESERVA (padrao): so quando o broker proprio fica inalcancavel por
//       FALLBACK_AFTER_S, e so para diagnostico + eventos (os dados continuam
//       no log em flash e vao ao broker quando ele voltar).
// Pode ser trocado no platformio.ini (-DTAGO_ROLE=0) sem editar o codigo.
#ifndef TAGO_ROLE
#define TAGO_ROLE 1
#endif

// Segundos sem conexao com o broker proprio (Wi-Fi conectado) ate ligar a reserva.
#ifndef FALLBACK_AFTER_S
#define FALLBACK_AFTER_S 600
#endif

// Em reserva: intervalo entre "rajadas" (conecta na TagoIO, envia, desconecta).
#ifndef FALLBACK_BURST_INTERVAL_S
#define FALLBACK_BURST_INTERVAL_S 60
#endif

// ---- Latencia Edge -> Nuvem -> Edge -------------------------------------------
// Intervalo entre amostras de eco (0 = desligado). So mede quando nao ha
// backlog para enviar.
#ifndef LATENCY_PROBE_INTERVAL_S
#define LATENCY_PROBE_INTERVAL_S 60
#endif
#define LATENCY_PROBE_TIMEOUT_MS 3000
