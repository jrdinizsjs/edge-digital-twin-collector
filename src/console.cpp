// =============================================================================
// console.cpp  -  Implementacao do console serial
// =============================================================================
#include "console.h"
#include <Arduino.h>
#include <math.h>
#include <ctype.h>
#include "settings.h"
#include "wifi_manager.h"
#include "ota_updater.h"
#include "rtc.h"
#include "eventlog.h"
#include "flashlog.h"
#include "timeutil.h"
#include "modbus.h"
#include "inverter.h"
#include "collector.h"
#include "cloud_communication.h"
#include "cloud_pull.h"
#include "mqtt_cloud.h"
#include "remote_actions.h"

// Acumula os caracteres digitados ate o usuario apertar Enter.
static String lineBuf;

// -----------------------------------------------------------------------------
// Divide uma linha em palavras separadas por espaco. O que estiver entre aspas
// duplas conta como UMA palavra (permite SSID ou senha com espacos) e o par
// "" representa uma palavra vazia (rede aberta, sem senha).
//   wifi add "Minha Casa" "senha 123"  ->  [wifi] [add] [Minha Casa] [senha 123]
// Retorna quantas palavras encontrou (no maximo maxTokens).
// -----------------------------------------------------------------------------
static int tokenize(const String &line, String out[], int maxTokens) {
  int n = 0;
  bool inQuotes = false;  // estamos dentro de aspas?
  bool hasToken = false;  // ja comecamos uma palavra? (permite "" vazio)
  String cur;
  for (unsigned i = 0; i < line.length(); i++) {
    char c = line[i];
    if (c == '"') {                       // abre/fecha aspas
      inQuotes = !inQuotes;
      hasToken = true;
    } else if (c == ' ' && !inQuotes) {   // espaco fora de aspas: fim da palavra
      if (hasToken) {
        if (n < maxTokens) out[n++] = cur;
        cur = "";
        hasToken = false;
      }
    } else {                              // caractere comum
      cur += c;
      hasToken = true;
    }
  }
  if (hasToken && n < maxTokens) out[n++] = cur;  // ultima palavra
  return n;
}

static void printHelp() {
  Serial.println("Comandos:");
  Serial.println("  help                          esta lista");
  Serial.println("  status                        estado do Wi-Fi e da memoria");
  Serial.println("  wifi list                     redes salvas (sem mostrar senhas)");
  Serial.printf("  wifi add \"SSID\" \"senha\"       salva/atualiza uma rede (max %d)\n", WIFI_MAX_NETWORKS);
  Serial.println("                                rede aberta: wifi add \"SSID\" \"\"");
  Serial.printf("  wifi del <1-%d>                apaga a rede do slot\n", WIFI_MAX_NETWORKS);
  Serial.println("  wifi clear                    apaga todas as redes");
  Serial.println("  ota repo <dono/repositorio>   repositorio GitHub com o firmware");
  Serial.println("  ota token <token>             token do GitHub (somente leitura)");
  Serial.println("  ota status                    mostra a configuracao do OTA");
  Serial.println("  ota interval <segundos>       intervalo entre verificacoes automaticas (min 30 s)");
  Serial.println("  ota check                     consulta se ha versao nova (nao instala)");
  Serial.println("  ota update                    consulta e instala se houver versao maior");
  Serial.println("  ota clear                     apaga repositorio e token");
  Serial.println("  rtc get                       mostra a data/hora do RTC");
  Serial.println("  rtc set AAAA-MM-DD HH:MM:SS   ajusta a data/hora do RTC");
  Serial.println("  rtc sync                      ajusta o RTC agora pela internet (NTP)");
  Serial.println("  log status                    mostra o uso do log em flash (substitui o cartao SD)");
  Serial.println("  log tail [N]                  mostra os ultimos N registros (padrao 10)");
  Serial.println("  log erase confirm             apaga TODO o log (irreversivel)");
  Serial.println("  events status                 mostra o uso do registro permanente de eventos");
  Serial.println("  events tail [crit|gen] [N]    mostra os ultimos N eventos (padrao: criticos, 20)");
  Serial.println("  events erase confirm          apaga TODOS os eventos (irreversivel)");
  Serial.println("  inversor read [endereco]      le o inversor agora e mostra os valores (endereco padrao 1)");
  Serial.println("  collect status                 mostra estatisticas do ciclo de coleta");
  Serial.println("  collect interval <segundos>   define o intervalo entre leituras (min 5 s)");
  Serial.println("  collect now                   forca uma leitura/gravacao imediata");
  Serial.println("  mqtt status                    broker proprio: conexao, erros, rho, latencia, reserva");
  Serial.println("  mqtt host <dominio>            dominio do broker proprio (padrao no firmware)");
  Serial.println("  mqtt user <usuario>            usuario do broker proprio (NVS; vale mais que o firmware)");
  Serial.println("  mqtt pass <senha>              senha do broker proprio (NVS; nunca e exibida)");
  Serial.println("  mqtt clear                     apaga host/usuario/senha da NVS (volta ao que esta no firmware)");
  Serial.println("  cloud host <endereco>          [RESERVA TagoIO] endereco do broker (ex.: mqtt.tip.us-e1.tago.io)");
  Serial.println("  cloud user <usuario>           [RESERVA TagoIO] usuario MQTT (8 primeiros chars do Token Hash)");
  Serial.println("  cloud pass <senha>             [RESERVA TagoIO] senha MQTT (8 ultimos chars do Token Hash)");
  Serial.println("  cloud serial <serial>          serial do dispositivo na TagoIO");
  Serial.println("  cloud status                   mostra conexao com o broker proprio e progresso do envio");
  Serial.println("  cloud sync reset               reenvia todo o log desde o registro mais antigo (cuidado)");
  Serial.println("  cloud rest_token <token>       token do dispositivo (Device-Token) para o Fase 4 ler a nuvem de volta");
  Serial.println("  twin status                    mostra o ultimo rho(t) sintonizado recebido da nuvem");
  Serial.println("  twin pull                      busca agora (nao espera o intervalo)");
  Serial.println("  twin interval <segundos>       intervalo entre buscas (min 60 s)");
  Serial.println("  reboot                        reinicia a placa");
}

