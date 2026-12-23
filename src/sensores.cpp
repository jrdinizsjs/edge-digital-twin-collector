#include "sensores.h"
#include <math.h>
#if defined(ESP32)
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#endif

namespace {
TwoWire *W = nullptr;
SensoresCfg C;
SemaphoreHandle_t MX = nullptr;
SensoresInst ULT;
portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;

// acumuladores do minuto
double aG = 0, aT1 = 0, aT2 = 0;
float  gMn = NAN, gMx = NAN;
uint16_t nG = 0, nT1 = 0, nT2 = 0;

// offset noturno
double offAcc = 0; uint16_t offN = 0; bool offAtivo = false;

float ultT[2] = {NAN, NAN};
uint8_t rejT[2] = {0, 0};

const uint8_t REG_CONV = 0, REG_CFG = 1;

bool trava(uint32_t ms) {
  if (!MX) return true;
  return xSemaphoreTake(MX, pdMS_TO_TICKS(ms)) == pdTRUE;
}
void solta() { if (MX) xSemaphoreGive(MX); }

bool presente(uint8_t end) {
  W->beginTransmission(end);
  return W->endTransmission() == 0;
}

// leitura unica: mux (MUX[2:0]), pga (PGA[2:0]); devolve contagens
bool leRaw(uint8_t end, uint8_t mux, uint8_t pga, int16_t &raw) {
  uint16_t cfg = 0x8000 | (uint16_t)(mux & 7) << 12 | (uint16_t)(pga & 7) << 9
               | 0x0100 | (4 << 5) | 0x0003;    // single-shot, 128 SPS, comparador off
  W->beginTransmission(end);
  W->write(REG_CFG); W->write(cfg >> 8); W->write(cfg & 0xFF);
  if (W->endTransmission() != 0) return false;
  uint32_t t0 = millis();
  for (;;) {                                  // espera OS=1 (fim da conversao)
    W->beginTransmission(end); W->write(REG_CFG);
    if (W->endTransmission(false) != 0) return false;
    if (W->requestFrom((int)end, 2) != 2) return false;
    uint16_t c = (W->read() << 8) | W->read();
    if (c & 0x8000) break;
    if (millis() - t0 > 40) return false;
    delay(1);
  }
  W->beginTransmission(end); W->write(REG_CONV);
  if (W->endTransmission(false) != 0) return false;
  if (W->requestFrom((int)end, 2) != 2) return false;
  raw = (int16_t)((W->read() << 8) | W->read());
  return true;
}

// media de n conversoes; devolve false se alguma falhar
bool mediaRaw(uint8_t end, uint8_t mux, uint8_t pga, uint8_t n, float &media) {
  long soma = 0;
  for (uint8_t i = 0; i < n; i++) {
    int16_t r;
    if (!leRaw(end, mux, pga, r)) return false;
    soma += r;
  }
  media = (float)soma / n;
  return true;
}

float ntcTemp(float vmeio, float vsup, uint8_t i) {
  float r = C.rFixo * vmeio / (vsup - vmeio);
  float invT = 1.0f / 298.15f + logf(r / C.ntcR0[i]) / C.ntcB[i];
  return 1.0f / invT - 273.15f;
}

bool leNtc(uint8_t i, float vsup, float &tOut) {
  // um chip: NTC1=AIN2, NTC2=AIN3 (mux 6, 7). dois chips: AIN0, AIN1 (mux 4, 5)
  bool um = (C.endNtc == C.endCel);
  uint8_t mux = um ? (6 + i) : (4 + i);
  float c;
  if (!mediaRaw(C.endNtc, mux, 1, 8, c)) return false;     // PGA +-4,096 V
  float v = c * 0.000125f;
  if (v < 0.05f || v > vsup - 0.05f) return false;          // curto ou aberto
  float t = ntcTemp(v, vsup, i);
  bool faixa = (i == 0) ? (t > -10 && t < 100) : (t > -10 && t < 60);
  if (!faixa) return false;
  if (!isnan(ultT[i]) && fabsf(t - ultT[i]) > 5.0f && rejT[i] < 3) {  // salto
    rejT[i]++;
    return false;
  }
  rejT[i] = 0; ultT[i] = t; tOut = t;
  return true;
}
}  // namespace

void sensoresInicia(TwoWire &w, const SensoresCfg &cfg, void *mutexI2C) {
  W = &w; C = cfg; MX = (SemaphoreHandle_t)mutexI2C;
}

