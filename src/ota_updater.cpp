// =============================================================================
// ota_updater.cpp  -  Implementacao do OTA
// =============================================================================
#include "ota_updater.h"
#include "mqtt_cloud.h"

#include <ArduinoJson.h>      // le o version.json
#include <HTTPClient.h>       // cliente HTTP/HTTPS
#include <Update.h>           // grava o firmware novo na particao de reserva
#include <WiFi.h>
#include <WiFiClientSecure.h> // conexao segura (TLS)
#include <ctype.h>
#include <esp_ota_ops.h>
#include <time.h>
#include "mbedtls/sha256.h"   // calculo do SHA-256

#include "github_ca.h"
#include "settings.h"
#include "eventlog.h"
#include "wifi_manager.h"

#ifndef FW_VERSION
#define FW_VERSION "0.0.0"
#endif

// Primeira verificacao automatica: quanto tempo depois de ligar/conectar.
static const uint32_t OTA_FIRST_CHECK_DELAY_MS = 60UL * 1000UL;
// O intervalo ENTRE verificacoes automaticas nao e mais fixo: vem da NVS
// (settingsOtaGetIntervalSec), ajustavel pelo console com "ota interval".
// Isso permite deixar bem curto (ex.: 60 s) durante testes e depois
// aumentar (ex.: 3600 s = 1 h, ou 86400 s = 1x/dia) sem recompilar.

// Tempos limite das conexoes (milissegundos).
static const int32_t HTTP_CONNECT_TIMEOUT_MS = 15000;
static const uint16_t HTTP_READ_TIMEOUT_MS = 20000;

// "Relogio valido" = depois de 14/11/2023. Antes disso o ESP32 ainda esta em
// 1970 (nao sabe a data).
static const time_t VALID_TIME_MIN = 1700000000;

enum class OtaMode { NONE, CHECK, UPDATE };

static TaskHandle_t otaTaskHandle = nullptr;
static volatile OtaMode pendingMode = OtaMode::NONE;

// Configuracao lida da NVS.
struct OtaConfig {
  String repo;   // "dono/repositorio", ex.: usuario/repositorio
  String token;  // token do GitHub (somente leitura)
};

static OtaConfig loadConfig() {
  OtaConfig cfg;
  cfg.repo = settingsOtaGet("repo");
  cfg.token = settingsOtaGet("token");
  return cfg;
}

// -----------------------------------------------------------------------------
// HORARIO (NTP)
// POR QUE: para validar o certificado do GitHub, o ESP32 precisa saber a data
// (o certificado tem "valido de/ate"). Sem RTC ajustado, o relogio comeca em
// 1970 e a validacao falharia. Entao pedimos a hora a servidores NTP (porta UDP
// 123 precisa estar liberada na rede).
// -----------------------------------------------------------------------------
static bool ensureTime() {
  if (time(nullptr) > VALID_TIME_MIN) return true;

  Serial.println("[ota] sincronizando horario (NTP)...");
  configTzTime("BRT3", "pool.ntp.org", "time.google.com");  // horario de Brasilia (ver comentario em rtc.cpp sobre o bug do newlib com "<...>")
  for (int i = 0; i < 30; i++) {                        // ate ~15 s
    delay(500);
    time_t now = time(nullptr);
    if (now > VALID_TIME_MIN) {
      struct tm t;
      gmtime_r(&now, &t);
      Serial.printf("[ota] horario UTC: %04d-%02d-%02d %02d:%02d:%02d\n",
                    t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                    t.tm_hour, t.tm_min, t.tm_sec);
      return true;
    }
  }
  return false;
}

// -----------------------------------------------------------------------------
// VERSOES: "0.3.1" -> tres numeros, comparados um a um (maior.menor.correcao).
// -----------------------------------------------------------------------------
static bool parseVersion(const String &text, int out[3]) {
  out[0] = out[1] = out[2] = 0;
  return sscanf(text.c_str(), "%d.%d.%d", &out[0], &out[1], &out[2]) == 3;
}

// Retorna -1 se a < b, 0 se iguais, 1 se a > b.
static int compareVersion(const int a[3], const int b[3]) {
  for (int i = 0; i < 3; i++) {
    if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
  }
  return 0;
}

