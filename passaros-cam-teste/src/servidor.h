// Manda o avistamento pro site que guarda o histórico.
//
// A placa avisa pelo Telegram, que é ótimo pra saber na hora — e péssimo como
// arquivo: a foto some na rolagem e não dá pra perguntar "quantos sabiás
// vieram em janeiro". O site já existe e já sabe desenhar galeria, gráfico e
// contagem por espécie; só faltava a placa falar com ele.
//
// Isto roda DEPOIS do envio pro Telegram de propósito: o aviso no celular não
// deve esperar o arquivo.
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

namespace servidor {

// Devolve false se não houver URL configurada, se a rede falhar, ou se o site
// recusar. Nunca é fatal: perder o arquivo de um avistamento é chato, perder o
// aviso seria grave, e o aviso já foi.
bool enviar(const uint8_t* jpeg, size_t tamanho, const String& especie,
            const String& cientifico, float confianca);

}  // namespace servidor
