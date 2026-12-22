// Acha o bicho dentro do quadro e recorta só ele.
//
// Por que isto existe: o iNaturalist reduz toda imagem que recebe pra uns
// 500x500 antes de analisar. Então o que decide o acerto não é quantos pixels
// a foto tem, e sim quanto do quadro o bicho ocupa. Um pássaro de 40 pixels
// perdido numa varanda inteira vira um borrão de 12 pixels depois da redução,
// e o serviço devolve "Ser Humano, 2%" — que é como ele diz "não vi nada".
//
// O pipeline em Python resolve isso com o YOLO: detecta o pássaro, recorta e
// manda só o recorte. A placa não tem como rodar YOLO, mas tem uma informação
// que o YOLO não usa: o PIR só disparou porque ALGO SE MEXEU. Então dá pra
// achar o bicho comparando dois quadros tirados com um intervalinho entre
// eles — o que mudou é ele.
//
// A vantagem sobre guardar um quadro de referência de ciclos anteriores é não
// sofrer com mudança de luz: entre dois quadros separados por 250 ms, nuvem,
// sombra e hora do dia são os mesmos.
#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

namespace recorte {

struct Caixa {
  int x = 0, y = 0, w = 0, h = 0;
  bool valida = false;
  int pixelsMudados = 0;
};

// Compara dois JPEGs do mesmo tamanho e devolve onde a imagem mudou.
// `largura` e `altura` são as do quadro original.
Caixa acharMovimento(const uint8_t* jpgA, size_t tamA,
                     const uint8_t* jpgB, size_t tamB,
                     int largura, int altura);

// Recorta `caixa` de um JPEG e devolve um JPEG novo. Quem chama é dono de
// *saida e precisa chamar free() nele. Devolve false sem alocar nada se não
// couber na memória ou se a decodificação falhar — nesse caso use o quadro
// inteiro, que é pior mas funciona.
bool recortar(const uint8_t* jpg, size_t tam, int largura, int altura,
              const Caixa& caixa, uint8_t** saida, size_t* tamSaida);

}  // namespace recorte
