// =============================================================================
// settings.cpp  -  Implementacao do armazenamento de configuracoes
// =============================================================================
#include "settings.h"
#include <Preferences.h>  // biblioteca do ESP32 que facilita o uso da NVS

// "Namespace" da NVS: uma pasta logica onde ficam as nossas chaves.
static const char *NVS_NAMESPACE = "wifi";      // redes Wi-Fi
static const char *NVS_NAMESPACE_OTA = "ota";       // configuracao do OTA
static const char *NVS_NAMESPACE_COLLECTOR = "collector"; // intervalo de coleta
static const char *NVS_NAMESPACE_CLOUD = "cloud";          // credenciais TagoIO/MQTT
static const char *NVS_NAMESPACE_SYNC = "sync";            // progresso do envio a nuvem

static Preferences prefs;             // objeto de acesso a NVS
static SemaphoreHandle_t mutex;       // trava para evitar acesso simultaneo
static volatile uint32_t version = 0; // contador de alteracoes

// Cada rede ocupa um "slot" e usa duas chaves na NVS:
//   s0 / p0 = SSID e senha do slot 0,  s1 / p1 = slot 1,  s2 / p2 = slot 2.
static String keySsid(int slot) { return "s" + String(slot); }
static String keyPass(int slot) { return "p" + String(slot); }

// Trava automatica (RAII): o construtor pega o mutex e o destrutor libera
// quando a funcao termina, mesmo que saia antes com "return".
// POR QUE: o console (loop principal) e o gerenciador de Wi-Fi (outra tarefa
// do FreeRTOS) podem acessar a NVS ao mesmo tempo. O mutex faz um esperar o outro.
struct SettingsLock {
  SettingsLock() { xSemaphoreTake(mutex, portMAX_DELAY); }
  ~SettingsLock() { xSemaphoreGive(mutex); }
};

// Le uma chave de texto da NVS (a NVS ja precisa estar aberta).
// Se a chave nao existe, devolve "" SEM gerar o log de erro "NOT_FOUND" que o
// getString() imprime. Um slot vazio e uma situacao normal, nao um erro.
static String readStr(const char *key) {
  return prefs.isKey(key) ? prefs.getString(key, "") : String();
}

void settingsInit() {
  mutex = xSemaphoreCreateMutex();
  // Abrir e fechar uma vez garante que o namespace exista na NVS.
  // (Abrir em modo somente-leitura um namespace inexistente gera erro.)
  prefs.begin(NVS_NAMESPACE, false);
  prefs.end();
  Serial.printf("[cfg] NVS pronta, %d rede(s) Wi-Fi salva(s)\n", settingsWifiCount());
}

bool settingsWifiGet(int slot, String &ssid, String &pass) {
  if (slot < 0 || slot >= WIFI_MAX_NETWORKS) return false;
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE, false);
  ssid = readStr(keySsid(slot).c_str());  // "" se nao existir
  pass = readStr(keyPass(slot).c_str());
  prefs.end();
  return ssid.length() > 0;  // slot vazio = SSID vazio
}

int settingsWifiAdd(const String &ssid, const String &pass) {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE, false);

  int target = -1;     // slot onde vamos gravar
  int freeSlot = -1;   // primeiro slot vazio encontrado
  for (int i = 0; i < WIFI_MAX_NETWORKS; i++) {
    String s = readStr(keySsid(i).c_str());
    if (s == ssid) { target = i; break; }              // ja existe: atualiza
    if (s.length() == 0 && freeSlot < 0) freeSlot = i; // lembra o 1o vazio
  }
  if (target < 0) target = freeSlot;  // rede nova: usa o slot vazio

  if (target >= 0) {
    prefs.putString(keySsid(target).c_str(), ssid);
    prefs.putString(keyPass(target).c_str(), pass);
    version = version + 1;  // avisa o gerenciador que a lista mudou
  }
  prefs.end();
  return target;  // -1 se todos os slots estavam ocupados
}

bool settingsWifiDelete(int slot) {
  if (slot < 0 || slot >= WIFI_MAX_NETWORKS) return false;
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE, false);
  prefs.putString(keySsid(slot).c_str(), "");  // "vazio" = slot livre
  prefs.putString(keyPass(slot).c_str(), "");
  prefs.end();
  version = version + 1;
  return true;
}

void settingsWifiClear() {
  for (int i = 0; i < WIFI_MAX_NETWORKS; i++) settingsWifiDelete(i);
}

int settingsWifiCount() {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE, false);
  int n = 0;
  for (int i = 0; i < WIFI_MAX_NETWORKS; i++) {
    if (readStr(keySsid(i).c_str()).length() > 0) n++;
  }
  prefs.end();
  return n;
}

uint32_t settingsVersion() { return version; }

// -----------------------------------------------------------------------------
// OTA: repositorio e token. Mesmo esquema do Wi-Fi (mutex + abrir/fechar a NVS),
// mas em outro namespace, para "wifi clear" nunca apagar o token e vice-versa.
// -----------------------------------------------------------------------------
String settingsOtaGet(const char *key) {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_OTA, false);
  String value = readStr(key);
  prefs.end();
  return value;
}

void settingsOtaSet(const char *key, const String &value) {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_OTA, false);
  prefs.putString(key, value);
  prefs.end();
}

void settingsOtaClear() {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_OTA, false);
  prefs.clear();  // apaga todas as chaves deste namespace
  prefs.end();
}