static void handleWifi(String t[], int n) {
  if (n < 2) { Serial.println("uso: wifi list | add | del | clear"); return; }
  String sub = t[1];
  sub.toLowerCase();

  if (sub == "list") {
    for (int i = 0; i < WIFI_MAX_NETWORKS; i++) {
      String ssid, pass;
      if (settingsWifiGet(i, ssid, pass)) {
        // A senha NUNCA e impressa: so informamos se existe.
        Serial.printf("  %d: '%s' (%s)\n", i + 1, ssid.c_str(),
                      pass.length() ? "com senha" : "aberta");
      } else {
        Serial.printf("  %d: (vazio)\n", i + 1);
      }
    }

  } else if (sub == "add") {
    // Exige os 4 campos: wifi add SSID SENHA (senha pode ser "" se aberta).
    // Assim um esquecimento nao vira uma rede aberta sem querer.
    if (n < 4) { Serial.println("uso: wifi add \"SSID\" \"senha\""); return; }
    const String &ssid = t[2];
    const String &pass = t[3];
    // Limite de 31 (e nao 32): o WiFiMulti do framework recusa SSID maior que 31.
    if (ssid.length() < 1 || ssid.length() > 31) {
      Serial.println("erro: SSID deve ter de 1 a 31 caracteres"); return;
    }
    if (pass.length() != 0 && (pass.length() < 8 || pass.length() > 63)) {
      Serial.println("erro: senha deve ter de 8 a 63 caracteres (ou vazia)"); return;
    }
    int slot = settingsWifiAdd(ssid, pass);
    if (slot < 0) Serial.println("erro: as 3 posicoes estao ocupadas (use wifi del)");
    else Serial.printf("ok: rede '%s' salva no slot %d\n", ssid.c_str(), slot + 1);

  } else if (sub == "del") {
    if (n < 3) { Serial.printf("uso: wifi del <1-%d>\n", WIFI_MAX_NETWORKS); return; }
    int slot = t[2].toInt() - 1;  // usuario ve 1..3, o codigo usa 0..2
    if (settingsWifiDelete(slot)) Serial.printf("ok: slot %d apagado\n", slot + 1);
    else Serial.printf("erro: slot invalido (use 1 a %d)\n", WIFI_MAX_NETWORKS);

  } else if (sub == "clear") {
    settingsWifiClear();
    Serial.println("ok: todas as redes foram apagadas");

  } else {
    Serial.println("subcomando desconhecido (use: list, add, del, clear)");
  }
}


