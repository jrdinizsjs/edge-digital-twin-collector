// =============================================================================
// cloud_pull.cpp  -  Implementacao da busca de parametros sintonizados
// =============================================================================
#include "cloud_pull.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <math.h>  // NAN

#include "github_ca.h"  // reaproveita as mesmas raizes ja usadas para o GitHub
                          // (Amazon/DigiCert/Sectigo) -- ver aviso no README
                          // sobre confirmar se api.tago.io usa a mesma cadeia
#include "settings.h"
#include "wifi_manager.h"

// v0.11.3: a busca periodica (HTTPS para api.tago.io, a cada 5 min) abre uma
// SEGUNDA sessao TLS enquanto o MQTT mantem a primeira. Suspeita de contribuir
// para os travamentos do envio (falta de memoria/conexao). Como o twin sera
// refeito sobre o Mosquitto/Node-RED, a busca fica desativada por padrao;
// para reativar: -DTWIN_PULL_ENABLED=1 no platformio.ini.
#ifndef TWIN_PULL_ENABLED
#define TWIN_PULL_ENABLED 0
#endif

static const uint32_t DEFAULT_PULL_INTERVAL_SEC = 300;  // 5 minutos
static const int32_t HTTP_CONNECT_TIMEOUT_MS = 15000;
static const uint16_t HTTP_READ_TIMEOUT_MS = 15000;

static volatile float lastRho = NAN;
static volatile uint32_t lastUpdateMillis = 0;
static volatile bool everUpdated = false;
static TaskHandle_t pullTaskHandle = nullptr;
static volatile bool forceNow = false;

static void runPull() {
  String deviceToken = settingsCloudGet("rest_device_token");
  if (deviceToken.length() == 0) {
    Serial.println("[twin] nao configurado: falta 'cloud rest_token <token>'");
    return;
  }
  if (wifiState() != WifiState::CONNECTED) {
    Serial.println("[twin] sem Wi-Fi no momento");
    return;
  }

  WiFiClientSecure client;
  client.setCACert(GITHUB_ROOT_CAS);  // ver aviso no topo do arquivo

  HTTPClient http;
  // "variables" no plural e "query=last_item": confirmado contra um exemplo
  // real de uso da API (nao inventado). qty=1 pede so o valor mais recente.
  String url = "https://api.tago.io/data?variables=twin_rho_rls&query=last_item&qty=1";
  if (!http.begin(client, url)) {
    Serial.println("[twin] falha ao iniciar a requisicao HTTPS");
    return;
  }
  http.setConnectTimeout(HTTP_CONNECT_TIMEOUT_MS);
  http.setTimeout(HTTP_READ_TIMEOUT_MS);
  http.addHeader("Device-Token", deviceToken);

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("[twin] falha na requisicao (codigo %d)\n", code);
    if (code == 401) Serial.println("[twin] 401: token invalido (confira 'cloud rest_token')");
    http.end();
    return;
  }

  String body = http.getString();
  http.end();

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body.c_str());  // .c_str(): evita ambiguidade de overload
  if (err) {
    Serial.printf("[twin] resposta ilegivel: %s\n", err.c_str());
    return;
  }

  // Formato esperado (confirmado na documentacao da TagoIO):
  // {"status":true,"result":[{"value":0.912,"time":"...","variable":"twin_rho_rls"}]}
  bool status = doc["status"] | false;
  JsonArray result = doc["result"].as<JsonArray>();
  if (!status || result.isNull() || result.size() == 0) {
    Serial.println("[twin] resposta sem dados (a nuvem ja rodou ao menos uma vez?)");
    return;
  }

  float value = result[0]["value"] | NAN;
  if (isnan(value)) {
    Serial.println("[twin] campo 'value' ausente ou invalido na resposta");
    return;
  }

  lastRho = value;
  lastUpdateMillis = millis();
  everUpdated = true;
  Serial.printf("[twin] rho(t) sintonizado atualizado: %.4f\n", value);
}

static void pullTask(void *) {
  vTaskDelay(pdMS_TO_TICKS(5000));  // da tempo do Wi-Fi conectar no boot
  uint32_t lastAttempt = 0;

  for (;;) {
    uint32_t intervalMs = settingsTwinGetIntervalSec() * 1000UL;
    bool timeIsUp = (millis() - lastAttempt) >= intervalMs;

    if (forceNow || timeIsUp) {
      forceNow = false;
      lastAttempt = millis();
      runPull();
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

void cloudPullStart() {
#if TWIN_PULL_ENABLED
  xTaskCreate(pullTask, "cloud_pull", 8192, nullptr, 1, &pullTaskHandle);
#else
  (void)pullTask;  // referencia a funcao para nao gerar aviso de "nao usada"
  Serial.println("[twin] busca periodica desativada nesta versao (v0.11.3)");
#endif
}

float cloudPullGetRho() { return lastRho; }

uint32_t cloudPullSecondsSinceUpdate() {
  if (!everUpdated) return UINT32_MAX;
  return (millis() - lastUpdateMillis) / 1000;
}

void cloudPullRequestNow() { forceNow = true; }
