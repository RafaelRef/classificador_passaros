#include "recorte.h"

#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "img_converters.h"

namespace {

// Um pixel só conta como mudado acima disto. Abaixo é ruído do sensor.
constexpr int LIMIAR_DIFERENCA = 24;

// Menos que isto mudou: não foi bicho, foi folha tremendo ou ruído.
constexpr float FRACAO_MINIMA = 0.004f;   // 0,4% do quadro

// Mais que isto mudou: a cena inteira virou (nuvem, luz acesa, câmera
// chacoalhando no vento). Recortar não ajuda — vai o quadro inteiro.
constexpr float FRACAO_MAXIMA = 0.45f;

// Folga em volta do bicho. Sem ela o recorte corta bico e cauda, que é
// justamente o que identifica a espécie.
constexpr float FOLGA = 0.45f;

// O recorte nunca sai menor que esta fração do quadro: um recorte minúsculo
// vira um punhado de pixels borrados depois que o iNaturalist redimensiona.
constexpr float LADO_MINIMO = 0.30f;

// RGB565 -> brilho aproximado, usando só o verde.
//
// Usar só o verde não é preguiça: ele tem 6 bits (os outros têm 5) e carrega
// a maior parte da luminância. E, principalmente, se a ordem dos bytes do
// decodificador não for a que eu espero, o valor sai "errado" — mas sai errado
// IGUAL nos dois quadros, e a diferença entre eles continua certa. Para achar
// movimento isso basta; é por isso que o recorte de verdade, mais abaixo, usa
// RGB888, onde trocar canal estragaria a cor do pássaro.
inline int brilho(uint16_t p) { return ((p >> 5) & 0x3F) << 2; }

}  // namespace

