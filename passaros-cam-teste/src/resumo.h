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

}  // namespace resumo