// Verifica se o texto tem o formato "dono/repositorio" (letras, numeros, . _ -).
static bool isValidRepo(const String &repo) {
  int slash = repo.indexOf('/');
  if (slash < 1 || slash == (int)repo.length() - 1) return false;  // precisa de dois lados
  if (repo.indexOf('/', slash + 1) >= 0) return false;             // so uma barra
  for (unsigned i = 0; i < repo.length(); i++) {
    char c = repo[i];
    bool ok = isalnum((unsigned char)c) || c == '/' || c == '.' || c == '_' || c == '-';
    if (!ok) return false;
  }
  return true;
}

static void handleOta(String t[], int n) {
  if (n < 2) { Serial.println("uso: ota repo | token | status | check | update | clear"); return; }
  String sub = t[1];
  sub.toLowerCase();

  if (sub == "repo") {
    if (n < 3 || !isValidRepo(t[2])) {
      Serial.println("uso: ota repo dono/repositorio   (ex.: ota repo usuario/repositorio)");
      return;
    }
    settingsOtaSet("repo", t[2]);
    Serial.printf("ok: repositorio '%s' salvo\n", t[2].c_str());

  } else if (sub == "token") {
    // O token NAO e repetido na tela nem gravado em log.
    if (n < 3 || t[2].length() < 20) {
      Serial.println("uso: ota token <token>   (o token tem dezenas de caracteres)");
      return;
    }
    settingsOtaSet("token", t[2]);
    Serial.printf("ok: token salvo (%u caracteres)\n", (unsigned)t[2].length());

  } else if (sub == "status") {
    otaPrintStatus();

  } else if (sub == "interval") {
    if (n < 3) { Serial.println("uso: ota interval <segundos>"); return; }
    int seconds = t[2].toInt();
    // Minimo de 30 s: abaixo disso arriscamos exceder o limite de
    // requisicoes da API do GitHub e nao da folga para o download terminar
    // antes da proxima verificacao ser disparada.
    if (seconds < 30) { Serial.println("erro: intervalo minimo e 30 segundos"); return; }
    settingsOtaSetIntervalSec((uint32_t)seconds);
    Serial.printf("ok: intervalo de verificacao definido para %d s\\n", seconds);

  } else if (sub == "check") {
    Serial.println("consulta solicitada; acompanhe as linhas [ota]");
    otaRequest(false);

  } else if (sub == "update") {
    Serial.println("atualizacao solicitada; acompanhe as linhas [ota]");
    otaRequest(true);

  } else if (sub == "clear") {
    settingsOtaClear();
    Serial.println("ok: repositorio e token apagados");

  } else {
    Serial.println("subcomando desconhecido (use: repo, token, status, check, update, clear)");
  }
}


static void handleRtc(String t[], int n) {
  if (n < 2) { Serial.println("uso: rtc get | set"); return; }
  String sub = t[1]; sub.toLowerCase();

  if (sub == "get") {
    RtcDateTime dt;
    if (!rtcRead(dt)) { Serial.println("erro: RTC ausente ou sem hora valida"); return; }
    Serial.println(rtcFormat(dt));

  } else if (sub == "set") {
    // Formato esperado: rtc set AAAA-MM-DD HH:MM:SS  (dois tokens, sem aspas)
    if (n < 4) { Serial.println("uso: rtc set AAAA-MM-DD HH:MM:SS"); return; }
    RtcDateTime dt;
    int y, mo, d, h, mi, s2;
    if (sscanf(t[2].c_str(), "%d-%d-%d", &y, &mo, &d) != 3 ||
        sscanf(t[3].c_str(), "%d:%d:%d", &h, &mi, &s2) != 3) {
      Serial.println("erro: formato invalido (use AAAA-MM-DD HH:MM:SS)");
      return;
    }
    dt.year = y; dt.month = mo; dt.day = d; dt.hour = h; dt.minute = mi; dt.second = s2;
    if (rtcSet(dt)) Serial.printf("ok: RTC ajustado para %s\n", rtcFormat(dt).c_str());
    else Serial.println("erro: falha ao gravar no RTC");

  } else if (sub == "sync") {
    Serial.println("sincronizando com a internet (pode levar ate 15 s)...");
    if (rtcSyncFromNtp()) Serial.println("ok: RTC sincronizado");
    else Serial.println("erro: nao foi possivel sincronizar (sem Wi-Fi ou NTP nao respondeu)");

  } else {
    Serial.println("subcomando desconhecido (use: get, set, sync)");
  }
}

