#pragma once
#include <Arduino.h>

// Conta o que a placa viu, pra responder "/resumo" no grupo.
//
// As contas moram na memória que sobrevive ao deep sleep, e não no banco do
// dashboard, de propósito: em Juqueí não vai ter computador nenhum ligado, e um
// resumo que só funcionasse dentro de casa não serviria pra nada. O preço é que
// tirar da tomada zera tudo — aceitável, porque o Telegram continua sendo o
// histórico de verdade.
namespace resumo {

// Registra uma ave avistada. Chamar só quando o aviso foi mesmo enviado.
void registrar(int taxonId, const String& nomeComum);

// Monta o texto do resumo pra mandar no grupo.
String montar();

// Por que a placa fez (ou não fez) o que fez no último disparo.
//
// Existe porque de fora o comportamento parecia aleatório: ela às vezes manda
// foto e às vezes não, e os motivos — todos deliberados — só apareciam na
// serial, que ninguém lê de Juqueí. Decisão que não se explica vira
// desconfiança no aparelho.
enum class Motivo : uint8_t {
  NENHUMA = 0,
  ENVIADA,         // mandou a foto
  NAO_E_AVE,       // identificou com confiança algo que não é ave
  CEDO_DEMAIS,     // piso de segundos entre avisos quaisquer
  MESMA_ESPECIE,   // a mesma espécie avisou há pouco
  POUPANDO_COTA,   // intervalo mínimo entre consultas ao iNaturalist
  FALHOU_ENVIO,    // tentou mandar e não conseguiu
};

void registrarDecisao(Motivo m, const String& especie, float confianca);

// Monta o texto do "/status": o que ela viu, o que decidiu e por quê.
//
// Os freios entram por parâmetro em vez de a biblioteca ir buscá-los: eles são
// #define do main.cpp, e passá-los é o que mantém este módulo contando e
// narrando, sem conhecer as regras de quem decide.
String montarStatus(int segEntreAvisos, int segMesmaEspecie, int64_t ultimoAvisoEpoch);

}  // namespace resumo