// -----------------------------------------------------------------------------
// Intervalo de coleta. Guardado como texto (mesmo esquema das demais
// configuracoes), convertido para numero na leitura.
// -----------------------------------------------------------------------------
static const uint32_t DEFAULT_INTERVAL_SEC = 30;

uint32_t settingsCollectorGetIntervalSec() {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_COLLECTOR, false);
  String value = readStr("interval");
  prefs.end();
  if (value.length() == 0) return DEFAULT_INTERVAL_SEC;
  uint32_t seconds = (uint32_t)value.toInt();
  return seconds > 0 ? seconds : DEFAULT_INTERVAL_SEC;
}

void settingsCollectorSetIntervalSec(uint32_t seconds) {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_COLLECTOR, false);
  prefs.putString("interval", String(seconds));
  prefs.end();
}

// -----------------------------------------------------------------------------
// Nuvem (TagoIO/TagoTiP): host, porta, usuario, senha e serial do dispositivo.
// Mesmo esquema do OTA, em namespace proprio.
// -----------------------------------------------------------------------------
String settingsCloudGet(const char *key) {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_CLOUD, false);
  String value = readStr(key);
  prefs.end();
  return value;
}

void settingsCloudSet(const char *key, const String &value) {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_CLOUD, false);
  prefs.putString(key, value);
  prefs.end();
}

void settingsCloudClear() {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_CLOUD, false);
  prefs.clear();
  prefs.end();
}

// -----------------------------------------------------------------------------
// Progresso do sincronizador. "date" e texto (AAAA-MM-DD); "line" e a
// contagem de linhas de DADOS (sem contar o cabecalho) ja confirmadas.
// -----------------------------------------------------------------------------
String settingsSyncGetDate() {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_SYNC, false);
  String value = readStr("date");
  prefs.end();
  return value;
}

void settingsSyncSetDate(const String &yyyy_mm_dd) {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_SYNC, false);
  prefs.putString("date", yyyy_mm_dd);
  prefs.end();
}

uint32_t settingsSyncGetLine() {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_SYNC, false);
  String value = readStr("line");
  prefs.end();
  return value.length() ? (uint32_t)value.toInt() : 0;
}

void settingsSyncSetLine(uint32_t line) {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_SYNC, false);
  prefs.putString("line", String(line));
  prefs.end();
}

// -----------------------------------------------------------------------------
// Intervalo de verificacao do OTA. Guardado no mesmo namespace "ota", como
// mais uma chave de texto convertida para numero na leitura.
// -----------------------------------------------------------------------------
static const uint32_t DEFAULT_OTA_INTERVAL_SEC = 3600;  // 1 hora

uint32_t settingsOtaGetIntervalSec() {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_OTA, false);
  String value = readStr("interval");
  prefs.end();
  if (value.length() == 0) return DEFAULT_OTA_INTERVAL_SEC;
  uint32_t seconds = (uint32_t)value.toInt();
  return seconds > 0 ? seconds : DEFAULT_OTA_INTERVAL_SEC;
}

void settingsOtaSetIntervalSec(uint32_t seconds) {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_OTA, false);
  prefs.putString("interval", String(seconds));
  prefs.end();
}

// -----------------------------------------------------------------------------
// Intervalo de busca dos parametros sintonizados (Fase 4). Guardado no
// mesmo namespace "cloud" (chave "twin_interval"), texto convertido para
// numero na leitura, mesmo esquema das demais configuracoes.
// -----------------------------------------------------------------------------
static const uint32_t DEFAULT_TWIN_INTERVAL_SEC = 300;  // 5 minutos

uint32_t settingsTwinGetIntervalSec() {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_CLOUD, false);
  String value = readStr("twin_interval");
  prefs.end();
  if (value.length() == 0) return DEFAULT_TWIN_INTERVAL_SEC;
  uint32_t seconds = (uint32_t)value.toInt();
  return seconds > 0 ? seconds : DEFAULT_TWIN_INTERVAL_SEC;
}

void settingsTwinSetIntervalSec(uint32_t seconds) {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_CLOUD, false);
  prefs.putString("twin_interval", String(seconds));
  prefs.end();
}

// -----------------------------------------------------------------------------
// v0.12.0: ponteiro de envio por numero de sequencia + tokens das acoes remotas.
// -----------------------------------------------------------------------------
uint32_t settingsSyncGetAcked() {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_SYNC, false);
  uint32_t v = prefs.isKey("acked") ? prefs.getUInt("acked", 0) : 0;
  prefs.end();
  return v;
}

void settingsSyncSetAcked(uint32_t seq) {
  SettingsLock lock;
  prefs.begin(NVS_NAMESPACE_SYNC, false);
  prefs.putUInt("acked", seq);
  prefs.end();
}

uint32_t settingsActionGet(const char *name) {
  SettingsLock lock;
  String key = String("a_") + name;
  prefs.begin(NVS_NAMESPACE_SYNC, false);
  uint32_t v = prefs.isKey(key.c_str()) ? prefs.getUInt(key.c_str(), 0) : 0;
  prefs.end();
  return v;
}

void settingsActionSet(const char *name, uint32_t token) {
  SettingsLock lock;
  String key = String("a_") + name;
  prefs.begin(NVS_NAMESPACE_SYNC, false);
  prefs.putUInt(key.c_str(), token);
  prefs.end();
}