static void handleEvents(String t[], int n) {
  if (n < 2) { Serial.println("uso: events status | tail | erase"); return; }
  String sub = t[1]; sub.toLowerCase();

  if (sub == "status") {
    EventStats es = eventlogGetStats();
    if (!es.enabled) { Serial.println("eventos DESATIVADOS (particao de dados nao encontrada)"); return; }
    Serial.printf("criticos            : %u guardados (registros %u a %u) de %u\n",
                  (unsigned)(es.critNewest ? es.critNewest - es.critOldest + 1 : 0),
                  (unsigned)es.critOldest, (unsigned)es.critNewest, (unsigned)es.critCapacity);
    Serial.printf("gerais              : %u guardados (registros %u a %u) de %u\n",
                  (unsigned)(es.genNewest ? es.genNewest - es.genOldest + 1 : 0),
                  (unsigned)es.genOldest, (unsigned)es.genNewest, (unsigned)es.genCapacity);
    Serial.printf("descartados (fila cheia): %u | setores apagados desde o boot: %u\n",
                  (unsigned)es.dropped, (unsigned)es.erasedSectors);

  } else if (sub == "tail") {
    bool critical = true;
    int lines = 20;
    for (int i = 2; i < n; i++) {
      String a = t[i]; a.toLowerCase();
      if (a == "gen") critical = false;
      else if (a == "crit") critical = true;
      else if (a.toInt() > 0) lines = a.toInt();
    }
    if (lines > 100) lines = 100;
    EventStats es = eventlogGetStats();
    uint32_t newest = critical ? es.critNewest : es.genNewest;
    uint32_t oldest = critical ? es.critOldest : es.genOldest;
    if (newest == 0) { Serial.println("(nenhum evento)"); return; }
    uint32_t from = (newest - oldest + 1 > (uint32_t)lines) ? newest - lines + 1 : oldest;
    Serial.printf("eventos %s (mais antigo primeiro):\n", critical ? "CRITICOS" : "GERAIS");
    for (uint32_t sq = from; sq <= newest; sq++) {
      EventRecord e;
      if (eventlogRead(critical, sq, e)) Serial.println(eventToString(e).c_str());
      else Serial.printf("#%u (ilegivel)\n", (unsigned)sq);
    }

  } else if (sub == "erase") {
    if (n < 3 || t[2] != "confirm") { Serial.println("uso: events erase confirm"); return; }
    Serial.println(eventlogEraseAll() ? "ok: eventos apagados" : "FALHOU ao apagar");

  } else {
    Serial.println("subcomando desconhecido (use: status, tail, erase)");
  }
}

