// =============================================================================
// inverter.cpp  -  Decodificacao dos registradores do Growatt MIN 3000TL-XH
// =============================================================================
#include "inverter.h"

// Le tudo em UM pedido: registradores 3000 a 3109 (110 registradores).
// Isso cobre todos os campos dos grupos 1, 2 e 3 do mapa de registradores
// que se aplicam a este modelo (monofasico, sem bateria).
static const uint16_t BASE_ADDRESS = 3000;
static const uint16_t READ_COUNT = 110;

// Offset de cada campo DENTRO do bloco lido (offset = endereco - BASE_ADDRESS).
// Os numeros e escalas vem diretamente do protocolo Growatt (AppNote
// WIT-Modbus-RTU-Protocol-II, secao "2.2 Input register"), conferidos
// registrador a registrador. Campos de fase 2/3, linha-linha, EPS e
// bateria/BDC foram deliberadamente OMITIDOS aqui por nao se aplicarem a
// este modelo monofasico sem bateria (ver inverter.h).
enum RegOffset {
  OFF_STATUS        = 0,
  OFF_PPV_H         = 1,    // 3001-3002 (32 bits, 0.1 W)
  OFF_VPV1          = 3,
  OFF_IPV1          = 4,
  OFF_PPV1_H        = 5,    // 3005-3006 (32 bits, 0.1 W)
  OFF_VPV2          = 7,
  OFF_IPV2          = 8,
  OFF_PPV2_H        = 9,    // 3009-3010 (32 bits, 0.1 W)
  OFF_PSYS_H        = 19,   // 3019-3020 (32 bits, 0.1 W)
  OFF_QAC_H         = 21,   // 3021-3022 (32 bits, 0.1 VAr)
  OFF_PAC_H         = 23,   // 3023-3024 (32 bits, 0.1 W)
  OFF_FAC           = 25,
  OFF_VAC1          = 26,
  OFF_IAC1          = 27,
  OFF_PAC1_H        = 28,   // 3028-3029 (32 bits, 0.1 VA)
  OFF_PTOUSER_H     = 41,   // 3041-3042 (32 bits, 0.1 W)
  OFF_PTOGRID_H     = 43,   // 3043-3044 (32 bits, 0.1 W)
  OFF_PTOLOAD_H     = 45,   // 3045-3046 (32 bits, 0.1 W)
  OFF_TIME_TOTAL_H  = 47,   // 3047-3048 (32 bits, 0.5 s)
  OFF_EAC_TODAY_H   = 49,   // 3049-3050 (32 bits, 0.1 kWh)
  OFF_EAC_TOTAL_H   = 51,   // 3051-3052 (32 bits, 0.1 kWh)
  OFF_EPV_TOTAL_H   = 53,   // 3053-3054 (32 bits, 0.1 kWh)
  OFF_EPV1_TODAY_H  = 55,   // 3055-3056
  OFF_EPV1_TOTAL_H  = 57,   // 3057-3058
  OFF_EPV2_TODAY_H  = 59,   // 3059-3060
  OFF_EPV2_TOTAL_H  = 61,   // 3061-3062
  OFF_ETOUSER_TODAY_H = 67, // 3067-3068
  OFF_ETOUSER_TOTAL_H = 69, // 3069-3070
  OFF_ETOGRID_TODAY_H = 71, // 3071-3072
  OFF_ETOGRID_TOTAL_H = 73, // 3073-3074
  OFF_ELOAD_TODAY_H   = 75, // 3075-3076
  OFF_ELOAD_TOTAL_H   = 77, // 3077-3078
  OFF_ISO           = 87,
  OFF_DCI_R         = 88,
  OFF_GFCI          = 91,
  OFF_TEMP1         = 93,
  OFF_TEMP2         = 94,
  OFF_TEMP3         = 95,
  OFF_IPF           = 100,
  OFF_REAL_OP_PCT   = 101,
  OFF_FAULT_MAIN    = 105,
  OFF_WARN_MAIN     = 106,
};

// Combina dois registradores consecutivos (H depois L) num numero de 32
// bits. O protocolo Growatt usa esta ordem para valores que nao cabem em 16
// bits (ex.: energia total pode passar de 6553.5, limite de um so registrador).
static uint32_t combine32(const uint16_t *regs, int offsetHigh) {
  return ((uint32_t)regs[offsetHigh] << 16) | regs[offsetHigh + 1];
}

