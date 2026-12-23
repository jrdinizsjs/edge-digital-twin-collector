// =============================================================================
// wifi_manager.cpp  -  Implementacao do gerenciador de Wi-Fi
// =============================================================================
#include "wifi_manager.h"
#include "eventlog.h"
#include <WiFi.h>
#include <WiFiMulti.h>  // classe do ESP32 que escolhe entre varias redes
#include "settings.h"

// Tempo maximo esperando cada tentativa de conexao.
static const uint32_t CONNECT_TIMEOUT_MS = 10000;
// Pausa entre uma tentativa que falhou e a proxima.
static const uint32_t RETRY_DELAY_MS = 5000;

// Guarda a lista de redes conhecidas. E um PONTEIRO (criado com "new") porque o
// WiFiMulti desta versao do framework (Arduino-ESP32 2.0.17) NAO tem como
// esvaziar a lista: a unica forma de recomeca-la e destruir o objeto e criar
// outro (o destrutor libera a memoria das redes antigas).
static WiFiMulti *multi = nullptr;
static volatile WifiState state = WifiState::NO_NETWORKS;

// Versao da lista de redes que ja foi carregada no WiFiMulti.
// Comeca em "invalida" para forcar a primeira carga.
static uint32_t loadedVersion = 0xFFFFFFFF;

// Quantas redes validas foram carregadas na ultima vez. Fica guardado aqui para
// a tarefa NAO precisar consultar a NVS a cada volta do loop (a lista so muda
// quando o usuario usa o console, e isso e detectado pelo settingsVersion()).
static int knownNetworks = 0;

// -----------------------------------------------------------------------------
// Eventos do Wi-Fi: o ESP32 avisa quando algo acontece. Servem so para log,
// e o "motivo" da desconexao ajuda a diagnosticar problemas
// (ex.: 201 = rede nao encontrada, 15 = senha incorreta).
// -----------------------------------------------------------------------------
// Limita o registro de quedas: com a rede fora, o ESP32 tenta reconectar a cada
// poucos segundos e inundaria o log. Registra a 1a queda e depois no maximo
// uma por minuto, informando quantas foram omitidas.
static uint32_t wifiDownLastMs = 0;
static uint32_t wifiDownSuppressed = 0;

static void onWifiEvent(arduino_event_id_t event, arduino_event_info_t info) {
  switch (event) {
    case ARDUINO_EVENT_WIFI_STA_CONNECTED:
      Serial.printf("[wifi] associado ao roteador (canal %u)\n",
                    (unsigned)info.wifi_sta_connected.channel);
      break;
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      Serial.printf("[wifi] IP obtido: %s\n", WiFi.localIP().toString().c_str());
      eventLog(EVT_WIFI_UP, (int32_t)WiFi.RSSI(), 0, 0, WiFi.SSID().c_str());
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      Serial.printf("[wifi] desconectado (motivo %u)\n",
                    (unsigned)info.wifi_sta_disconnected.reason);
      {
        uint32_t nowMs = millis();
        if (wifiDownLastMs == 0 || nowMs - wifiDownLastMs > 60000UL) {
          eventLog(EVT_WIFI_DOWN, (int32_t)info.wifi_sta_disconnected.reason, (int32_t)wifiDownSuppressed);
          wifiDownSuppressed = 0;
          wifiDownLastMs = nowMs ? nowMs : 1;
        } else {
          wifiDownSuppressed++;
        }
      }
      break;
    default:
      break;
  }
}

// -----------------------------------------------------------------------------
// Copia as redes salvas na NVS para dentro do WiFiMulti.
// Retorna quantas redes foram carregadas.
// -----------------------------------------------------------------------------
static int loadNetworks() {
  loadedVersion = settingsVersion();  // anota a versao ANTES de ler
  delete multi;                       // descarta a lista antiga (delete nullptr e seguro)
  multi = new WiFiMulti();            // comeca uma lista nova, vazia
  int count = 0;
  for (int slot = 0; slot < WIFI_MAX_NETWORKS; slot++) {
    String ssid, pass;
    if (settingsWifiGet(slot, ssid, pass)) {
      // Senha vazia = rede aberta (o WiFiMulti espera nullptr nesse caso).
      // addAP devolve false se o SSID for invalido; so contamos as aceitas.
      if (multi->addAP(ssid.c_str(), pass.length() > 0 ? pass.c_str() : nullptr)) {
        count++;
      }
    }
  }
  return count;
}

