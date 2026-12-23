// =============================================================================
// console.h  -  Console de configuracao pela porta serial
// =============================================================================
// O QUE FAZ
//   Permite digitar comandos no monitor serial (VS Code) para configurar a
//   placa sem mexer no codigo: cadastrar redes Wi-Fi, ver o estado, reiniciar.
//   Mais tarde tambem guardara o token do GitHub para o OTA.
// =============================================================================
#pragma once

// Chamar em todo loop(). Nao bloqueia: le so o que ja chegou pela serial.
void consolePoll();
