// =============================================================================
// settings.h  -  Configuracoes salvas na memoria interna da placa (NVS)
// =============================================================================
// O QUE FAZ
//   Guarda as redes Wi-Fi que a placa conhece. Os dados ficam na NVS
//   (Non-Volatile Storage), uma area da flash separada do programa:
//     - sobrevive a reinicios e a quedas de energia;
//     - NAO e apagada quando o firmware e atualizado por OTA.
//
// POR QUE NAO GRAVAR A SENHA NO CODIGO
//   O arquivo .bin do firmware vai para o GitHub. Se a senha estivesse no
//   codigo, ela iria junto. Assim, as senhas so existem dentro da placa.
// =============================================================================
#pragma once
#include <Arduino.h>

// Maximo de redes salvas: aumentado de 3 para 5 (celular, casa, local de
// coleta, e mais duas de reserva para trocas de rede sem precisar apagar).
constexpr int WIFI_MAX_NETWORKS = 5;

// Chamar uma vez no setup(). Cria o mutex e abre a NVS.
void settingsInit();

// Salva uma rede. Se o SSID ja existe, so atualiza a senha.
// Retorna o slot usado (0..2) ou -1 se nao ha espaco.
int settingsWifiAdd(const String &ssid, const String &pass);

// Apaga o slot indicado (0..2). Retorna false se o slot e invalido.
bool settingsWifiDelete(int slot);

// Apaga todas as redes.
void settingsWifiClear();

// Le o slot indicado. Retorna true se ele estiver ocupado.
bool settingsWifiGet(int slot, String &ssid, String &pass);

// Quantos slots estao ocupados.
int settingsWifiCount();

// Contador que aumenta a cada alteracao. O gerenciador de Wi-Fi compara esse
// numero para saber que a lista mudou e precisa ser recarregada.
uint32_t settingsVersion();

// -----------------------------------------------------------------------------
// Configuracao do OTA (atualizacao remota). Guardada em outro "namespace" da
// NVS ("ota"), separado do Wi-Fi. Chaves usadas: "repo" (dono/repositorio) e
// "token" (token do GitHub, somente leitura).
// -----------------------------------------------------------------------------
String settingsOtaGet(const char *key);                     // "" se nao existir
void   settingsOtaSet(const char *key, const String &value);
void   settingsOtaClear();                                  // apaga repo e token

// -----------------------------------------------------------------------------
// Configuracao do ciclo de coleta: intervalo entre leituras do inversor, em
// segundos. Guardado em outro namespace da NVS ("collector"), separado do
// Wi-Fi e do OTA.
// -----------------------------------------------------------------------------
uint32_t settingsCollectorGetIntervalSec();          // padrao: 30 s
void     settingsCollectorSetIntervalSec(uint32_t seconds);

// -----------------------------------------------------------------------------
// Configuracao da nuvem (TagoIO/TagoTiP via MQTT). Guardada em outro
// namespace da NVS ("cloud"), separado de tudo o mais. As credenciais nunca
// sao impressas nos logs.
// -----------------------------------------------------------------------------
String settingsCloudGet(const char *key);                   // "" se nao existir
void   settingsCloudSet(const char *key, const String &value);
void   settingsCloudClear();

// -----------------------------------------------------------------------------
// Progresso do sincronizador SD -> nuvem: qual dia esta sendo enviado agora e
// quantas linhas desse dia ja foram confirmadas. Sobrevive a reinicios, para
// o envio retomar de onde parou em vez de reenviar tudo ou perder o lugar.
// -----------------------------------------------------------------------------
String   settingsSyncGetDate();          // "" se nunca foi definido
void     settingsSyncSetDate(const String &yyyy_mm_dd);
uint32_t settingsSyncGetLine();          // 0 se nunca foi definido
void     settingsSyncSetLine(uint32_t line);

// v0.12.0: progresso do envio por NUMERO DE SEQUENCIA do log (flashlog.h):
// o ultimo registro confirmado pela nuvem (0 = nenhum).
uint32_t settingsSyncGetAcked();
void     settingsSyncSetAcked(uint32_t seq);

// Ultimo "token" de cada acao remota ja executada (remote_actions.h). 0 = nunca.
uint32_t settingsActionGet(const char *name);
void     settingsActionSet(const char *name, uint32_t token);

// -----------------------------------------------------------------------------
// Intervalo de busca dos parametros sintonizados da nuvem (Fase 4), em
// segundos. Mesmo padrao do intervalo de OTA/coleta: configuravel pelo
// console, sem precisar recompilar.
// -----------------------------------------------------------------------------
uint32_t settingsTwinGetIntervalSec();   // padrao: 300 (5 minutos)
void     settingsTwinSetIntervalSec(uint32_t seconds);

// -----------------------------------------------------------------------------
// Intervalo entre verificacoes automaticas de OTA, em segundos. Ajustavel
// pelo console sem precisar recompilar -- util para deixar mais frequente
// durante a validacao e mais espacado depois, em producao.
// -----------------------------------------------------------------------------
uint32_t settingsOtaGetIntervalSec();          // padrao: 3600 (1 hora)
void     settingsOtaSetIntervalSec(uint32_t seconds);
