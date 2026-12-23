// =============================================================================
// modbus.cpp  -  Implementacao do cliente Modbus RTU
// =============================================================================
#include "modbus.h"

// Pinos e configuracao: OS MESMOS confirmados nos testes preliminares do
// projeto (documento de validacao RS-485). Nao alterar sem nova evidencia.
static const uint32_t RS485_BAUD = 9600;
static const int RS485_RX_PIN = 40;
static const int RS485_TX_PIN = 39;

// Codigo da funcao Modbus usada pelo protocolo Growatt para os dados de
// medicao ("input registers").
static const uint8_t FUNCTION_READ_INPUT_REGISTERS = 0x04;

// Tempo maximo esperando a resposta do inversor.
static const uint32_t RESPONSE_TIMEOUT_MS = 1000;

// O datasheet do protocolo Growatt recomenda pelo menos 850 ms entre um
// pedido e o proximo (o inversor precisa de tempo para processar). Usamos
// 1000 ms de folga. Isto evita sobrecarregar o inversor com pedidos rapidos
// demais, o que poderia fazer ele parar de responder.
static const uint32_t MIN_INTERVAL_BETWEEN_REQUESTS_MS = 1000;
static uint32_t lastRequestTime = 0;

const char *modbusResultName(ModbusResult r) {
  switch (r) {
    case ModbusResult::OK:               return "OK";
    case ModbusResult::TIMEOUT:          return "TIMEOUT";
    case ModbusResult::CRC_ERROR:        return "CRC_ERROR";
    case ModbusResult::BAD_RESPONSE:     return "BAD_RESPONSE";
    case ModbusResult::EXCEPTION_ERROR:  return "EXCEPTION_ERROR";
    default:                             return "?";
  }
}

void modbusInit() {
  // RX=GPIO40, TX=GPIO39: mesma ordem usada no teste preliminar do projeto
  // (a funcao begin() do ESP32 espera RX antes de TX).
  Serial1.begin(RS485_BAUD, SERIAL_8N1, RS485_RX_PIN, RS485_TX_PIN);
  Serial.println("[modbus] Serial1 iniciada (9600 8N1, RX=40 TX=39)");
}

// -----------------------------------------------------------------------------
// CRC-16 do Modbus. Todo quadro Modbus RTU termina com um checksum de 2 bytes
// calculado com este algoritmo especifico (nao e o CRC-16 "generico"). O
// mesmo calculo e usado tanto para montar o pedido quanto para conferir a
// resposta: se o resultado nao bater, os dados vieram corrompidos (ruido
// eletrico na linha RS-485, cabo mal conectado, etc.) e devem ser descartados.
// -----------------------------------------------------------------------------
static uint16_t crc16Modbus(const uint8_t *data, size_t length) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < length; i++) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; bit++) {
      if (crc & 0x0001) {
        crc >>= 1;
        crc ^= 0xA001;
      } else {
        crc >>= 1;
      }
    }
  }
  return crc;
}

ModbusResult modbusReadInputRegisters(uint8_t slaveId, uint16_t startAddress,
                                       uint16_t count, uint16_t *registers) {
  // Limite do proprio protocolo Modbus: um pedido nunca pode pedir mais que
  // 125 registradores de uma vez.
  if (count == 0 || count > 125) return ModbusResult::BAD_RESPONSE;

  // Respeita o intervalo minimo entre pedidos (ver comentario acima).
  uint32_t elapsed = millis() - lastRequestTime;
  if (elapsed < MIN_INTERVAL_BETWEEN_REQUESTS_MS) {
    delay(MIN_INTERVAL_BETWEEN_REQUESTS_MS - elapsed);
  }

  // ---- Monta o pedido -----------------------------------------------------
  // Formato do pedido (8 bytes): endereco do escravo, funcao, endereco
  // inicial (2 bytes), quantidade (2 bytes), CRC (2 bytes).
  uint8_t request[8];
  request[0] = slaveId;
  request[1] = FUNCTION_READ_INPUT_REGISTERS;
  request[2] = (startAddress >> 8) & 0xFF;  // Modbus transmite big-endian
  request[3] = startAddress & 0xFF;
  request[4] = (count >> 8) & 0xFF;
  request[5] = count & 0xFF;
  uint16_t reqCrc = crc16Modbus(request, 6);
  // O CRC do Modbus e transmitido com o byte MENOS significativo primeiro
  // (unica parte do protocolo que nao e big-endian).
  request[6] = reqCrc & 0xFF;
  request[7] = (reqCrc >> 8) & 0xFF;

  // Limpa qualquer lixo que possa ter ficado no buffer de recepcao antes de
  // enviar, para nao confundir com a resposta atual.
  while (Serial1.available()) Serial1.read();

  Serial1.write(request, sizeof(request));
  Serial1.flush();  // espera os bytes saírem de fato pela UART antes de continuar
  lastRequestTime = millis();

  // ---- Espera e le a resposta ----------------------------------------------
  // Tamanho esperado da resposta: endereco(1) + funcao(1) + numero de
  // bytes(1) + dados(2 por registrador) + CRC(2).
  const size_t expectedLen = 5 + (size_t)count * 2;
  uint8_t response[3 + 125 * 2 + 2];  // maior resposta possivel (125 regs)

  size_t received = 0;
  uint32_t start = millis();
  while (millis() - start < RESPONSE_TIMEOUT_MS && received < expectedLen) {
    if (Serial1.available()) {
      response[received++] = Serial1.read();
    }
  }

  if (received == 0) return ModbusResult::TIMEOUT;

  // Resposta de excecao Modbus: o bit mais alto da funcao vem ligado
  // (0x84 em vez de 0x04) e o terceiro byte e o codigo do erro.
  if (received >= 3 && response[1] == (FUNCTION_READ_INPUT_REGISTERS | 0x80)) {
    Serial.printf("[modbus] inversor respondeu com excecao, codigo %u\n",
                  (unsigned)response[2]);
    return ModbusResult::EXCEPTION_ERROR;
  }

  if (received < expectedLen) {
    Serial.printf("[modbus] resposta incompleta: %u de %u bytes esperados\n",
                  (unsigned)received, (unsigned)expectedLen);
    return ModbusResult::BAD_RESPONSE;
  }

  // ---- Confere a resposta ---------------------------------------------------
  if (response[0] != slaveId || response[1] != FUNCTION_READ_INPUT_REGISTERS) {
    return ModbusResult::BAD_RESPONSE;
  }
  uint8_t byteCount = response[2];
  if (byteCount != count * 2) return ModbusResult::BAD_RESPONSE;

  uint16_t receivedCrc = response[expectedLen - 2] | (response[expectedLen - 1] << 8);
  uint16_t calcCrc = crc16Modbus(response, expectedLen - 2);
  if (receivedCrc != calcCrc) return ModbusResult::CRC_ERROR;

  // ---- Extrai os valores ------------------------------------------------
  for (uint16_t i = 0; i < count; i++) {
    uint8_t hi = response[3 + i * 2];
    uint8_t lo = response[3 + i * 2 + 1];
    registers[i] = ((uint16_t)hi << 8) | lo;
  }
  return ModbusResult::OK;
}
