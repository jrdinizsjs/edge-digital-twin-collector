// =============================================================================
// watchdog.h  -  Supervisor independente + "caixa-preta" (v0.11.16)
// =============================================================================
// PARA QUE SERVE
//   Em operacao remota (sem console serial) uma tarefa que trava em silencio
//   (ex.: presa numa chamada de TLS, de I2C ou de SD) deixa a placa muda para
//   sempre. Este modulo resolve isso de duas formas:
//
//   1) Uma tarefa SUPERVISORA, separada das demais, confere se a coleta e o
//      envio ainda "batem o ponto" (wdBeat). Se uma tarefa ficar parada por
//      mais de 2 minutos, a placa reinicia sozinha.
//   2) Antes de reiniciar, grava uma "caixa-preta" (quem travou, em que etapa,
//      ha quanto tempo). No boot seguinte, esses dados saem nas variaveis
//      diag_prev_* da mensagem de diagnostico, dizendo ONDE a placa travou.
//
// ETAPAS (parametro "stage" de wdBeat)
//   Tarefa de nuvem (WD_CLOUD):
//     1 = inicio da volta (mqtt_cloud::service)  2 = leitura do log (flash)
//     3 = montagem do diagnostico            4 = publicar / esperar PUBACK ou ACK
//     5 = confirmacao + NVS                  6 = pausa entre envios
//     7 = TagoIO (reserva): conectando       8 = TagoIO (reserva): lendo a conexao
//     9 = broker PROPRIO: conectando (DNS+TCP+TLS+MQTT, ate ~35 s)
//    10 = enviando eventos do boot          11 = rajada da reserva TagoIO
//    12 = medindo latencia (eco)
//   Tarefa de coleta (WD_COLLECTOR):
//     1 = aguardando o proximo ciclo         2 = obtencao da hora (NTP/RTC)
//     3 = leitura do inversor (Modbus)       4 = gravacao no log (flash)
// =============================================================================
#pragma once
#include <Arduino.h>

enum WdTask { WD_CLOUD = 0, WD_COLLECTOR = 1, WD_COUNT = 2 };

// Cada tarefa chama isto no inicio de cada volta e antes de operacoes que
// podem bloquear, informando a etapa em que esta.
void wdBeat(WdTask task, uint8_t stage);

// Inicia a tarefa supervisora. Chamar no fim do setup(), depois de iniciar
// as demais tarefas.
void wdStart();

// Dados do ultimo reinicio causado por este supervisor (valid=false se o
// boot anterior foi normal, OTA ou queda de energia). Guarda o estado de TODAS
// as tarefas no momento do reinicio: se a coleta e a nuvem estavam presas na
// mesma etapa de SD, o problema e o cartao/driver, nao uma das tarefas.
struct WdPrev {
  bool valid;
  uint8_t trigger;            // 1 = nuvem, 2 = coleta (quem disparou o reinicio)
  uint8_t stage[WD_COUNT];    // etapa de cada tarefa (indice 0 = nuvem, 1 = coleta)
  uint32_t ageS[WD_COUNT];    // segundos sem bater o ponto, de cada tarefa
  uint32_t uptimeS;           // tempo ligada antes do reinicio
};
WdPrev wdPrevRestart();
