// =============================================================================
// debug_sim.cpp  -  Leitura SIMULADA do inversor
// =============================================================================
#include "debug_sim.h"

#include <math.h>
#include <string.h>

void debugSimReading(uint32_t epoch, InverterReading &r) {
  memset(&r, 0, sizeof(r));
  r.valid = true;
  r.status = ModbusResult::OK;

  const float s = sinf(2.0f * (float)M_PI * (float)(epoch % 600UL) / 600.0f);  // -1..1, periodo 10 min
  const float day = (float)(epoch % 86400UL) / 86400.0f;                       // 0..1 no dia UTC

  r.inverterStatus = DEBUG_SIM_STATUS;  // marca de "simulado"
  r.ppv = 1500.0f + 1000.0f * s;
  r.vpv1 = 300.0f + 20.0f * s;
  r.vpv2 = 300.0f - 20.0f * s;
  r.ppv1 = r.ppv / 2.0f;
  r.ppv2 = r.ppv / 2.0f;
  r.ipv1 = r.ppv1 / r.vpv1;
  r.ipv2 = r.ppv2 / r.vpv2;
  r.psys = r.ppv;
  r.qac = 0.0f;
  r.pac = 0.95f * r.ppv;
  r.fac = 60.0f;
  r.vac1 = 220.0f + 2.0f * s;
  r.iac1 = r.pac / r.vac1;
  r.pac1 = r.pac;

  r.ptouserTotal = 0.0f;
  r.ptogridTotal = r.pac;
  r.ptoloadTotal = 0.0f;
  r.timeTotal = 1000.0f + day * 24.0f;
  r.energyToday = day * 10.0f;
  r.energyTotal = 1000.0f + r.energyToday;
  r.epvTotal = r.energyTotal;
  r.epv1Today = r.energyToday / 2.0f;
  r.epv1Total = r.energyTotal / 2.0f;
  r.epv2Today = r.energyToday / 2.0f;
  r.epv2Total = r.energyTotal / 2.0f;
  r.etouserToday = 0.0f;
  r.etouserTotal = 0.0f;
  r.etogridToday = r.energyToday;
  r.etogridTotal = r.energyTotal;
  r.eloadToday = 0.0f;
  r.eloadTotal = 0.0f;

  r.iso = 65530.0f;
  r.dciR = 0.0f;
  r.gfci = 0.0f;
  r.temperature = 30.0f + 5.0f * s;
  r.temp2 = r.temperature;
  r.temp3 = 0.0f;
  r.ipf = 20000.0f;
  r.realOpPercent = r.ppv / 3000.0f * 100.0f;
  r.faultMaincode = 0;
  r.warnMaincode = 0;
}
