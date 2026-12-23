// =============================================================================
// remote_actions.h  -  Acoes remotas por firmware (v0.12.0)
// =============================================================================
// COMO USAR
//   Sem console serial, a forma de "mandar um comando" para a placa e publicar
//   um firmware novo (OTA) com um destes numeros ("token") alterado. Na
//   proxima inicializacao a placa compara o token com o ultimo que ja
//   executou (guardado na NVS) e, se for DIFERENTE, executa a acao UMA vez.
//   Token 0 = acao desligada. Para repetir uma acao, use um token novo.
//
// 1) APAGAR O LOG INTEIRO
//      #define ACTION_ERASE_LOG_TOKEN  1      (depois 2, 3... para apagar de novo)
//
// 2) REENVIAR O HISTORICO PARA A NUVEM a partir de uma data/hora (horario de
//    Brasilia). Util para repor dados que a nuvem perdeu. So reenvia o que
//    ainda esta no log (os ~6 dias mais recentes).
//      #define ACTION_RESEND_TOKEN     1
//      #define ACTION_RESEND_FROM      "2026-10-01 12:00:00"
//    ATENCAO: a TagoIO guarda os reenvios como dados NOVOS (duplicados na
//    mesma hora de chegada); o instante real da leitura vai em device_ts.
// =============================================================================
#pragma once

#define ACTION_ERASE_LOG_TOKEN 2  // v0.13.0: log recomeca (registro passou de 180 para 212 bytes: sensores). Zera tambem o ponteiro de envio

#define ACTION_RESEND_TOKEN 0
#define ACTION_RESEND_FROM "2026-01-01 00:00:00"

// =============================================================================
// INTERVALO DE COLETA FIXO NO FIRMWARE - v0.12.3
// =============================================================================
// Sem console serial nao da para usar "collect interval". Se este valor for
// maior que 0, ele MANDA (substitui o intervalo salvo na NVS). 0 = usa o valor
// da NVS (padrao 30 s).
//
// Referencias (a TagoIO guarda 43 variaveis por leitura):
//    60 s ->  1 leitura/min  ->  ~62 mil variaveis/dia
//    30 s ->  2 leituras/min -> ~124 mil variaveis/dia
//     5 s -> 12 leituras/min -> ~743 mil variaveis/dia (o plano gratuito tem
//            limite de ~800 mil registros: cerca de 1 dia)
// (some ~25 mil/dia das variaveis diag_*, enviadas a cada 60 s)
// O envio atual dá conta de ~1 leitura a cada 2 s; 1 s por leitura (plano da
// tese) exige envio em lote, previsto para a versao com o Mosquitto.
// =============================================================================
#define COLLECT_INTERVAL_OVERRIDE_S 60

// =============================================================================
// MODO DE DEPURACAO (dados simulados) - v0.12.2
// =============================================================================
// Permite validar toda a cadeia (coleta -> log em flash -> MQTT -> TagoIO) com
// o inversor desligado. Os registros simulados sao inconfundiveis: status = 99
// e as variaveis dbg_sim = 1 e dbg_seq (ver debug_sim.h).
//
//   0 = DESLIGADO (producao: so dados reais do inversor)
//   1 = simula SOMENTE quando o inversor nao responde (a noite, por exemplo);
//       de manha, quando ele liga, voltam os dados reais sozinhos
//   2 = simula SEMPRE, ignorando o inversor
//
// ATENCAO: antes de iniciar a coleta valida da pesquisa, volte para 0 e
// publique de novo. No modo 1, qualquer falha de leitura do inversor durante
// o dia tambem injetaria pontos simulados (marcados com status = 99).
// =============================================================================
#define DEBUG_SIM_MODE 0

// Executa as acoes pendentes. Chamar no setup(), depois de logInit().
void applyRemoteActions();