static void handleLog(String t[], int n) {
  if (n < 2) { Serial.println("uso: log status | tail | erase"); return; }
  String sub = t[1]; sub.toLowerCase();

  if (sub == "status") {
    LogStats st = logGetStats();
    if (st.persistent) {
      Serial.printf("modo                : flash interna (%u KB, %u setores)\n",
                    (unsigned)(st.partitionSize / 1024), (unsigned)st.sectors);
    } else {
      Serial.println("modo                : RAM (particao nao encontrada; NAO persiste)");
    }
    Serial.printf("capacidade          : %u registros\n", (unsigned)st.capacity);
    if (st.newestSeq == 0) {
      Serial.println("armazenados         : (vazio)");
    } else {
      Serial.printf("armazenados         : %u (registros %u a %u)\n",
                    (unsigned)(st.newestSeq - st.oldestSeq + 1), (unsigned)st.oldestSeq, (unsigned)st.newestSeq);
      Serial.printf("do mais antigo      : %s\n", timeFormatLocal(st.oldestEpoch).c_str());
      Serial.printf("ao mais novo        : %s\n", timeFormatLocal(st.newestEpoch).c_str());
    }
    CloudSyncStats cs = cloudSyncGetStats();
    Serial.printf("nao enviados        : %u\n", (unsigned)cs.pending);
    Serial.printf("gravados desde boot : %u | setores apagados: %u | ilegiveis no boot: %u\n",
                  (unsigned)st.appended, (unsigned)st.erasedSectors, (unsigned)st.torn);

  } else if (sub == "tail") {
    int lines = (n >= 3) ? t[2].toInt() : 10;
    if (lines <= 0) lines = 10;
    if (lines > 50) lines = 50;
    uint32_t newest = logNewestSeq(), oldest = logOldestSeq();
    if (newest == 0) { Serial.println("log vazio"); return; }
    uint32_t from = (newest - oldest + 1 > (uint32_t)lines) ? newest - lines + 1 : oldest;
    Serial.println("seq,hora(Brasilia),status,ppv,vpv1,... (ordem de INVERTER_FIELDS)");
    for (uint32_t sq = from; sq <= newest; sq++) {
      LogRecord r;
      if (logRead(sq, r) == LogReadResult::OK) Serial.println(logRecordToCsv(r).c_str());
      else Serial.printf("%u,(ilegivel)\n", (unsigned)sq);
    }

  } else if (sub == "erase") {
    if (n < 3 || t[2] != "confirm") { Serial.println("uso: log erase confirm   (apaga TODO o log)"); return; }
    bool ok = logEraseAll();
    settingsSyncSetAcked(0);
    eventLog(EVT_LOG_ERASED, 0, ok ? 1 : 0);
    Serial.println(ok ? "ok: log apagado (reinicie a placa para zerar o ponteiro de envio)" : "FALHOU ao apagar");

  } else {
    Serial.println("subcomando desconhecido (use: status, tail, erase)");
  }
}

static void handleInversor(String t[], int n) {
  if (n < 2) { Serial.println("uso: inversor read [endereco]"); return; }
  String sub = t[1]; sub.toLowerCase();

  if (sub == "read") {
    uint8_t slaveId = (n >= 3) ? (uint8_t)t[2].toInt() : 1;
    Serial.printf("[inversor] consultando endereco %u...\n", (unsigned)slaveId);

    InverterReading r = inverterRead(slaveId);
    if (!r.valid) {
      Serial.printf("[inversor] falha: %s\n", modbusResultName(r.status));
      if (r.status == ModbusResult::TIMEOUT) {
        Serial.println("[inversor] sem resposta -- normal a noite (inversor desligado) ou fiacao A/B invertida");
      }
      return;
    }

    Serial.printf("[inversor] status=%u  Ppv=%.1fW  Pac=%.1fW  Fac=%.2fHz\n",
                  (unsigned)r.inverterStatus, r.ppv, r.pac, r.fac);
    Serial.printf("[inversor] Vpv1=%.1fV Ipv1=%.1fA Ppv1=%.1fW | Vpv2=%.1fV Ipv2=%.1fA Ppv2=%.1fW\n",
                  r.vpv1, r.ipv1, r.ppv1, r.vpv2, r.ipv2, r.ppv2);
    Serial.printf("[inversor] Vac1=%.1fV Iac1=%.1fA Pac1=%.1fVA | Qac=%.1fVAr Psys=%.1fW\n",
                  r.vac1, r.iac1, r.pac1, r.qac, r.psys);
    Serial.printf("[inversor] Temp1=%.1fC Temp2=%.1fC Temp3=%.1fC\n",
                  r.temperature, r.temp2, r.temp3);
    Serial.printf("[inversor] ISO=%.0fkOhm DCI_R=%.1fmA GFCI=%.0fmA | IPF=%.2f RealOpPct=%.0f%%\n",
                  r.iso, r.dciR, r.gfci, r.ipf, r.realOpPercent);
    if (r.faultMaincode != 0 || r.warnMaincode != 0) {
      Serial.printf("[inversor] ATENCAO: Fault=%u Warn=%u\n",
                    (unsigned)r.faultMaincode, (unsigned)r.warnMaincode);
    }
    Serial.printf("[inversor] Energia hoje=%.1f kWh | total=%.1f kWh | PV total=%.1f kWh\n",
                  r.energyToday, r.energyTotal, r.epvTotal);
    Serial.printf("[inversor] Rede: consumida hoje=%.1f total=%.1f | injetada hoje=%.1f total=%.1f (kWh)\n",
                  r.etouserToday, r.etouserTotal, r.etogridToday, r.etogridTotal);
    Serial.printf("[inversor] Tempo total de funcionamento: %.1f h\n", r.timeTotal);

  } else {
    Serial.println("subcomando desconhecido (use: read)");
  }
}