// -----------------------------------------------------------------------------
// "SUMIDOURO" DO FIRMWARE
// O HTTPClient sabe ler a resposta do servidor (inclusive quando ela vem em
// pedacos, "chunked") e entregar os bytes a um objeto do tipo Stream. Aqui esse
// objeto faz DUAS coisas com cada pedaco recebido:
//   1) grava na particao de reserva (Update.write);
//   2) alimenta o calculo do SHA-256.
// Assim nao precisamos guardar o firmware inteiro na RAM (~1 MB nao caberia).
// -----------------------------------------------------------------------------
class FirmwareSink : public Stream {
 public:
  explicit FirmwareSink(uint32_t expectedSize) : total_(expectedSize) {
    mbedtls_sha256_init(&sha_);
    mbedtls_sha256_starts_ret(&sha_, 0);  // 0 = SHA-256 (1 seria SHA-224)
  }
  ~FirmwareSink() { mbedtls_sha256_free(&sha_); }

  // Chamado pelo HTTPClient a cada bloco recebido.
  size_t write(const uint8_t *buf, size_t len) override {
    if (failed_) return 0;
    if (Update.write(const_cast<uint8_t *>(buf), len) != len) {  // gravou tudo?
      failed_ = true;
      return 0;
    }
    mbedtls_sha256_update_ret(&sha_, buf, len);
    bytes_ += len;

    // Progresso a cada 10%.
    uint32_t decile = total_ ? (uint32_t)((uint64_t)bytes_ * 10 / total_) : 0;
    if (decile > lastDecile_) {
      lastDecile_ = decile;
      Serial.printf("[ota] %u%% (%u de %u bytes)\n", (unsigned)(decile * 10),
                    (unsigned)bytes_, (unsigned)total_);
    }
    return len;
  }
  size_t write(uint8_t b) override { return write(&b, 1); }

  // Metodos exigidos pela classe Stream, mas sem uso aqui (so escrevemos).
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }

  bool failed() const { return failed_; }
  uint32_t bytes() const { return bytes_; }

  // Finaliza o calculo e devolve o SHA-256 em texto hexadecimal minusculo.
  String sha256Hex() {
    uint8_t digest[32];
    mbedtls_sha256_finish_ret(&sha_, digest);
    String hex;
    char part[3];
    for (int i = 0; i < 32; i++) {
      snprintf(part, sizeof(part), "%02x", digest[i]);
      hex += part;
    }
    return hex;
  }

 private:
  mbedtls_sha256_context sha_;
  uint32_t total_;
  uint32_t bytes_ = 0;
  uint32_t lastDecile_ = 0;
  bool failed_ = false;
};

// -----------------------------------------------------------------------------
// DOWNLOAD DO GITHUB
// Usa a API oficial "contents" com o formato "raw": devolve o conteudo do
// arquivo diretamente, sem redirecionamento. O token vai no cabecalho
// Authorization e NUNCA e impresso no log.
//
// Retorna o codigo HTTP (200 = ok) ou um numero negativo se a conexao falhou.
//   - Se `sink` != nullptr: os bytes vao para o sink e *bytesOut recebe o total.
//   - Se `body`  != nullptr: o texto da resposta e guardado (arquivos pequenos).
// -----------------------------------------------------------------------------
static int githubFetch(const OtaConfig &cfg, const String &file, Stream *sink,
                       String *body, int *bytesOut) {
  WiFiClientSecure client;
  client.setCACert(GITHUB_ROOT_CAS);  // so confia em certificados dessas raizes

  HTTPClient http;
  String url = "https://api.github.com/repos/" + cfg.repo + "/contents/" + file;
  if (!http.begin(client, url)) return -100;

  http.setConnectTimeout(HTTP_CONNECT_TIMEOUT_MS);
  http.setTimeout(HTTP_READ_TIMEOUT_MS);
  http.setUserAgent(String("edge-collector/") + FW_VERSION);  // GitHub exige User-Agent
  http.addHeader("Authorization", "Bearer " + cfg.token);
  http.addHeader("Accept", "application/vnd.github.raw+json");
  http.addHeader("X-GitHub-Api-Version", "2022-11-28");
  // Redirecionamentos ficam DESLIGADOS (padrao): se o GitHub redirecionasse, o
  // HTTPClient reenviaria o token para outro servidor. Preferimos falhar.
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);

  int code = http.GET();

  if (code < 0) {
    // Falha antes de haver resposta HTTP: DNS, conexao ou TLS.
    char tlsMsg[100] = "";
    client.lastError(tlsMsg, sizeof(tlsMsg));
    Serial.printf("[ota] falha de conexao: %s | TLS: %s\n",
                  HTTPClient::errorToString(code).c_str(), tlsMsg);
    http.end();
    return code;
  }

  if (code == HTTP_CODE_OK) {
    if (sink != nullptr) {
      int n = http.writeToStream(sink);  // le a resposta e entrega ao sink
      if (n < 0) {
        Serial.printf("[ota] erro durante o download: %s\n",
                      HTTPClient::errorToString(n).c_str());
        http.end();
        return n;
      }
      if (bytesOut) *bytesOut = n;
    } else if (body != nullptr) {
      *body = http.getString();
    }
  }
  http.end();
  return code;
}

