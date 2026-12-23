// =============================================================================
// mqtt_cloud.cpp  -  Cliente do MQTT PROPRIO (Mosquitto) com TLS validado
// =============================================================================
// Ver mqtt_cloud.h para o contrato e a lista de topicos.
// =============================================================================
#include "mqtt_cloud.h"

#include <ArduinoJson.h>
#include <MQTT.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <cmath>
#include <time.h>

#include "eventlog.h"
#include "mqtt_ca.h"
#include "mqtt_config.h"
#include "settings.h"
#include "watchdog.h"

// Credenciais compiladas (fora do Git). Se o arquivo nao existir, o firmware
// compila mesmo assim (avisando) e depende do comando "mqtt user/pass".
#if __has_include("mqtt_credentials.h")
#include "mqtt_credentials.h"
#else
#warning "src/mqtt_credentials.h nao encontrado: copie mqtt_credentials.example.h e preencha (ou use 'mqtt user/pass' no console)"
#define MQTT_USER ""
#define MQTT_PASS ""
#endif

namespace {

// Texto do modelo de credenciais: se a senha ainda for este texto, a
// configuracao e considerada ausente (evita tentar logar com a senha de exemplo).
const char PASS_PLACEHOLDER[] = "COLOQUE_A_SENHA_AQUI";

// "Relogio valido" = depois de 14/11/2023. O TLS compara o prazo do certificado
// com time(nullptr); com o relogio em 1970 a validacao falharia.
const time_t VALID_TIME_MIN = 1700000000;

// ---- Objetos da conexao -------------------------------------------------------
WiFiClientSecure net;                                 // TCP + TLS (com a CA embutida)
MQTTClient client(MQTT_READ_BUF, MQTT_WRITE_BUF);     // protocolo MQTT por cima do TLS
SemaphoreHandle_t lockMutex = nullptr;                // protege "client" contra outra tarefa
bool begun = false;
bool caSet = false;
String hostCur;                                       // host ja configurado no cliente

// ---- Topicos (montados uma vez, a partir do serial) ---------------------------
char tTelemetry[64], tStatus[64], tDiag[64], tEvent[64];
char tRho[64], tEchoReq[64], tEchoResp[64], tSample[64];

// ---- Estado (escrito pela tarefa de nuvem; lido por qualquer tarefa) ------------
volatile bool up = false;            // conectado (ultima verificacao)
volatile bool cfgOk = false;
uint32_t downSinceMs = 0;
uint32_t nextAttemptMs = 0;
uint32_t backoffMs = 2000;
volatile uint32_t connects = 0;
volatile uint32_t fails = 0;
volatile uint32_t lastPubMs = 0;
volatile int lastLwErr = 0;
volatile int lastTlsErr = 0;

// ---- rho(t) recebido -----------------------------------------------------------
volatile bool rhoOk = false;
volatile float rhoValue = NAN;
volatile uint32_t rhoEpochV = 0;
volatile uint32_t rhoArrivedMs = 0;

// ---- Eco (medicao de latencia) ---------------------------------------------------
volatile bool echoGot = false;
volatile uint32_t echoWantId = 0;
volatile uint32_t echoRecvUs = 0;
uint32_t probeId = 0;

// Trava com tempo limite: quem nao conseguir a trava em "ms" desiste (nunca
// fica preso). Se o mutex ainda nao existe, nao ha como travar -> ok() = false.
struct Guard {
  bool held = false;
  explicit Guard(uint32_t ms) {
    if (lockMutex != nullptr) held = xSemaphoreTake(lockMutex, pdMS_TO_TICKS(ms)) == pdTRUE;
  }
  ~Guard() {
    if (held) xSemaphoreGive(lockMutex);
  }
  bool ok() const { return held; }
};

// ---- Configuracao: a NVS (console) tem prioridade sobre o arquivo compilado ------
struct Cfg {
  String host, user, pass;
};

Cfg loadCfg() {
  Cfg c;
  c.host = settingsCloudGet("mqtt_host");
  if (c.host.length() == 0) c.host = MQTT_HOST_DEFAULT;
  c.user = settingsCloudGet("mqtt_user");
  if (c.user.length() == 0) c.user = MQTT_USER;
  c.pass = settingsCloudGet("mqtt_pass");
  if (c.pass.length() == 0) c.pass = MQTT_PASS;
  return c;
}

bool cfgValid(const Cfg &c) {
  return c.host.length() > 0 && c.user.length() > 0 && c.pass.length() > 0 && c.pass != PASS_PLACEHOLDER;
}

// ---- Mensagens recebidas ----------------------------------------------------------
// Chamada de DENTRO de client.loop()/publish(): so guarda dados, nunca publica.
void onMessage(MQTTClient *, char topic[], char payload[], int length) {
  const uint32_t nowUs = micros();  // primeiro de tudo: a medicao de latencia nao pode esperar o JSON
  if (length <= 0) return;

  if (strcmp(topic, tRho) == 0) {
    JsonDocument doc;
    if (deserializeJson(doc, payload, (size_t)length) != DeserializationError::Ok) return;
    float r = doc["rho"] | (float)NAN;
    if (!std::isfinite(r)) return;
    rhoValue = r;
    rhoEpochV = doc["t"] | 0u;
    rhoArrivedMs = millis();
    rhoOk = true;
  } else if (strcmp(topic, tEchoResp) == 0) {
    JsonDocument doc;
    if (deserializeJson(doc, payload, (size_t)length) != DeserializationError::Ok) return;
    uint32_t id = doc["id"] | 0u;
    if (id != 0 && id == echoWantId) {  // ignora eco atrasado de uma requisicao antiga
      echoRecvUs = nowUs;
      echoGot = true;
    }
  }
}

// Tenta conectar UMA vez. Chamada com a trava ja tomada.
void connectNow(const Cfg &cfg) {
  wdBeat(WD_CLOUD, 9);  // etapa 9: conectando ao broker proprio (DNS + TCP + TLS + login)
  Serial.printf("[mqtt] conectando a %s:%d ...\n", cfg.host.c_str(), MQTT_PORT);

  bool ok = client.connect(MQTT_CLIENT_ID, cfg.user.c_str(), cfg.pass.c_str());
  if (ok) {
    // Troca o "offline" retido (Last Will) por "online" retido e assina os
    // topicos Nuvem -> Edge. A mensagem retida twin/rho chega logo apos a assinatura.
    client.publish(tStatus, "online", 6, true, 1);
    client.subscribe(tRho, 1);
    client.subscribe(tEchoResp, 1);
    ok = client.connected();  // alguma das operacoes acima pode ter derrubado a conexao
  }

  if (!ok) {
    char tlsText[100] = {0};
    int tlsErr = net.lastError(tlsText, sizeof(tlsText));  // codigo mbedTLS (0 = nao foi erro de TLS)
    lastLwErr = (int)client.lastError();
    lastTlsErr = tlsErr;
    fails = fails + 1;
    backoffMs = backoffMs * 2 > 60000 ? 60000 : backoffMs * 2;
    nextAttemptMs = millis() + backoffMs;
    Serial.printf("[mqtt] falha: lwmqtt=%d (%s) rc=%d tls=%d '%s'; nova tentativa em %u s\n",
                  lastLwErr, mqtt_cloud::errName(lastLwErr), (int)client.returnCode(), tlsErr,
                  tlsText, (unsigned)(backoffMs / 1000));
    // Registra a 1a falha, a 5a e depois a cada 50 (evita inundar o registro de eventos).
    // a = erro da biblioteca, b = falhas seguidas, c = codigo TLS (ex.: -9984 = certificado nao confere).
    if (fails == 1 || fails == 5 || fails % 50 == 0)
      eventLog(EVT_MQTT_CONNECT_FAIL, lastLwErr, (int32_t)fails, tlsErr);
    return;
  }

  fails = 0;
  backoffMs = 2000;
  connects = connects + 1;
  lastLwErr = 0;
  lastTlsErr = 0;
  up = true;
  eventLog(EVT_MQTT_UP, (int32_t)connects);
  Serial.println("[mqtt] conectado");
}

}  // namespace

