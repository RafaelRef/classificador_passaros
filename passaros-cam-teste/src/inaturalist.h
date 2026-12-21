#pragma once
#include <Arduino.h>

// Identifica a espécie mandando o JPEG pro iNaturalist, direto da placa.
// Espelha o src/identify.py: mesmo endpoint, mesmo Bearer, mesmo locale.
namespace inaturalist {

enum class Estado {
  OK,              // identificou alguma coisa
  TOKEN_EXPIRADO,  // HTTP 401 — precisa pedir token novo no Telegram
  SEM_TOKEN,       // nunca foi configurado
  FALHA_DE_REDE,   // não conectou, deu timeout, resposta ilegível
  SEM_RESULTADO,   // respondeu, mas sem nenhum palpite
};

struct Resultado {
  Estado estado = Estado::FALHA_DE_REDE;
  String nomeComum;        // "Bem-te-vi"
  String nomeCientifico;   // "Pitangus sulphuratus"
  String grupo;            // iconic_taxon_name: "Aves", "Mammalia", "Insecta"...
  float confianca = 0.0f;  // 0..1
  int32_t taxonId = 0;

  // O iNaturalist responde com o grupo do bicho, então ele mesmo serve de
  // filtro: o PIR dispara com vento, gato e gente, e sem isso tudo isso
  // viraria mensagem no Telegram.
  bool ehAve() const { return grupo == "Aves"; }
};

// Manda a foto e espera o palpite. O token sai do token_store.
Resultado identificar(const uint8_t* jpeg, size_t tamanho);

}  // namespace inaturalist