recorte::Caixa recorte::acharMovimento(const uint8_t* jpgA, size_t tamA,
                                       const uint8_t* jpgB, size_t tamB,
                                       int largura, int altura) {
  Caixa caixa;

  // Decodifica reduzido 8x: é barato, e de quebra a média dos blocos engole o
  // ruído de compressão do JPEG, que senão apareceria como "movimento" em toda
  // área cheia de textura (folhagem, tijolo).
  const int lp = largura / 8, ap = altura / 8;
  if (lp < 8 || ap < 8) return caixa;

  const size_t bytes = (size_t)lp * ap * 2;
  uint16_t* a = (uint16_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
  uint16_t* b = (uint16_t*)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
  if (!a || !b) {
    free(a); free(b);
    Serial.println("[recorte] sem memória pra comparar os quadros");
    return caixa;
  }

  if (!jpg2rgb565(jpgA, tamA, (uint8_t*)a, JPG_SCALE_8X) ||
      !jpg2rgb565(jpgB, tamB, (uint8_t*)b, JPG_SCALE_8X)) {
    free(a); free(b);
    Serial.println("[recorte] não consegui decodificar os quadros");
    return caixa;
  }

  int x0 = lp, y0 = ap, x1 = -1, y1 = -1, mudados = 0;
  for (int y = 0; y < ap; y++) {
    for (int x = 0; x < lp; x++) {
      const int i = y * lp + x;
      if (abs(brilho(a[i]) - brilho(b[i])) < LIMIAR_DIFERENCA) continue;
      mudados++;
      if (x < x0) x0 = x;
      if (x > x1) x1 = x;
      if (y < y0) y0 = y;
      if (y > y1) y1 = y;
    }
  }
  free(a); free(b);

  const int total = lp * ap;
  caixa.pixelsMudados = mudados;
  if (x1 < 0 || mudados < total * FRACAO_MINIMA) {
    Serial.printf("[recorte] quase nada mudou (%d de %d), mando o quadro inteiro\n",
                  mudados, total);
    return caixa;
  }
  if (mudados > total * FRACAO_MAXIMA) {
    Serial.printf("[recorte] a cena inteira mudou (%d de %d) — luz ou câmera balançando\n",
                  mudados, total);
    return caixa;
  }

  // Volta pra escala do quadro original.
  int X0 = x0 * 8, X1 = (x1 + 1) * 8;
  int Y0 = y0 * 8, Y1 = (y1 + 1) * 8;

  const int fx = (int)((X1 - X0) * FOLGA), fy = (int)((Y1 - Y0) * FOLGA);
  X0 -= fx; X1 += fx; Y0 -= fy; Y1 += fy;

  const int ladoMinL = (int)(largura * LADO_MINIMO);
  const int ladoMinA = (int)(altura * LADO_MINIMO);
  if (X1 - X0 < ladoMinL) {
    const int c = (X0 + X1) / 2;
    X0 = c - ladoMinL / 2; X1 = c + ladoMinL / 2;
  }
  if (Y1 - Y0 < ladoMinA) {
    const int c = (Y0 + Y1) / 2;
    Y0 = c - ladoMinA / 2; Y1 = c + ladoMinA / 2;
  }

  // Empurra pra dentro do quadro em vez de simplesmente cortar, pra não
  // encolher o recorte quando o bicho está encostado na borda.
  if (X0 < 0) { X1 -= X0; X0 = 0; }
  if (Y0 < 0) { Y1 -= Y0; Y0 = 0; }
  if (X1 > largura) { X0 -= (X1 - largura); X1 = largura; }
  if (Y1 > altura)  { Y0 -= (Y1 - altura);  Y1 = altura; }
  if (X0 < 0) X0 = 0;
  if (Y0 < 0) Y0 = 0;

  // JPEG trabalha em blocos de 8x8; alinhar evita sujeira na borda do recorte.
  caixa.x = X0 & ~7;
  caixa.y = Y0 & ~7;
  caixa.w = (X1 - caixa.x) & ~7;
  caixa.h = (Y1 - caixa.y) & ~7;
  caixa.valida = caixa.w >= 64 && caixa.h >= 64;
  return caixa;
}

bool recorte::recortar(const uint8_t* jpg, size_t tam, int largura, int altura,
                       const Caixa& caixa, uint8_t** saida, size_t* tamSaida) {
  *saida = nullptr;
  *tamSaida = 0;
  if (!caixa.valida) return false;

  // RGB888 (e não RGB565) de propósito: aqui a cor vai parar na foto que o
  // iNaturalist analisa, e trocar canal transformaria um pássaro vermelho num
  // azul.
  const size_t bytesQuadro = (size_t)largura * altura * 3;
  uint8_t* quadro = (uint8_t*)heap_caps_malloc(bytesQuadro, MALLOC_CAP_SPIRAM);
  if (!quadro) {
    Serial.printf("[recorte] sem PSRAM pra %u bytes, mando o quadro inteiro\n",
                  (unsigned)bytesQuadro);
    return false;
  }
  if (!fmt2rgb888(jpg, tam, PIXFORMAT_JPEG, quadro)) {
    free(quadro);
    Serial.println("[recorte] falhei ao abrir o quadro pra recortar");
    return false;
  }

  const size_t bytesCorte = (size_t)caixa.w * caixa.h * 3;
  uint8_t* corte = (uint8_t*)heap_caps_malloc(bytesCorte, MALLOC_CAP_SPIRAM);
  if (!corte) {
    free(quadro);
    Serial.println("[recorte] sem PSRAM pro recorte, mando o quadro inteiro");
    return false;
  }
  for (int y = 0; y < caixa.h; y++) {
    memcpy(corte + (size_t)y * caixa.w * 3,
           quadro + ((size_t)(caixa.y + y) * largura + caixa.x) * 3,
           (size_t)caixa.w * 3);
  }
  free(quadro);

  // Qualidade alta no recorte: ele é pequeno, então cabe folgado, e é a única
  // imagem que o iNaturalist vai ver.
  const bool ok = fmt2jpg(corte, bytesCorte, caixa.w, caixa.h,
                          PIXFORMAT_RGB888, 90, saida, tamSaida);
  free(corte);
  if (!ok) Serial.println("[recorte] falhei ao recomprimir o recorte");
  return ok;
}
