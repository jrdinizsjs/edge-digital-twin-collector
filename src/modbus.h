// =============================================================================
// modbus.h  -  Cliente Modbus RTU para o inversor Growatt (via RS-485)
// =============================================================================
// PARA QUE SERVE
//   O inversor fotovoltaico fala o protocolo Modbus RTU pela interface
//   RS-485. Este modulo monta o pedido, envia pela UART, espera a resposta,
//   confere o checksum (CRC) e devolve os valores lidos.
//
// INTERFACE: RS-485 embarcada na placa, configuracao ja confirmada nos testes
//   preliminares do projeto: Serial1, 9600 8N1, RX=GPIO40, TX=GPIO39. O
//   transceptor da placa nao tem pino de direcao (DE/RE) separado -- ele
//   alterna sozinho entre transmitir e receber.
//
// PROTOCOLO: Modbus RTU, funcao 0x04 (leitura de "input registers"), que e
//   a funcao usada pelo protocolo Growatt (AppNote WIT-Modbus-RTU-Protocol-II)
//   para os dados de medicao (tensao, corrente, potencia, energia etc.).
// =============================================================================
#pragma once
#include <Arduino.h>

// Resultado de uma leitura Modbus.
enum class ModbusResult {
  OK,               // sucesso, os dados em "registers" sao validos
  TIMEOUT,          // nenhuma resposta chegou (inversor desligado a noite, por ex.)
  CRC_ERROR,        // resposta chegou, mas o checksum nao confere (ruido na linha)
  BAD_RESPONSE,     // resposta chegou, mas em formato inesperado
  EXCEPTION_ERROR   // o inversor respondeu com um codigo de erro Modbus
};

// Converte o resultado em texto, para os logs.
const char *modbusResultName(ModbusResult r);

// Inicializa a UART usada pelo RS-485 (Serial1, pinos e velocidade ja
// confirmados no projeto). Chamar uma vez no setup().
void modbusInit();

// Le "count" registradores de 16 bits a partir de "startAddress", do
// dispositivo com o endereco Modbus "slaveId" (o inversor usa 1 por padrao).
// Os valores lidos (ainda crus, sem escala aplicada) vao para "registers",
// que precisa ter espaco para pelo menos "count" posicoes.
// Maximo de 125 registradores por pedido (limite do protocolo Modbus).
ModbusResult modbusReadInputRegisters(uint8_t slaveId, uint16_t startAddress,
                                       uint16_t count, uint16_t *registers);