static void handleCollect(String t[], int n) {
  if (n < 2) { Serial.println("uso: collect status | interval | now"); return; }
  String sub = t[1]; sub.toLowerCase();

  if (sub == "status") {
    CollectorStats st = collectorGetStats();
    Serial.printf("intervalo atual     : %u s%s\n", (unsigned)collectorIntervalSec(),
                  COLLECT_INTERVAL_OVERRIDE_S > 0 ? " (fixo no firmware)" : "");
    Serial.printf("tentativas          : %u\n", (unsigned)st.totalAttempts);
    Serial.printf("sucesso             : %u\n", (unsigned)st.totalSuccess);
    Serial.printf("falhas              : %u\n", (unsigned)st.totalFailures);
    Serial.printf("simulados (debug)   : %u\n", (unsigned)st.totalSimulated);
    Serial.printf("ultima leitura      : %s\n",
                  st.lastTimestamp.length() ? st.lastTimestamp.c_str() : "(nenhuma ainda)");
    Serial.printf("resultado           : %s\n", st.lastSuccess ? "sucesso" : "falha");
    if (!st.lastSuccess && st.lastError.length()) {
      Serial.printf("motivo da falha     : %s\n", st.lastError.c_str());
    }

  } else if (sub == "interval") {
    if (n < 3) { Serial.println("uso: collect interval <segundos>"); return; }
    int seconds = t[2].toInt();
    // Minimo de 5 s: abaixo disso o Modbus (que ja tem 1 s de intervalo
    // minimo interno) e a gravacao no log nao teriam folga confortavel.
    if (seconds < 5) { Serial.println("erro: intervalo minimo e 5 segundos"); return; }
    settingsCollectorSetIntervalSec((uint32_t)seconds);
    Serial.printf("ok: intervalo definido para %d s (vale a partir do proximo ciclo)\n", seconds);

  } else if (sub == "now") {
    Serial.println("leitura solicitada; acompanhe as linhas [collect]");
    collectorRequestNow();

  } else {
    Serial.println("subcomando desconhecido (use: status, interval, now)");
  }
}


static void handleCloud(String t[], int n) {
  if (n < 2) { Serial.println("uso: cloud host | user | pass | serial | status | sync"); return; }
  String sub = t[1]; sub.toLowerCase();

  if (sub == "host") {
    if (n < 3) { Serial.println("uso: cloud host <endereco>"); return; }
    settingsCloudSet("host", t[2]);
    Serial.printf("ok: host '%s' salvo\n", t[2].c_str());

  } else if (sub == "user") {
    if (n < 3) { Serial.println("uso: cloud user <usuario>"); return; }
    settingsCloudSet("user", t[2]);
    Serial.printf("ok: usuario salvo (%u caracteres)\n", (unsigned)t[2].length());

  } else if (sub == "pass") {
    if (n < 3) { Serial.println("uso: cloud pass <senha>"); return; }
    settingsCloudSet("pass", t[2]);
    Serial.printf("ok: senha salva (%u caracteres)\n", (unsigned)t[2].length());

  } else if (sub == "serial") {
    if (n < 3) { Serial.println("uso: cloud serial <serial>"); return; }
    settingsCloudSet("serial", t[2]);
    Serial.printf("ok: serial '%s' salvo\n", t[2].c_str());

  } else if (sub == "rest_token") {
    // Diferente do usuario/senha do MQTT: este e o Device-Token "puro" (o
    // mesmo token que aparece em Devices -> General -> Token & Serial
    // Number -> linha Default), usado pela Fase 4 para ler de volta, via
    // HTTPS, o rho(t) que a nuvem ja calculou.
    if (n < 3 || t[2].length() < 10) { Serial.println("uso: cloud rest_token <token>"); return; }
    settingsCloudSet("rest_device_token", t[2]);
    Serial.printf("ok: token REST salvo (%u caracteres)\n", (unsigned)t[2].length());

  } else if (sub == "status") {
    CloudState state = cloudCommunicationState();
    const char *stateStr = "?";
    switch (state) {
      case CloudState::NOT_CONFIGURED: stateStr = "broker proprio nao configurado"; break;
      case CloudState::DISCONNECTED:   stateStr = "sem Wi-Fi"; break;
      case CloudState::CONNECTING:     stateStr = "conectando ao broker proprio"; break;
      case CloudState::CONNECTED:      stateStr = "conectado ao broker proprio"; break;
    }
    CloudSyncStats st = cloudSyncGetStats();
    Serial.printf("estado              : %s\n", stateStr);
    Serial.printf("ultimo seq confirmado: %u\n", (unsigned)st.ackedSeq);
    Serial.printf("pendentes           : %u\n", (unsigned)st.pending);
    Serial.printf("total enviado       : %u\n", (unsigned)st.totalSent);
    Serial.printf("total sem confirmar : %u (serao repetidas)\n", (unsigned)st.totalFailed);
    Serial.printf("perdidos (sobrescritos antes do envio): %u\n", (unsigned)st.lost);
    Serial.printf("reserva TagoIO      : %s (ligada %u vez(es) desde o boot)\n",
                  st.fallbackActive ? "LIGADA" : "desligada", (unsigned)st.fallbackCount);
    if (st.lastError.length()) Serial.printf("ultimo erro         : %s\n", st.lastError.c_str());

  } else if (sub == "sync") {
    if (n < 3 || t[2] != "reset") { Serial.println("uso: cloud sync reset"); return; }
    settingsSyncSetAcked(0);
    Serial.println("ok: progresso apagado; reinicie a placa para reenviar todo o log");

  } else {
    Serial.println("subcomando desconhecido (use: host, user, pass, serial, rest_token, status, sync)");
  }
}