void sensoresAmostra(SensoresInst &o, bool lerNtc) {
  o.sSens = 0;
  if (!trava(150)) return;
  bool okCel = presente(C.endCel);
  bool okNtc = (C.endNtc == C.endCel) ? okCel : presente(C.endNtc);
  if (okCel) o.sSens |= SS_ADS_CEL;
  if (okNtc) o.sSens |= SS_ADS_NTC;

  // ---- celula: diferencial AIN0-AIN1, +-0,256 V (7,8125 uV por passo), media de 8
  float c;
  if (okCel && mediaRaw(C.endCel, 0, 5, 8, c)) {
    float mv = c * 0.0078125f;
    o.vMv = mv;
    // faixa fisica: celula entrega ate cerca de 35 mV; fora disso = cabo solto/falha
    if (mv > -1.5f && mv < 60.0f) {
      o.sSens |= SS_CELULA;
      o.gOk = true;
      float tc = isnan(o.tMod) ? ULT.tMod : o.tMod;
      if (isnan(tc)) tc = 25.0f;
      float s = (C.sMvKwm2 / 1000.0f) * (1.0f + C.alfa * (tc - 25.0f));  // mV por W/m2
      float g = (mv - C.vOffMv) / s;
      if (g < 0) g = 0;
      o.g = g;
      if (offAtivo) { offAcc += mv; offN++; }
    }
  }
  // ---- NTC
  if (lerNtc && okNtc) {
    float vs = C.vSup;
    if (C.endNtc != C.endCel) {                       // dois chips: mede a alimentacao em AIN2
      float cs;
      if (mediaRaw(C.endNtc, 6, 1, 8, cs)) vs = cs * 0.000125f;
    }
    float t;
    if (leNtc(0, vs, t)) { o.t1Ok = true; o.tMod = t; o.sSens |= SS_NTC1; }
    if (leNtc(1, vs, t)) { o.t2Ok = true; o.tAmb = t; o.sSens |= SS_NTC2; }
  }
  solta();
}

static void tarefa(void *) {
  uint32_t n = 0;
  for (;;) {
    SensoresInst o;
    bool ntc = (n % 5 == 0);
    o.tMod = ULT.t1Ok ? ULT.tMod : NAN;           // ultima T valida compensa G
    sensoresAmostra(o, ntc);
    if (!ntc) {                                    // mantem T entre leituras de NTC
      o.tMod = ULT.tMod; o.tAmb = ULT.tAmb;
      o.t1Ok = ULT.t1Ok; o.t2Ok = ULT.t2Ok;
      o.sSens |= (ULT.sSens & (SS_NTC1 | SS_NTC2));
    }
    portENTER_CRITICAL(&mux_);
    ULT = o;
    if (o.gOk) {
      aG += o.g; nG++;
      gMn = isnan(gMn) ? o.g : fminf(gMn, o.g);
      gMx = isnan(gMx) ? o.g : fmaxf(gMx, o.g);
    }
    if (ntc && o.t1Ok) { aT1 += o.tMod; nT1++; }
    if (ntc && o.t2Ok) { aT2 += o.tAmb; nT2++; }
    portEXIT_CRITICAL(&mux_);
    n++;
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

void sensoresIniciaTarefa(uint8_t prio, uint32_t pilha) {
  xTaskCreate(tarefa, "sensores", pilha, nullptr, prio, nullptr);
}

SensoresInst sensoresUltima() {
  portENTER_CRITICAL(&mux_);
  SensoresInst o = ULT;
  portEXIT_CRITICAL(&mux_);
  return o;
}

SensoresMinuto sensoresMinuto() {
  SensoresMinuto m;
  portENTER_CRITICAL(&mux_);
  if (nG) { m.gMed = aG / nG; m.gMin = gMn; m.gMax = gMx; }
  if (nT1) m.tMod = aT1 / nT1;
  if (nT2) m.tAmb = aT2 / nT2;
  m.nG = nG;
  m.sSens = ULT.sSens;                       // estado mais recente (nao OU do periodo)
  m.calVer = C.calVer;
  aG = aT1 = aT2 = 0; nG = nT1 = nT2 = 0; gMn = gMx = NAN;
  portEXIT_CRITICAL(&mux_);
  m.tCel = isnan(m.tMod) ? NAN : m.tMod;   // T_cel = T_mod (nota 04)
  return m;
}

void sensoresNoite(bool noite) {
  portENTER_CRITICAL(&mux_);
  if (noite) {
    offAtivo = true;
  } else if (offAtivo) {                          // amanheceu: aplica a media da noite
    if (offN >= 300) C.vOffMv = (float)(offAcc / offN);
    offAtivo = false; offAcc = 0; offN = 0;
  }
  portEXIT_CRITICAL(&mux_);
}
