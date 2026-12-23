// =============================================================================
// tagotip_client.cpp  -  Implementacao do cliente TagoTiP sobre MQTT
// =============================================================================
#include "tagotip_client.h"
#include <PubSubClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <time.h>
#include "settings.h"
#include "tago_ca.h"
#include "eventlog.h"
#include "watchdog.h"

// Porta 8883: MQTT com TLS. Antes de conectar, a placa PRECISA saber a
// data/hora atual, porque o certificado do servidor tem um prazo de
// validade e a checagem falharia com o relogio ainda em 1970. Isso ja e
// resolvido pelo modulo RTC (rtcSyncFromNtp, chamado automaticamente ao
// conectar no Wi-Fi), mas por seguranca este modulo tambem confere sozinho
// antes de tentar o TLS (ver ensureTime() abaixo).
static const uint16_t DEFAULT_MQTT_PORT = 8883;

// Tempo minimo entre tentativas de reconexao, para nao martelar o broker se
// as credenciais estiverem erradas ou a rede estiver instavel.
static const uint32_t RECONNECT_INTERVAL_MS = 5000;

// O buffer padrao da PubSubClient (256 bytes) e pequeno demais para os
// nossos ~42 campos por leitura (payload tipico de ~1,1-1,3 KB). 1536 bytes
// da folga confortavel mesmo se novos campos forem adicionados depois.
static const uint16_t MQTT_BUFFER_SIZE = 1536;

static WiFiClientSecure netClient;   // conexao TCP com TLS
static PubSubClient mqtt(netClient);

static char pushTopic[48];
static char ackTopic[48];
static uint32_t lastReconnectAttempt = 0;
static bool caConfigured = false;
static uint32_t connectCount = 0;
static uint32_t connectFails = 0;   // falhas de conexao seguidas  // conexoes MQTT bem-sucedidas desde o boot

static volatile TagoTipAck lastAck = TagoTipAck::NONE;
static String lastErrorText;

// Configuracao lida da NVS. Recarregada a cada tentativa de reconexao, para
// que uma alteracao pelo console (ex.: "cloud host ...") valha sem reiniciar.
struct TagoTipConfig {
  String host;
  String user;
  String pass;
  String serial;
};

static TagoTipConfig loadConfig() {
  TagoTipConfig cfg;
  cfg.host = settingsCloudGet("host");
  cfg.user = settingsCloudGet("user");
  cfg.pass = settingsCloudGet("pass");
  cfg.serial = settingsCloudGet("serial");
  return cfg;
}

// -----------------------------------------------------------------------------
// Chamada pela PubSubClient sempre que uma mensagem chega no topico ack
// (assinado no connect). Aqui interpretamos as respostas do protocolo:
//   OK|N            -> sucesso, N pontos de dado armazenados
//   ERR|<motivo>    -> falha, com o motivo depois do "|"
//   CMD|<comando>   -> comando do servidor (nao tratado nesta versao)
// -----------------------------------------------------------------------------
static void onMqttMessage(char *topic, uint8_t *payload, unsigned int length) {
  (void)topic;  // so temos um topico assinado; nao precisa checar qual e

  char msg[200];
  unsigned int n = length < sizeof(msg) - 1 ? length : sizeof(msg) - 1;
  memcpy(msg, payload, n);
  msg[n] = '\0';

  Serial.printf("[cloud] ack: %s\n", msg);

  // Alguns brokers da TagoIO prefixam a resposta com "ACK|" antes do
  // OK/ERR/CMD (nao documentado assim na especificacao publica, mas
  // observado na pratica). Removemos esse prefixo, se existir, antes de
  // interpretar o restante.
  const char *body = msg;
  if (strncmp(body, "ACK|", 4) == 0) body += 4;

  if (strncmp(body, "OK|", 3) == 0) {
    lastAck = TagoTipAck::OK;
    lastErrorText = "";
  } else if (strncmp(body, "ERR|", 4) == 0) {
    lastAck = TagoTipAck::ERROR;
    lastErrorText = String(body + 4);
  } else if (strncmp(body, "CMD|", 4) == 0) {
    // Reservado para o futuro (ex.: comandos remotos). So registramos o log.
    Serial.printf("[cloud] comando recebido (nao tratado): %s\n", body + 4);
  }
}

void tagotipInit() {
  mqtt.setBufferSize(MQTT_BUFFER_SIZE);
  mqtt.setCallback(onMqttMessage);
}

// "Relogio valido" = depois de 14/11/2023. Sem isso, a checagem do prazo de
// validade do certificado do servidor falharia (o ESP32 acorda em 1970).
static const time_t VALID_TIME_MIN = 1700000000;

