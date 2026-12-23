// =============================================================================
// ota_updater.h  -  Atualizacao remota do firmware (OTA) via GitHub
// =============================================================================
// COMO FUNCIONA (resumo)
//   1. A PLACA consulta o repositorio privado no GitHub (ela inicia a conexao,
//      por isso funciona atras do roteador do local, sem abrir portas).
//   2. Le o arquivo version.json e compara a versao publicada com a que esta
//      rodando.
//   3. Se a publicada for MAIOR, baixa o firmware.bin, confere o tamanho e o
//      SHA-256 e so entao grava na particao "de reserva" e reinicia nela.
//   Se qualquer conferencia falhar, nada e gravado e a placa segue como estava.
// =============================================================================
#pragma once
#include <Arduino.h>

// Cria a tarefa do OTA. Chamar no setup(), depois do Wi-Fi.
// A tarefa verifica sozinha depois de alguns segundos conectada e de tempos em
// tempos (ver OTA_AUTO_CHECK_INTERVAL_MS no .cpp), se o OTA estiver configurado.
void otaStart();

// Pede uma verificacao agora (usado pelos comandos do console).
//   install = false : so consulta e informa se ha versao nova;
//   install = true  : consulta e, se houver versao maior, instala.
// Nao bloqueia: o trabalho roda na tarefa do OTA e o resultado sai nos logs [ota].
void otaRequest(bool install);

// Imprime repositorio, se ha token salvo e a versao/particao em execucao.
void otaPrintStatus();