InverterReading inverterRead(uint8_t slaveId) {
  InverterReading r{};
  r.valid = false;
  inverterClearSensors(r);

  uint16_t regs[READ_COUNT];
  ModbusResult status = modbusReadInputRegisters(slaveId, BASE_ADDRESS, READ_COUNT, regs);
  r.status = status;
  if (status != ModbusResult::OK) return r;

  r.inverterStatus = regs[OFF_STATUS];
  r.ppv    = combine32(regs, OFF_PPV_H) * 0.1f;
  r.vpv1   = regs[OFF_VPV1] * 0.1f;
  r.ipv1   = regs[OFF_IPV1] * 0.1f;
  r.ppv1   = combine32(regs, OFF_PPV1_H) * 0.1f;
  r.vpv2   = regs[OFF_VPV2] * 0.1f;
  r.ipv2   = regs[OFF_IPV2] * 0.1f;
  r.ppv2   = combine32(regs, OFF_PPV2_H) * 0.1f;
  r.psys   = combine32(regs, OFF_PSYS_H) * 0.1f;
  r.qac    = combine32(regs, OFF_QAC_H) * 0.1f;
  r.pac    = combine32(regs, OFF_PAC_H) * 0.1f;
  r.fac    = regs[OFF_FAC] * 0.01f;
  r.vac1   = regs[OFF_VAC1] * 0.1f;
  r.iac1   = regs[OFF_IAC1] * 0.1f;
  r.pac1   = combine32(regs, OFF_PAC1_H) * 0.1f;

  r.ptouserTotal = combine32(regs, OFF_PTOUSER_H) * 0.1f;
  r.ptogridTotal = combine32(regs, OFF_PTOGRID_H) * 0.1f;
  r.ptoloadTotal = combine32(regs, OFF_PTOLOAD_H) * 0.1f;
  r.timeTotal    = combine32(regs, OFF_TIME_TOTAL_H) * 0.5f / 3600.0f;  // s -> horas
  r.energyToday  = combine32(regs, OFF_EAC_TODAY_H) * 0.1f;
  r.energyTotal  = combine32(regs, OFF_EAC_TOTAL_H) * 0.1f;
  r.epvTotal     = combine32(regs, OFF_EPV_TOTAL_H) * 0.1f;
  r.epv1Today    = combine32(regs, OFF_EPV1_TODAY_H) * 0.1f;
  r.epv1Total    = combine32(regs, OFF_EPV1_TOTAL_H) * 0.1f;
  r.epv2Today    = combine32(regs, OFF_EPV2_TODAY_H) * 0.1f;
  r.epv2Total    = combine32(regs, OFF_EPV2_TOTAL_H) * 0.1f;
  r.etouserToday = combine32(regs, OFF_ETOUSER_TODAY_H) * 0.1f;
  r.etouserTotal = combine32(regs, OFF_ETOUSER_TOTAL_H) * 0.1f;
  r.etogridToday = combine32(regs, OFF_ETOGRID_TODAY_H) * 0.1f;
  r.etogridTotal = combine32(regs, OFF_ETOGRID_TOTAL_H) * 0.1f;
  r.eloadToday   = combine32(regs, OFF_ELOAD_TODAY_H) * 0.1f;
  r.eloadTotal   = combine32(regs, OFF_ELOAD_TOTAL_H) * 0.1f;

  r.iso            = regs[OFF_ISO] * 1.0f;      // ja em kOhm (escala 1)
  r.dciR           = regs[OFF_DCI_R] * 0.1f;
  r.gfci           = regs[OFF_GFCI] * 1.0f;      // ja em mA (escala 1)
  r.temperature    = regs[OFF_TEMP1] * 0.1f;
  r.temp2          = regs[OFF_TEMP2] * 0.1f;
  r.temp3          = regs[OFF_TEMP3] * 0.1f;
  // IPF: o protocolo descreve a faixa como "0-20000" sem deixar clara a
  // escala exata (nao encontrei confirmacao inequivoca no documento fonte).
  // Por seguranca, mantemos o valor CRU (sem escala aplicada) ate confirmar
  // com uma leitura real do inversor -- nao adivinhamos um fator de escala.
  r.ipf            = regs[OFF_IPF] * 1.0f;  // valor bruto, ver comentario acima
  r.realOpPercent  = regs[OFF_REAL_OP_PCT] * 1.0f;
  r.faultMaincode  = regs[OFF_FAULT_MAIN];
  r.warnMaincode   = regs[OFF_WARN_MAIN];

  r.valid = true;
  return r;
}

const char *INVERTER_CSV_HEADER =
    "status,ppv_w,vpv1_v,ipv1_a,ppv1_w,vpv2_v,ipv2_a,ppv2_w,psys_w,qac_var,"
    "pac_w,fac_hz,vac1_v,iac1_a,pac1_va,"
    "ptouser_total_w,ptogrid_total_w,ptoload_total_w,time_total_h,"
    "energy_today_kwh,energy_total_kwh,epv_total_kwh,"
    "epv1_today_kwh,epv1_total_kwh,epv2_today_kwh,epv2_total_kwh,"
    "etouser_today_kwh,etouser_total_kwh,etogrid_today_kwh,etogrid_total_kwh,"
    "eload_today_kwh,eload_total_kwh,"
    "iso_kohm,dci_r_ma,gfci_ma,temperature_c,temp2_c,temp3_c,"
    "ipf,real_op_percent,fault_maincode,warn_maincode,"
    "g_cel_wm2,g_cel_max_wm2,g_cel_min_wm2,t_mod_c,t_amb_c,t_cel_c,s_sens,cal_ver";