void tagotipLoop() {
  bool nowConnected = mqtt.connected();
  // v0.12.7: a TagoIO e so RESERVA (conecta em rajadas e desconecta). Os eventos
  // MQTT_UP/DOWN/CONNECT_FAIL passaram a descrever o broker PROPRIO (mqtt_cloud.cpp);
  // registrar tambem os da TagoIO inundaria o registro a cada rajada.

  if (nowConnected) {
    wdBeat(WD_CLOUD, 8);  // etapa 8: lendo/mantendo a conexao MQTT ja aberta
    mqtt.loop();          // processa mensagens recebidas e mantem o keep-alive
    return;
  }

  // Desconectado: tenta de novo, respeitando o intervalo minimo.
  uint32_t now = millis();
  if (now - lastReconnectAttempt < RECONNECT_INTERVAL_MS) return;
  lastReconnectAttempt = now;

  // Sem hora valida, a validacao do certificado TLS vai falhar de qualquer
  // jeito. O modulo RTC ja tenta sincronizar sozinho ao conectar no Wi-Fi;
  // aqui so evitamos gastar uma tentativa de handshake TLS fadada ao erro.
  if (time(nullptr) <= VALID_TIME_MIN) return;

  if (!caConfigured) {
    netClient.setCACert(TAGO_ROOT_CAS);
    // Tempos maximos de espera (v0.12.1). Os padroes do framework sao longos
    // (handshake TLS: 120 s; conexao TCP: 30 s) e, com a rede instavel, deixavam
    // a tarefa de nuvem PRESA por mais de 2 min dentro de mqtt.connect(). Agora
    // o pior caso e ~4 s (DNS) + 10 s (TCP) + 20 s (TLS) = ~34 s.
    netClient.setHandshakeTimeout(20);  // segundos
    netClient.setTimeout(10);           // segundos
    caConfigured = true;
  }

  TagoTipConfig cfg = loadConfig();
  if (cfg.host.length() == 0 || cfg.user.length() == 0 ||
      cfg.pass.length() == 0 || cfg.serial.length() == 0) {
    return;  // ainda nao configurado; nao ha o que tentar
  }

  // Monta os topicos ($tip/{serial}/push e /ack) uma vez, quando o serial
  // muda (comparado pelo conteudo, simples e barato nesta escala).
  snprintf(pushTopic, sizeof(pushTopic), "$tip/%s/push", cfg.serial.c_str());
  snprintf(ackTopic, sizeof(ackTopic), "$tip/%s/ack", cfg.serial.c_str());

  mqtt.setServer(cfg.host.c_str(), DEFAULT_MQTT_PORT);

  wdBeat(WD_CLOUD, 7);  // etapa 7: DNS + TCP + TLS + login MQTT (mqtt.connect)
  Serial.printf("[cloud] conectando a %s:%u...\n", cfg.host.c_str(), (unsigned)DEFAULT_MQTT_PORT);
  // client id: qualquer texto serve para o broker da TagoIO (a identidade
  // real vem do usuario/senha). Usamos o serial para facilitar diagnostico.
  if (mqtt.connect(cfg.serial.c_str(), cfg.user.c_str(), cfg.pass.c_str())) {
    connectCount++;
    connectFails = 0;
    Serial.println("[cloud] MQTT conectado");
    // QoS 1: o broker confirma cada assinatura; combina com o ACK do
    // protocolo, que tambem esperamos por confirmacao explicita.
    mqtt.subscribe(ackTopic, 1);
  } else {
    Serial.printf("[cloud] falha ao conectar (state=%d)\n", mqtt.state());
    connectFails++;
  }
}

bool tagotipIsConnected() { return mqtt.connected(); }

bool tagotipPublishReading(const TagoTipField *fields, int fieldCount,
                            const String &timestampText,
                            const char *tsVariable) {
  if (!mqtt.connected()) return false;
  if (fieldCount <= 0 || fieldCount > 90) return false;  // folga do limite de 100

  // Monta o payload no formato TagoTiP: [nome:=valor#unidade;...]
  String payload = "[";
  for (int i = 0; i < fieldCount; i++) {
    if (i > 0) payload += ";";
    payload += fields[i].name;
    payload += ":=";
    payload += String(fields[i].value, 2);
    if (fields[i].unit != nullptr) {
      payload += "#";
      payload += fields[i].unit;
    }
  }
  // Hora do RTC como texto simples, so para conferencia visual no painel.
  // Sem espacos/dois-pontos, para nao arriscar caracteres fora do que a
  // gramatica do protocolo aceita em valores de texto (nao confirmado com
  // testes ao vivo ainda). A hora "oficial" da pesquisa continua sendo a
  // gravada no CSV do cartao SD.
  String safeTs = timestampText;
  safeTs.replace(" ", "_");
  safeTs.replace(":", "-");
  payload += ";";
  payload += tsVariable;
  payload += "=";
  payload += safeTs;
  payload += "]";

  if (payload.length() > 1400) {  // folga generosa abaixo do limite de 16 KB
    Serial.println("[cloud] payload grande demais, nao enviado");
    return false;
  }

  lastAck = TagoTipAck::NONE;
  lastErrorText = "";
  bool sent = mqtt.publish(pushTopic, payload.c_str());
  if (!sent) Serial.println("[cloud] falha ao publicar (buffer/conexao)");
  return sent;
}

void tagotipForceReconnect() {
  mqtt.disconnect();   // fecha o MQTT (envia DISCONNECT se ainda der)
  netClient.stop();    // fecha o socket e libera os buffers do TLS
  lastReconnectAttempt = 0;  // permite tentar reconectar ja na proxima volta
}

// Desconexao PROPOSITAL (fim de uma rajada da reserva): fecha o MQTT e o socket
// TLS, liberando a memoria para o broker proprio tentar a sua vez. Diferente de
// tagotipForceReconnect(), nao pede reconexao imediata.
void tagotipDisconnect() {
  mqtt.disconnect();
  netClient.stop();
}

uint32_t tagotipReconnectCount() { return connectCount; }

TagoTipAck tagotipLastAck() { return lastAck; }
String tagotipLastError() { return lastErrorText; }
