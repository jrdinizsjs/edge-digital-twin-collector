// =============================================================================
// remote_actions.cpp  -  Acoes remotas por firmware
// =============================================================================
#include "remote_actions.h"

#include "eventlog.h"
#include "flashlog.h"
#include "settings.h"
#include "timeutil.h"

void applyRemoteActions() {
  // 1) Apagar o log.
  uint32_t eraseToken = ACTION_ERASE_LOG_TOKEN;
  if (eraseToken != 0 && eraseToken != settingsActionGet("erase")) {
    bool ok = logEraseAll();
    settingsSyncSetAcked(0);  // o log recomeca do registro 1
    settingsActionSet("erase", eraseToken);
    Serial.printf("[act] apagar log (token %u): %s\n", (unsigned)eraseToken, ok ? "feito" : "FALHOU");
    eventLog(EVT_LOG_ERASED, (int32_t)eraseToken, ok ? 1 : 0);
  }

  // 2) Reenviar o historico a partir de uma data/hora.
  uint32_t resendToken = ACTION_RESEND_TOKEN;
  if (resendToken != 0 && resendToken != settingsActionGet("resend")) {
    uint32_t from = timeParseLocal(ACTION_RESEND_FROM);
    uint32_t seq = from ? logFindSeqFromEpoch(from) : 0;
    if (seq > 0) {
      settingsSyncSetAcked(seq - 1);  // o sincronizador recomeca no registro "seq"
      Serial.printf("[act] reenvio (token %u): a partir do registro %u (%s)\n",
                    (unsigned)resendToken, (unsigned)seq, ACTION_RESEND_FROM);
      eventLog(EVT_RESEND, (int32_t)resendToken, (int32_t)seq);
    } else {
      Serial.printf("[act] reenvio (token %u): nenhum registro a partir de %s\n",
                    (unsigned)resendToken, ACTION_RESEND_FROM);
    }
    settingsActionSet("resend", resendToken);
  }
}