String inverterToCsv(const InverterReading &r) {
  char buf[560];
  snprintf(buf, sizeof(buf),
    "%u,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,"
    "%.1f,%.2f,%.1f,%.1f,%.1f,"
    "%.1f,%.1f,%.1f,%.2f,"
    "%.1f,%.1f,%.1f,"
    "%.1f,%.1f,%.1f,%.1f,"
    "%.1f,%.1f,%.1f,%.1f,"
    "%.1f,%.1f,"
    "%.0f,%.1f,%.0f,%.1f,%.1f,%.1f,"
    "%.2f,%.0f,%u,%u,"
    "%.1f,%.1f,%.1f,%.2f,%.2f,%.2f,%.0f,%.0f",
    (unsigned)r.inverterStatus, r.ppv, r.vpv1, r.ipv1, r.ppv1, r.vpv2, r.ipv2, r.ppv2, r.psys, r.qac,
    r.pac, r.fac, r.vac1, r.iac1, r.pac1,
    r.ptouserTotal, r.ptogridTotal, r.ptoloadTotal, r.timeTotal,
    r.energyToday, r.energyTotal, r.epvTotal,
    r.epv1Today, r.epv1Total, r.epv2Today, r.epv2Total,
    r.etouserToday, r.etouserTotal, r.etogridToday, r.etogridTotal,
    r.eloadToday, r.eloadTotal,
    r.iso, r.dciR, r.gfci, r.temperature, r.temp2, r.temp3,
    r.ipf, r.realOpPercent, (unsigned)r.faultMaincode, (unsigned)r.warnMaincode,
    r.gCel, r.gCelMax, r.gCelMin, r.tMod, r.tAmb, r.tCel, r.sSens, r.calVer);
  return String(buf);
}

const InverterFieldInfo INVERTER_FIELDS[INVERTER_FIELD_COUNT] = {
  {"status", nullptr}, {"ppv", "W"}, {"vpv1", "V"}, {"ipv1", "A"}, {"ppv1", "W"},
  {"vpv2", "V"}, {"ipv2", "A"}, {"ppv2", "W"}, {"psys", "W"}, {"qac", "VAr"},
  {"pac", "W"}, {"fac", "Hz"}, {"vac1", "V"}, {"iac1", "A"}, {"pac1", "VA"},
  {"ptouser_total", "W"}, {"ptogrid_total", "W"}, {"ptoload_total", "W"}, {"time_total", "h"},
  {"energy_today", "kWh"}, {"energy_total", "kWh"}, {"epv_total", "kWh"},
  {"epv1_today", "kWh"}, {"epv1_total", "kWh"}, {"epv2_today", "kWh"}, {"epv2_total", "kWh"},
  {"etouser_today", "kWh"}, {"etouser_total", "kWh"}, {"etogrid_today", "kWh"}, {"etogrid_total", "kWh"},
  {"eload_today", "kWh"}, {"eload_total", "kWh"},
  {"iso", "kOhm"}, {"dci_r", "mA"}, {"gfci", "mA"}, {"temperature", "C"}, {"temp2", "C"}, {"temp3", "C"},
  {"ipf", nullptr}, {"real_op_percent", "%"}, {"fault_maincode", nullptr}, {"warn_maincode", nullptr},
  // Sensores do Edge 2 (v0.13.0)
  {"g_cel", "W/m2"}, {"g_cel_max", "W/m2"}, {"g_cel_min", "W/m2"},
  {"t_mod", "C"}, {"t_amb", "C"}, {"t_cel", "C"}, {"s_sens", nullptr}, {"cal_ver", nullptr},
};

void inverterToValues(const InverterReading &r, float out[INVERTER_FIELD_COUNT]) {
  const float v[INVERTER_FIELD_COUNT] = {
    (float)r.inverterStatus, r.ppv, r.vpv1, r.ipv1, r.ppv1, r.vpv2, r.ipv2, r.ppv2, r.psys, r.qac,
    r.pac, r.fac, r.vac1, r.iac1, r.pac1,
    r.ptouserTotal, r.ptogridTotal, r.ptoloadTotal, r.timeTotal,
    r.energyToday, r.energyTotal, r.epvTotal,
    r.epv1Today, r.epv1Total, r.epv2Today, r.epv2Total,
    r.etouserToday, r.etouserTotal, r.etogridToday, r.etogridTotal,
    r.eloadToday, r.eloadTotal,
    r.iso, r.dciR, r.gfci, r.temperature, r.temp2, r.temp3,
    r.ipf, r.realOpPercent, (float)r.faultMaincode, (float)r.warnMaincode,
    r.gCel, r.gCelMax, r.gCelMin, r.tMod, r.tAmb, r.tCel, r.sSens, r.calVer,
  };
  for (int i = 0; i < INVERTER_FIELD_COUNT; i++) out[i] = v[i];
  // Registro so de sensores: os 42 campos do inversor nao existem -> NaN (nao publicados).
  if (r.sensorOnly)
    for (int i = 0; i < 42; i++) out[i] = NAN;
}