static void handleMqtt(String t[], int n) {
  if (n < 2) { Serial.println("uso: mqtt status | host | user | pass | clear"); return; }
  String sub = t[1]; sub.toLowerCase();

  if (sub == "host") {
    if (n < 3) { Serial.println("uso: mqtt host <dominio>"); return; }
    settingsCloudSet("mqtt_host", t[2]);
    Serial.printf("ok: host do broker proprio = %s (vale na proxima tentativa de conexao)\n", t[2].c_str());
  } else if (sub == "user") {
    if (n < 3) { Serial.println("uso: mqtt user <usuario>"); return; }
    settingsCloudSet("mqtt_user", t[2]);
    Serial.println("ok: usuario salvo");
  } else if (sub == "pass") {
    if (n < 3) { Serial.println("uso: mqtt pass <senha>"); return; }
    settingsCloudSet("mqtt_pass", t[2]);
    Serial.printf("ok: senha salva (%u caracteres; nunca e exibida)\n", (unsigned)t[2].length());
  } else if (sub == "clear") {
    settingsCloudSet("mqtt_host", "");
    settingsCloudSet("mqtt_user", "");
    settingsCloudSet("mqtt_pass", "");
    Serial.println("ok: host/usuario/senha da NVS apagados (vale o que esta no firmware)");
  } else if (sub == "status") {
    CloudSyncStats st = cloudSyncGetStats();
    Serial.printf("configurado         : %s\n", mqtt_cloud::configured() ? "sim" : "NAO (falta usuario/senha)");
    Serial.printf("conectado           : %s\n", mqtt_cloud::isConnected() ? "sim" : "nao");
    Serial.printf("conexoes desde boot : %u (falhas seguidas: %u)\n",
                  (unsigned)mqtt_cloud::connectCount(), (unsigned)mqtt_cloud::failStreak());
    if (!mqtt_cloud::isConnected())
      Serial.printf("sem conexao ha      : %u s\n", (unsigned)mqtt_cloud::downSeconds());
    Serial.printf("ultimo erro MQTT    : %d (%s)\n", mqtt_cloud::lastError(), mqtt_cloud::errName(mqtt_cloud::lastError()));
    Serial.printf("ultimo erro TLS     : %d (-9984 = certificado nao confere; 0 = nenhum)\n", mqtt_cloud::lastTlsError());
    Serial.printf("ultimo publish      : %u ms (~1 RTT ate o broker)\n", (unsigned)mqtt_cloud::lastPublishMs());
    Serial.printf("pendentes de envio  : %u | enviados: %u\n", (unsigned)st.pending, (unsigned)st.totalSent);
    Serial.printf("reserva TagoIO      : %s\n", st.fallbackActive ? "LIGADA" : "desligada");
    Serial.printf("latencia (amostras) : %u ok, %u sem eco\n", (unsigned)st.echoOk, (unsigned)st.echoTimeout);
    if (mqtt_cloud::rhoValid()) {
      Serial.printf("rho(t) da nuvem     : %.4f (t=%u, recebido ha %u s)\n", mqtt_cloud::rho(),
                    (unsigned)mqtt_cloud::rhoEpoch(), (unsigned)mqtt_cloud::rhoAgeS());
    } else {
      Serial.println("rho(t) da nuvem     : (nenhum recebido)");
    }
  } else {
    Serial.println("subcomando desconhecido (use: status, host, user, pass, clear)");
  }
}