// -----------------------------------------------------------------------------
// Tarefa que roda em segundo plano, em loop infinito. A cada volta:
//   1. Se a lista de redes mudou (console), recarrega.
//   2. Se nao ha redes salvas, espera.
//   3. Se ja esta conectado, so confere de novo em 1 s.
//   4. Se nao esta conectado, procura e conecta (multi->run).
// -----------------------------------------------------------------------------
static void wifiTask(void *) {
  for (;;) {
    // 1) Lista alterada?
    if (loadedVersion != settingsVersion()) {
      knownNetworks = loadNetworks();
      Serial.printf("[wifi] lista atualizada: %d rede(s)\n", knownNetworks);
      // Se estava conectado, desconecta para reavaliar com a lista nova
      // (a rede atual pode ter sido apagada).
      if (WiFi.status() == WL_CONNECTED) WiFi.disconnect(false);
    }

    // 2) Nada salvo: nao ha o que tentar.
    if (knownNetworks == 0) {
      state = WifiState::NO_NETWORKS;
      vTaskDelay(pdMS_TO_TICKS(2000));
      continue;
    }

    // 3) Conectado: nada a fazer alem de vigiar.
    if (WiFi.status() == WL_CONNECTED) {
      state = WifiState::CONNECTED;
      vTaskDelay(pdMS_TO_TICKS(1000));
      continue;
    }

    // 4) Desconectado: escaneia as redes ao redor, pega a conhecida com melhor
    //    sinal e tenta conectar. Esta chamada BLOQUEIA ate CONNECT_TIMEOUT_MS
    //    (por isso roda numa tarefa propria e nao trava o resto do programa).
    state = WifiState::CONNECTING;
    Serial.println("[wifi] procurando redes conhecidas...");
    uint8_t result = multi->run(CONNECT_TIMEOUT_MS);

    if (result == WL_CONNECTED) {
      state = WifiState::CONNECTED;
      Serial.printf("[wifi] conectado a '%s' (sinal %d dBm)\n",
                    WiFi.SSID().c_str(), (int)WiFi.RSSI());
    } else {
      Serial.printf("[wifi] falhou (status %u); nova tentativa em %lu s\n",
                    (unsigned)result, (unsigned long)(RETRY_DELAY_MS / 1000));
      vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_MS));
    }
  }
}

void wifiManagerStart() {
  // Nome da placa na rede (aparece na lista de dispositivos do roteador).
  // Precisa ser definido ANTES de ligar o Wi-Fi.
  WiFi.setHostname("edge-collector");

  WiFi.mode(WIFI_STA);          // modo "cliente" (conecta a um roteador)
  // Desliga o modo de economia de energia do radio Wi-Fi. Esse modo
  // ("modem sleep") faz o ESP32 "cochilar" entre pacotes para economizar
  // energia, mas em alguns roteadores isso causa perda de pacotes bem na
  // hora do aperto de mao de autenticacao (handshake), gerando quedas
  // repetidas com o motivo "4-way handshake timeout". Como a placa fica
  // ligada na tomada (nao e bateria), nao ha motivo para economizar energia
  // aqui -- preferimos uma conexao estavel.
  WiFi.setSleep(false);
  WiFi.persistent(false);       // o SDK nao grava rede/senha por conta propria:
                                // so a NOSSA NVS guarda credenciais
  WiFi.setAutoReconnect(false); // quem decide reconectar e o nosso codigo, para
                                // poder escolher outra rede da lista se preciso
  WiFi.onEvent(onWifiEvent);

  // Cria a tarefa: nome, pilha de 6 KB, prioridade 1, sem parametros.
  xTaskCreate(wifiTask, "wifi_mgr", 6144, nullptr, 1, nullptr);
}

WifiState wifiState() { return state; }

String wifiStatusLine() {
  switch (state) {
    case WifiState::CONNECTED:
      return "conectado a '" + WiFi.SSID() + "' IP " + WiFi.localIP().toString() +
             " sinal " + String(WiFi.RSSI()) + " dBm";
    case WifiState::CONNECTING:
      return "procurando/conectando...";
    case WifiState::NO_NETWORKS:
    default:
      return "nenhuma rede salva (use: wifi add \"SSID\" \"senha\")";
  }
}
