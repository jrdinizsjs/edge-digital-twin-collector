// =============================================================================
// cloud_pull.h  -  Busca os parametros sintonizados do gemio digital (Fase 4)
// =============================================================================
// PARA QUE SERVE
//   Fecha o lado "Nuvem -> Edge" do gemio digital bidirecional (Nivel B).
//   O Analysis da TagoIO (rodando na nuvem) ja calcula e grava, a cada
//   ciclo, uma estimativa sintonizada de rho(t) (sujidade/sombreamento) no
//   proprio dispositivo -- variavel "twin_rho_rls". Este modulo busca esse
//   valor periodicamente, usando a API HTTP normal da TagoIO (documentada e
//   estavel), e guarda na memoria da placa para consulta local.
//
// POR QUE HTTP E NAO MQTT
//   O TagoTiP (MQTT) tem um mecanismo de pedido (PULL), mas o formato exato
//   da RESPOSTA a um PULL nao esta documentado publicamente de forma clara
//   o suficiente para implementar com seguranca. Em vez de arriscar montar
//   um parser para um formato nao confirmado, usamos a API REST classica da
//   TagoIO (https://api.tago.io/data), que e bem documentada e ja
//   confirmada com um exemplo real funcionando.
// =============================================================================
#pragma once
#include <Arduino.h>

// Inicia a tarefa que busca os parametros periodicamente. Chamar no setup(),
// depois do Wi-Fi. O intervalo de busca vem da NVS (settings.h), ajustavel
// pelo console sem recompilar.
void cloudPullStart();

// Ultimo valor de rho(t) sintonizado que a nuvem calculou (RLS), ou NAN se
// ainda nao foi buscado com sucesso nenhuma vez.
float cloudPullGetRho();

// Ha quanto tempo (segundos) o valor acima foi buscado com sucesso pela
// ultima vez. Retorna um numero muito grande se nunca buscou.
uint32_t cloudPullSecondsSinceUpdate();

// Forca uma busca agora (usado pelo console para testes). Nao bloqueia: o
// resultado sai nos logs [twin].
void cloudPullRequestNow();