// Traduz um codigo de erro em uma dica do que verificar.
static void reportHttpError(int code, const String &file) {
  Serial.printf("[ota] falha ao obter '%s' (codigo %d)\n", file.c_str(), code);
  switch (code) {
    case 401: Serial.println("[ota] 401: token invalido ou vencido (ota token ...)"); break;
    case 403: Serial.println("[ota] 403: sem permissao (Contents: Read-only?) ou limite de requisicoes"); break;
    case 404: Serial.println("[ota] 404: arquivo/repositorio nao existe, OU o token nao tem acesso a ele"); break;
    default:  break;
  }
}

static bool isSafeFileName(const String &name) {
  if (name.length() == 0 || name.length() > 64) return false;
  for (unsigned i = 0; i < name.length(); i++) {
    char c = name[i];
    bool ok = isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-';
    if (!ok) return false;
  }
  return true;
}

// -----------------------------------------------------------------------------
// ROTINA PRINCIPAL: consulta e (opcionalmente) instala.
// -----------------------------------------------------------------------------
static void runOta(bool install) {
  OtaConfig cfg = loadConfig();
  if (cfg.repo.length() == 0 || cfg.token.length() == 0) {
    Serial.println("[ota] nao configurado. Use: ota repo dono/repositorio  e  ota token <token>");
    return;
  }
  if (wifiState() != WifiState::CONNECTED) {
    Serial.println("[ota] sem Wi-Fi no momento");
    return;
  }
  if (!ensureTime()) {
    Serial.println("[ota] sem horario valido (NTP falhou); nao da para validar o certificado");
    return;
  }

  // ---- 1) Ler o version.json --------------------------------------------------
  Serial.printf("[ota] consultando %s (versao atual %s)...\n", cfg.repo.c_str(), FW_VERSION);
  String body;
  int code = githubFetch(cfg, "version.json", nullptr, &body, nullptr);
  if (code != HTTP_CODE_OK) {
    if (code > 0) reportHttpError(code, "version.json");
    return;
  }

  // O Bloco de Notas do Windows costuma gravar UTF-8 com "BOM" (3 bytes
  // invisiveis no inicio: EF BB BF), que o leitor de JSON nao aceita. Se
  // existirem, pulamos esses 3 bytes.
  const char *json = body.c_str();
  if (body.length() >= 3 && (uint8_t)json[0] == 0xEF && (uint8_t)json[1] == 0xBB &&
      (uint8_t)json[2] == 0xBF) {
    json += 3;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, json);
  if (err) {
    Serial.printf("[ota] version.json invalido: %s\n", err.c_str());
    return;
  }
  String remoteVersion = doc["version"] | "";
  String file = doc["file"] | "firmware.bin";
  String sha256 = doc["sha256"] | "";
  uint32_t size = doc["size"] | 0UL;

  int remoteV[3], localV[3];
  if (!parseVersion(remoteVersion, remoteV) || !parseVersion(FW_VERSION, localV)) {
    Serial.printf("[ota] versao invalida (remota '%s', local '%s')\n",
                  remoteVersion.c_str(), FW_VERSION);
    return;
  }
  if (!isSafeFileName(file) || size == 0 || sha256.length() != 64) {
    Serial.println("[ota] version.json incompleto (precisa de file, size e sha256 com 64 caracteres)");
    return;
  }

  // ---- 2) Comparar versoes ----------------------------------------------------
  int cmp = compareVersion(remoteV, localV);
  if (cmp <= 0) {
    Serial.printf("[ota] nada a fazer: publicada %s, em execucao %s\n",
                  remoteVersion.c_str(), FW_VERSION);
    return;
  }
  Serial.printf("[ota] versao nova disponivel: %s (em execucao %s)\n",
                remoteVersion.c_str(), FW_VERSION);
  if (!install) {
    Serial.println("[ota] para instalar use: ota update");
    return;
  }

  // ---- 3) Baixar e gravar -----------------------------------------------------
  eventLog(EVT_OTA_START, (int32_t)size, 0, 0, remoteVersion.c_str());
  eventlogFlush(500);
  Serial.printf("[ota] baixando %s (%u bytes)...\n", file.c_str(), (unsigned)size);
  // Reserva a particao de reserva. Falha, por exemplo, se o arquivo for maior
  // que o espaco disponivel.
  if (!Update.begin(size)) {
    Update.printError(Serial);
    eventLog(EVT_OTA_FAIL, 1, (int32_t)Update.getError());
    return;
  }

  FirmwareSink sink(size);
  int bytes = 0;
  int rc = githubFetch(cfg, file, &sink, nullptr, &bytes);
  if (rc != HTTP_CODE_OK) {
    Update.abort();  // descarta o que foi gravado; a particao ativa nao e tocada
    if (rc > 0) reportHttpError(rc, file);
    eventLog(EVT_OTA_FAIL, 2, rc);
    return;
  }

  // ---- 4) Conferencias ANTES de ativar ---------------------------------------
  if (sink.failed() || sink.bytes() != size || (uint32_t)bytes != size) {
    Update.abort();
    Serial.printf("[ota] recebido %u bytes, esperado %u (ou erro de gravacao). Descartado.\n",
                  (unsigned)sink.bytes(), (unsigned)size);
    eventLog(EVT_OTA_FAIL, 3, (int32_t)sink.bytes());
    return;
  }
  String got = sink.sha256Hex();
  if (!got.equalsIgnoreCase(sha256)) {
    Update.abort();
    Serial.println("[ota] SHA-256 NAO CONFERE. Firmware descartado.");
    Serial.printf("[ota]   esperado: %s\n", sha256.c_str());
    Serial.printf("[ota]   recebido: %s\n", got.c_str());
    eventLog(EVT_OTA_FAIL, 4);
    return;
  }
  Serial.println("[ota] tamanho e SHA-256 conferem");

  // ---- 5) Ativar --------------------------------------------------------------
  // Update.end() valida a imagem e so entao marca a particao nova para o
  // proximo boot. Ate aqui, se algo falhasse, a placa continuaria no firmware antigo.
  if (!Update.end()) {
    Update.printError(Serial);
    eventLog(EVT_OTA_FAIL, 5, (int32_t)Update.getError());
    return;
  }
  eventLog(EVT_OTA_OK, 0, 0, 0, remoteVersion.c_str());
  eventlogFlush(1500);
  Serial.println("[ota] firmware novo gravado. Reiniciando em 3 s...");
  mqtt_cloud::publishOfflineAndStop();  // reinicio planejado: avisa a nuvem (o Last Will nao dispara em DISCONNECT limpo)
  delay(3000);
  ESP.restart();
}

