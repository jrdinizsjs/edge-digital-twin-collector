// =============================================================================
// inverter.h  -  Leitura decodificada do inversor Growatt MIN 3000TL-XH
// =============================================================================
// PARA QUE SERVE
//   Usa o modulo "modbus" para pedir os registradores certos ao inversor e
//   converte os numeros crus (inteiros de 16 bits) para unidades reais
//   (Watts, Volts, Amperes etc.), aplicando a escala de cada campo conforme
//   o protocolo Growatt (AppNote WIT-Modbus-RTU-Protocol-II).
//
// ESCOPO DOS CAMPOS (revisao completa do mapa de registradores)
//   O protocolo cobre uma familia inteira de inversores, incluindo modelos
//   trifasicos e hibridos com bateria. O MIN 3000TL-XH desta pesquisa e
//   MONOFASICO e SEM BATERIA -- por isso os campos abaixo excluem
//   deliberadamente: fase 2/3, tensoes linha-linha, EPS/backup, BDC/BMS e
//   caixa ATS (todos so existem em outras variantes e sempre voltariam
//   zero ou "reservado" aqui). Ver /docs (arquivo de mapeamento completo)
//   para o detalhamento de todos os grupos considerados e descartados.
// =============================================================================
#pragma once
#include <Arduino.h>
#include "modbus.h"

struct InverterReading {
  bool valid;           // false se a leitura falhou (ex.: inversor desligado)
  ModbusResult status;  // motivo, quando valid == false

  // --- Grupo 1: status e potencia instantanea ---------------------------
  uint16_t inverterStatus;  // 0=standby, 1=ongrid, 2=offgrid, 3=fault, 4=flash
  float ppv;          // potencia total dos paineis (W)
  float vpv1, ipv1, ppv1;  // tensao (V), corrente (A) e potencia (W) PV1
  float vpv2, ipv2, ppv2;  // tensao (V), corrente (A) e potencia (W) PV2
  float psys;         // potencia total do sistema (W)
  float qac;          // potencia reativa (VAr)
  float pac;          // potencia de saida para a rede (W)
  float fac;          // frequencia da rede (Hz)
  float vac1, iac1;   // tensao (V) e corrente (A) de saida
  float pac1;         // potencia aparente de saida (VA)

  // --- Grupo 2: potencias acumuladas e energia ---------------------------
  float ptouserTotal;   // potencia total consumida da rede (W)
  float ptogridTotal;   // potencia total injetada na rede (W)
  float ptoloadTotal;   // potencia total para a carga local (W)
  float timeTotal;      // tempo total de funcionamento (horas)
  float energyToday;    // energia gerada hoje (kWh)
  float energyTotal;    // energia total acumulada (kWh)
  float epvTotal;       // energia total dos paineis (kWh)
  float epv1Today, epv1Total;  // energia PV1 (hoje/total, kWh)
  float epv2Today, epv2Total;  // energia PV2 (hoje/total, kWh)
  float etouserToday, etouserTotal;  // energia consumida da rede (hoje/total, kWh)
  float etogridToday, etogridTotal;  // energia injetada na rede (hoje/total, kWh)
  float eloadToday, eloadTotal;      // energia da carga local (hoje/total, kWh)

  // --- Grupo 3: diagnostico e protecao ------------------------------------
  float iso;             // isolamento dos paineis em relacao a terra (kOhm)
  float dciR;            // corrente DC injetada na rede (mA)
  float gfci;            // corrente de falha de aterramento (mA)
  float temperature;     // temperatura interna do inversor (C)
  float temp2, temp3;    // temperaturas internas adicionais (IPM, boost) (C)
  float ipf;             // fator de potencia de saida
  float realOpPercent;   // percentual real de potencia de saida (%)
  uint16_t faultMaincode;  // codigo principal de falha (0 = sem falha)
  uint16_t warnMaincode;   // codigo principal de aviso (0 = sem aviso)

  // --- Grupo 4: sensores do Edge 2 (v0.13.0), via ADS1115 (sensores.h) ----
  // NaN = sensor ausente/falho: o campo NAO e publicado (nunca vira zero).
  float gCel, gCelMax, gCelMin;  // irradiancia no plano, HT304N (W/m2): media/max/min do ciclo
  float tMod, tAmb, tCel;        // temperatura do modulo, ambiente e da celula (C)
  float sSens;                   // estado dos sensores (bitmask, ver sensores.h)
  float calVer;                  // versao das constantes de calibracao
  bool sensorOnly;               // true = registro so de sensores (inversor sem resposta)
};

// Marca os campos dos sensores como ausentes (NaN). Chamar antes de preencher.
inline void inverterClearSensors(InverterReading &r) {
  r.gCel = r.gCelMax = r.gCelMin = NAN;
  r.tMod = r.tAmb = r.tCel = NAN;
  r.sSens = 0; r.calVer = 0; r.sensorOnly = false;
}

// Le todos os campos acima em UM UNICO pedido Modbus (registradores
// 3000-3109). Chamar no maximo a cada alguns segundos (o modulo modbus ja
// impõe um intervalo minimo de seguranca).
InverterReading inverterRead(uint8_t slaveId = 1);

// Formata a leitura como uma linha CSV, na MESMA ordem de INVERTER_CSV_HEADER.
String inverterToCsv(const InverterReading &r);

// Cabecalho correspondente ao formato acima (grava-se uma vez por arquivo).
extern const char *INVERTER_CSV_HEADER;

// Quantidade de campos numericos em InverterReading (usado pelo modulo de
// nuvem para dimensionar o array de campos a enviar).
constexpr int INVERTER_FIELD_COUNT = 50;  // 42 do inversor + 8 dos sensores (v0.13.0)

// Nome (variavel na nuvem) e unidade de cada um dos INVERTER_FIELD_COUNT campos,
// na MESMA ordem de INVERTER_CSV_HEADER e de inverterToValues().
struct InverterFieldInfo {
  const char *name;
  const char *unit;  // nullptr = sem unidade
};
extern const InverterFieldInfo INVERTER_FIELDS[INVERTER_FIELD_COUNT];

// Copia a leitura para um vetor de floats, na ordem de INVERTER_FIELDS.
void inverterToValues(const InverterReading &r, float out[INVERTER_FIELD_COUNT]);

