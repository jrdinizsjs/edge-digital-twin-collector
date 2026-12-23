// sensores.h - Edge 2: celula de referencia HT304N + 2 NTC via ADS1115
// Modulo independente: nao chama Wire.begin() (o firmware ja inicia o I2C do RTC).
#pragma once
#include <Arduino.h>
#include <Wire.h>

// ---------------------------------------------------------------- Configuracao
struct SensoresCfg {
  uint8_t  endCel   = 0x48;     // ADS1115 da celula (ADDR -> GND)
  uint8_t  endNtc   = 0x48;     // igual a endCel = UM chip so; 0x49 = segundo chip (ADDR -> VDD)
  float    vSup     = 3.300f;   // tensao que alimenta os divisores NTC (medir com multimetro).
                                // Usada so no modo de um chip; com dois chips e medida em AIN2.
  float    rFixo    = 47000.0f; // resistor fixo do divisor (ohm)
  float    sMvKwm2  = 25.05f;   // sensibilidade MULTI da etiqueta (mV por kW/m2)
  float    alfa     = 0.0005f;  // 0,05 %/grau C
  float    vOffMv   = 0.0f;     // offset no escuro (mV); medir com a celula coberta
  float    ntcR0[2] = {47000.0f, 47000.0f};  // R a 25 C de cada NTC (calibrar)
  float    ntcB[2]  = {3950.0f,  3950.0f};   // B de cada NTC (calibrar; 3950 e provisorio)
  uint16_t calVer   = 1;        // versao do conjunto de constantes
};

// bits de s_sens
enum : uint8_t {
  SS_ADS_CEL = 1 << 0, SS_ADS_NTC = 1 << 1, SS_CELULA = 1 << 2,
  SS_NTC1    = 1 << 3, SS_NTC2    = 1 << 4
};

// leitura instantanea
struct SensoresInst {
  bool  gOk = false, t1Ok = false, t2Ok = false;
  float vMv = NAN;      // tensao bruta da celula (mV)
  float g   = NAN;      // W/m2
  float tMod = NAN, tAmb = NAN;   // graus C
  uint8_t sSens = 0;
};

// agregado de 1 minuto (campos ausentes ficam NAN: nao publicar)
struct SensoresMinuto {
  float gMed = NAN, gMin = NAN, gMax = NAN;
  float tMod = NAN, tAmb = NAN, tCel = NAN;
  uint8_t sSens = 0;
  uint16_t calVer = 0;
  uint16_t nG = 0;      // amostras de G no minuto
};

// ---------------------------------------------------------------- API
// mutexI2C: handle FreeRTOS (SemaphoreHandle_t) ou nullptr se nao houver outro usuario do Wire.
void sensoresInicia(TwoWire &w, const SensoresCfg &cfg, void *mutexI2C = nullptr);

// cria a tarefa de leitura (celula a cada 1 s, NTC a cada 5 s). Prioridade baixa.
void sensoresIniciaTarefa(uint8_t prioridade = 1, uint32_t pilha = 4096);

// ultima leitura instantanea
SensoresInst sensoresUltima();

// entrega o agregado acumulado desde a ultima chamada e zera os acumuladores.
// Chame uma vez por minuto, no ponto do firmware que monta a telemetria.
SensoresMinuto sensoresMinuto();

// offset noturno automatico: chame com noite=true quando o RTC indicar noite.
void sensoresNoite(bool noite);

// leituras sincronas (uso em teste de bancada, sem tarefa)
void sensoresAmostra(SensoresInst &o, bool lerNtc);