// -----------------------------------------------------------------------------
// TAREFA: fica dormindo e acorda quando (a) o console pede algo ou (b) chega a
// hora da verificacao automatica. Roda numa tarefa propria, com pilha grande
// (16 KB), porque o TLS e o HTTP consomem bastante pilha.
// -----------------------------------------------------------------------------
static void otaTask(void *) {
  uint32_t nextAuto = millis() + OTA_FIRST_CHECK_DELAY_MS;

  for (;;) {
    // Dorme ate 1 s ou ate alguem chamar xTaskNotifyGive (pedido do console).
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));

    OtaMode mode = pendingMode;
    pendingMode = OtaMode::NONE;

    // Verificacao automatica: so se o Wi-Fi esta conectado e o OTA configurado.
    bool timeForAuto = (int32_t)(millis() - nextAuto) >= 0;
    if (mode == OtaMode::NONE && timeForAuto && wifiState() == WifiState::CONNECTED) {
      nextAuto = millis() + settingsOtaGetIntervalSec() * 1000UL;
      if (settingsOtaGet("repo").length() > 0 && settingsOtaGet("token").length() > 0) {
        mode = OtaMode::UPDATE;
      }
    }

    if (mode != OtaMode::NONE) runOta(mode == OtaMode::UPDATE);
  }
}

void otaStart() {
  xTaskCreate(otaTask, "ota", 16384, nullptr, 1, &otaTaskHandle);
}

void otaRequest(bool install) {
  pendingMode = install ? OtaMode::UPDATE : OtaMode::CHECK;
  if (otaTaskHandle != nullptr) xTaskNotifyGive(otaTaskHandle);  // acorda a tarefa
}

void otaPrintStatus() {
  String repo = settingsOtaGet("repo");
  String token = settingsOtaGet("token");
  const esp_partition_t *running = esp_ota_get_running_partition();
  const esp_partition_t *next = esp_ota_get_next_update_partition(nullptr);

  Serial.printf("firmware em execucao : %s\n", FW_VERSION);
  Serial.printf("particao em execucao : %s\n", running ? running->label : "?");
  Serial.printf("proxima particao OTA : %s\n", next ? next->label : "?");
  Serial.printf("repositorio          : %s\n", repo.length() ? repo.c_str() : "(nao configurado)");
  // O token nunca e mostrado; so informamos se existe e o tamanho.
  if (token.length()) Serial.printf("token                : configurado (%u caracteres)\n", (unsigned)token.length());
  else Serial.println("token                : (nao configurado)");
  Serial.printf("intervalo de checagem: %u s\n", (unsigned)settingsOtaGetIntervalSec());
}