namespace mqtt_cloud {

void begin() {
  if (begun) return;
  lockMutex = xSemaphoreCreateMutex();

  const char *s = MQTT_SERIAL;
  snprintf(tTelemetry, sizeof(tTelemetry), "gemeo-digital/edge/%s/telemetria", s);
  snprintf(tStatus, sizeof(tStatus), "gemeo-digital/edge/%s/status", s);
  snprintf(tDiag, sizeof(tDiag), "gemeo-digital/edge/%s/diag", s);
  snprintf(tEvent, sizeof(tEvent), "gemeo-digital/edge/%s/evento", s);
  snprintf(tRho, sizeof(tRho), "gemeo-digital/edge/%s/twin/rho", s);
  snprintf(tEchoReq, sizeof(tEchoReq), "gemeo-digital/edge/%s/latencia/req", s);
  snprintf(tEchoResp, sizeof(tEchoResp), "gemeo-digital/edge/%s/latencia/resp", s);
  snprintf(tSample, sizeof(tSample), "gemeo-digital/edge/%s/latencia/amostra", s);

  client.begin(net);
  // keepalive, sessao LIMPA (o Edge reassina a cada conexao), tempo limite por operacao.
  client.setOptions(MQTT_KEEPALIVE_S, true, MQTT_TIMEOUT_MS);
  // Last Will: se a placa sumir sem DISCONNECT, o broker publica "offline" (retido, QoS 1).
  client.setWill(tStatus, "offline", true, 1);
  client.onMessageAdvanced(onMessage);

  downSinceMs = millis();
  cfgOk = cfgValid(loadCfg());
  begun = true;
}

void service() {
  if (!begun) begin();
  Guard g(200);
  if (!g.ok()) return;  // outra tarefa esta usando o cliente (reinicio planejado)

  bool c = client.connected();
  if (c) {
    client.loop();  // atende a rede e o keepalive; derruba a conexao se algo falhar
    c = client.connected();
  }
  if (c) {
    up = true;
    return;
  }

  // ---- desconectado ----
  if (up) {  // acabou de cair
    up = false;
    downSinceMs = millis();
    lastLwErr = (int)client.lastError();
    eventLog(EVT_MQTT_DOWN, lastLwErr);
    Serial.printf("[mqtt] conexao caiu (erro %d: %s)\n", lastLwErr, errName(lastLwErr));
  }

  if (WiFi.status() != WL_CONNECTED) return;

  uint32_t now = millis();
  if ((int32_t)(now - nextAttemptMs) < 0) return;  // espera crescente entre tentativas

  // Sem hora valida o TLS falharia sempre: nao gasta a tentativa.
  if (time(nullptr) <= VALID_TIME_MIN) {
    nextAttemptMs = now + 5000;
    return;
  }

  Cfg cfg = loadCfg();  // relido a cada tentativa: "mqtt user/pass/host" vale sem reiniciar
  cfgOk = cfgValid(cfg);
  if (!cfgOk) {
    nextAttemptMs = now + 30000;
    return;
  }

  if (!caSet) {
    net.setCACert(MQTT_CA_PEM);                    // validacao do certificado: NUNCA setInsecure()
    net.setHandshakeTimeout(MQTT_TLS_HANDSHAKE_S);
    net.setTimeout(MQTT_TCP_TIMEOUT_S);
    caSet = true;
  }
  if (cfg.host != hostCur) {
    client.setHost(cfg.host.c_str(), MQTT_PORT);
    hostCur = cfg.host;
  }
  connectNow(cfg);
}

bool configured() { return cfgOk; }
bool isConnected() { return up; }
uint32_t connectCount() { return connects; }
uint32_t failStreak() { return fails; }
uint32_t downSeconds() { return up ? 0 : (millis() - downSinceMs) / 1000UL; }
uint32_t lastPublishMs() { return lastPubMs; }
int lastError() { return lastLwErr; }
int lastTlsError() { return lastTlsErr; }

const char *errName(int e) {
  switch (e) {
    case 0:   return "ok";
    case -1:  return "buffer curto";
    case -2:  return "varnum overflow";
    case -3:  return "falha ao conectar (rede/TLS)";
    case -4:  return "timeout de rede";
    case -5:  return "falha de leitura";
    case -6:  return "falha de escrita";
    case -7:  return "tamanho restante excede";
    case -8:  return "tamanho restante difere";
    case -9:  return "pacote ausente/errado (sem PUBACK?)";
    case -10: return "conexao negada (usuario/senha?)";
    case -11: return "assinatura recusada";
    case -12: return "suback overflow";
    case -13: return "pong timeout";
    default:  return "?";
  }
}

bool publish(Topic topic, const char *json, size_t len) {
  Guard g(3000);
  if (!g.ok()) return false;
  if (!client.connected()) {
    up = false;
    return false;
  }

  const char *t = tTelemetry;
  int qos = 1;
  switch (topic) {
    case Topic::TELEMETRY:       t = tTelemetry; qos = 1; break;
    case Topic::EVENT:           t = tEvent;     qos = 1; break;
    case Topic::DIAG:            t = tDiag;      qos = 0; break;
    case Topic::LATENCY_SAMPLE:  t = tSample;    qos = 0; break;
  }

  uint32_t t0 = millis();
  // Com QoS 1 a biblioteca ESPERA o PUBACK (ate MQTT_TIMEOUT_MS) e confere o numero
  // do pacote: true = o broker confirmou esta mensagem.
  bool ok = client.publish(t, json, (int)len, false, qos);
  if (topic == Topic::TELEMETRY && ok) lastPubMs = millis() - t0;
  if (!ok) lastLwErr = (int)client.lastError();
  up = client.connected();  // em caso de erro a biblioteca fecha a conexao
  return ok;
}

bool probeLatency(uint32_t &id, uint32_t &rttUs, uint32_t &ackMs, uint32_t timeoutMs) {
  Guard g(timeoutMs + 1000);
  if (!g.ok() || !client.connected()) return false;

  id = ++probeId;
  char req[32];
  int n = snprintf(req, sizeof(req), "{\"id\":%lu}", (unsigned long)id);

  echoGot = false;
  echoWantId = id;

  // Relogio unico: o da placa. micros() (e nao o RTC, de 1 s de resolucao).
  uint32_t t0Us = micros();
  uint32_t t0Ms = millis();
  bool ok = client.publish(tEchoReq, req, n, false, 1);
  ackMs = millis() - t0Ms;
  if (!ok) {
    up = client.connected();
    return false;
  }

  // Espera o eco chamando loop() a cada ~1 ms, para o atraso medido ser o da
  // rede e nao o de uma pausa da tarefa.
  while (!echoGot && (millis() - t0Ms) < timeoutMs) {
    client.loop();
    if (echoGot) break;
    if (!client.connected()) break;
    delay(1);
  }
  up = client.connected();
  if (!echoGot) return false;
  rttUs = echoRecvUs - t0Us;  // aritmetica sem sinal: correta mesmo com a volta do micros()
  return true;
}

bool rhoValid() { return rhoOk; }
float rho() { return rhoValue; }
uint32_t rhoEpoch() { return rhoEpochV; }
uint32_t rhoAgeS() { return rhoOk ? (millis() - rhoArrivedMs) / 1000UL : UINT32_MAX; }

void publishOfflineAndStop() {
  Guard g(2000);
  if (!g.ok()) return;  // cliente ocupado: o Last Will avisa a nuvem em ~1,5 x keepalive
  if (!client.connected()) return;
  client.publish(tStatus, "offline", 7, true, 1);
  client.disconnect();  // DISCONNECT limpo: nao dispara o Last Will, por isso o "offline" acima
  up = false;
}

void forceReconnect() {
  Guard g(2000);
  if (!g.ok()) return;
  client.disconnect();
  net.stop();  // fecha o socket e libera os buffers do TLS
  up = false;
  downSinceMs = millis();
  nextAttemptMs = 0;
}

}  // namespace mqtt_cloud