static void handleTwin(String t[], int n) {
  if (n < 2) { Serial.println("uso: twin status | pull | interval"); return; }
  String sub = t[1]; sub.toLowerCase();

  if (sub == "status") {
    float rho = cloudPullGetRho();
    uint32_t secs = cloudPullSecondsSinceUpdate();
    if (isnan(rho)) {
      Serial.println("ainda sem nenhuma atualizacao recebida da nuvem");
    } else {
      Serial.printf("rho(t) sintonizado : %.4f\n", rho);
      if (secs == UINT32_MAX) Serial.println("ultima atualizacao  : (nunca)");
      else Serial.printf("ultima atualizacao  : ha %u s\n", (unsigned)secs);
    }
    Serial.printf("intervalo de busca  : %u s\n", (unsigned)settingsTwinGetIntervalSec());

  } else if (sub == "pull") {
    Serial.println("busca solicitada; acompanhe as linhas [twin]");
    cloudPullRequestNow();

  } else if (sub == "interval") {
    if (n < 3) { Serial.println("uso: twin interval <segundos>"); return; }
    int seconds = t[2].toInt();
    if (seconds < 60) { Serial.println("erro: intervalo minimo e 60 segundos"); return; }
    settingsTwinSetIntervalSec((uint32_t)seconds);
    Serial.printf("ok: intervalo definido para %d s\n", seconds);

  } else {
    Serial.println("subcomando desconhecido (use: status, pull, interval)");
  }
}

// Interpreta uma linha completa digitada pelo usuario.
static void handleLine(const String &line) {
  String t[6];
  int n = tokenize(line, t, 6);
  if (n == 0) return;

  String cmd = t[0];
  cmd.toLowerCase();

  if (cmd == "help") {
    printHelp();
  } else if (cmd == "status") {
    Serial.printf("wifi: %s\n", wifiStatusLine().c_str());
    Serial.printf("uptime: %lu s | heap livre: %u bytes\n",
                  (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap());
  } else if (cmd == "wifi") {
    handleWifi(t, n);
  } else if (cmd == "ota") {
    handleOta(t, n);
  } else if (cmd == "rtc") {
    handleRtc(t, n);
  } else if (cmd == "log") {
    handleLog(t, n);
  } else if (cmd == "events") {
    handleEvents(t, n);
  } else if (cmd == "inversor") {
    handleInversor(t, n);
  } else if (cmd == "collect") {
    handleCollect(t, n);
  } else if (cmd == "cloud") {
    handleCloud(t, n);
  } else if (cmd == "mqtt") {
    handleMqtt(t, n);
  } else if (cmd == "twin") {
    handleTwin(t, n);
  } else if (cmd == "reboot") {
    Serial.println("reiniciando...");
    mqtt_cloud::publishOfflineAndStop();  // reinicio planejado: avisa a nuvem (o Last Will nao dispara em DISCONNECT limpo)
    delay(200);  // tempo para a mensagem sair pela serial
    ESP.restart();
  } else {
    Serial.printf("comando desconhecido: '%s' (digite help)\n", cmd.c_str());
  }
}

void consolePoll() {
  // Le tudo que ja chegou pela serial, sem esperar por mais.
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r' || c == '\n') {           // Enter (o monitor envia CR+LF)
      if (lineBuf.length() > 0) {
        handleLine(lineBuf);
        lineBuf = "";
      }
    } else if (c == 8 || c == 127) {        // Backspace
      if (lineBuf.length() > 0) lineBuf.remove(lineBuf.length() - 1);
    } else if (lineBuf.length() < 160) {    // limite evita estouro de memoria
      lineBuf += c;
    }
  }
}
