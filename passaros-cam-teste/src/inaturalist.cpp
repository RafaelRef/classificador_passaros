#include "inaturalist.h"
#include "token_store.h"

#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <WiFiClientSecure.h>

namespace {

const char* HOST = "api.inaturalist.org";
const uint16_t PORTA = 443;
const char* CAMINHO = "/v1/computervision/score_image";

// Mesma escolha do telegram.cpp: o tráfego vai criptografado, mas a cadeia do
// certificado não é validada. Ver o comentário longo lá pro porquê.
bool conectar(WiFiClientSecure& cliente) {
  cliente.setInsecure();
  cliente.setTimeout(20000);
  if (!cliente.connect(HOST, PORTA)) {
    Serial.println("[inat] nao consegui conectar em api.inaturalist.org");
    return false;
  }
  return true;
}

// Lê a linha de status ("HTTP/1.1 401 Unauthorized") e devolve só o número.
// Precisa ser separado do corpo porque 401 é tratado diferente de erro de rede.
int lerStatus(WiFiClientSecure& cliente) {
  String linha = cliente.readStringUntil('\n');
  int primeiroEspaco = linha.indexOf(' ');
  if (primeiroEspaco < 0) return -1;
  return linha.substring(primeiroEspaco + 1, primeiroEspaco + 4).toInt();
}

// Lê o corpo da resposta num buffer da PSRAM.
//
// Aqui morava um bug traiçoeiro. Isto montava uma String, e a resposta do
// iNaturalist tem uns 130 KB. A String do Arduino vive na RAM interna, onde
// sobram pouco mais de 180 KB, e pra crescer ela precisa alocar o DOBRO do
// tamanho atual em bloco contíguo. Ao chegar nos 90 KB o pedido de 180 KB
// falhava — e o operador += do Arduino não reclama quando isso acontece: ele
// simplesmente para de concatenar, em silêncio.
//
// O sintoma era um JSON cortado em exatos 90486 bytes, duas vezes seguidas, e
// um "IncompleteInput" que parecia erro de rede e não era. Diagnosticado só
// depois que passei a registrar o código HTTP e o tamanho da resposta: HTTP
// 200 com o mesmo número de bytes nas duas tentativas não é rede, é limite
// nosso. A placa tem 3,9 MB de PSRAM parados ao lado.
//
// Quem chama é dono do buffer e precisa chamar free() nele.
char* lerCorpoPsram(WiFiClientSecure& cliente, uint32_t timeoutMs, size_t* tamanho) {
  *tamanho = 0;
  uint32_t limite = millis() + timeoutMs;
  bool chunked = false;

  while (millis() < limite) {
    String linha = cliente.readStringUntil('\n');
    String l = linha; l.trim();
    if (l.length() == 0) break;                 // fim dos cabeçalhos
    l.toLowerCase();
    if (l.startsWith("transfer-encoding:") && l.indexOf("chunked") >= 0) chunked = true;
    if (!cliente.connected() && !cliente.available()) break;
  }

  size_t capacidade = 32 * 1024;
  char* buf = (char*)heap_caps_malloc(capacidade, MALLOC_CAP_SPIRAM);
  if (!buf) {
    Serial.println("[inat] sem PSRAM pra guardar a resposta");
    return nullptr;
  }
  size_t usado = 0;

  while (millis() < limite) {
    bool leuAlgo = false;
    while (cliente.available()) {
      if (usado + 1 >= capacidade) {
        const size_t nova = capacidade * 2;
        if (nova > 1024 * 1024) {               // teto de sanidade
          Serial.println("[inat] resposta grande demais, cortando");
          goto fim;
        }
        char* maior = (char*)heap_caps_realloc(buf, nova, MALLOC_CAP_SPIRAM);
        if (!maior) {
          Serial.println("[inat] não consegui crescer o buffer");
          goto fim;
        }
        buf = maior;
        capacidade = nova;
      }
      buf[usado++] = (char)cliente.read();
      leuAlgo = true;
    }
    // Só para quando a conexão fechou E o buffer esvaziou: parar antes disso
    // trunca a resposta.
    if (!cliente.connected() && !cliente.available()) break;
    if (!leuAlgo) delay(5);
  }

fim:
  buf[usado] = '\0';

  // Desfaz o "chunked transfer encoding" no próprio buffer: cada pedaço vem
  // precedido do seu tamanho em hexadecimal, e esses números no meio do JSON
  // quebram o parser.
  if (chunked) {
    size_t leitura = 0, escrita = 0;
    while (leitura < usado) {
      size_t fimLinha = leitura;
      while (fimLinha < usado && buf[fimLinha] != '\n') fimLinha++;
      if (fimLinha >= usado) break;
      buf[fimLinha] = '\0';
      const long pedaco = strtol(buf + leitura, nullptr, 16);
      buf[fimLinha] = '\n';
      if (pedaco <= 0) break;                   // pedaço 0 = fim
      leitura = fimLinha + 1;
      size_t quanto = (size_t)pedaco;
      if (leitura + quanto > usado) quanto = usado - leitura;
      memmove(buf + escrita, buf + leitura, quanto);
      escrita += quanto;
      leitura += quanto + 2;                    // pula o CRLF do fim do pedaço
    }
    if (escrita > 0) {
      usado = escrita;
      buf[usado] = '\0';
    }
  }

  *tamanho = usado;
  return buf;
}

}  // namespace

namespace inaturalist {

Resultado identificar(const uint8_t* jpeg, size_t tamanho) {
  const uint32_t comecou = millis();
  Resultado r;

  const String token = token_store::ler();
  if (token.isEmpty()) {
    r.estado = Estado::SEM_TOKEN;
    return r;
  }
  if (jpeg == nullptr || tamanho == 0) {
    r.estado = Estado::FALHA_DE_REDE;
    return r;
  }

  WiFiClientSecure cliente;
  if (!conectar(cliente)) {
    r.estado = Estado::FALHA_DE_REDE;
    return r;
  }

  const String limite = "----passaros" + String(millis());

  String cabeca;
  cabeca += "--" + limite + "\r\n";
  cabeca += "Content-Disposition: form-data; name=\"locale\"\r\n\r\n";
  cabeca += "pt-BR\r\n";

#if defined(LATITUDE) && defined(LONGITUDE)
  // Dizer ONDE a foto foi tirada muda duas coisas de uma vez.
  //
  // Sem isto, o serviço compara a foto contra o mundo inteiro — e no primeiro
  // acerto do projeto ele respondeu "Azulão-oriental", um pássaro
  // norte-americano que não ocorre no litoral de São Paulo. Com as
  // coordenadas, espécies que de fato vivem aqui passam na frente.
  //
  // E a lista de candidatos encolhe, o que importa porque aquela resposta
  // tinha 141 KB e levou 8,6 dos ~18 segundos do ciclo inteiro: metade do
  // tempo era download de palpites de outros continentes.
  cabeca += "--" + limite + "\r\n";
  cabeca += "Content-Disposition: form-data; name=\"lat\"\r\n\r\n";
  cabeca += String(LATITUDE, 5) + "\r\n";
  cabeca += "--" + limite + "\r\n";
  cabeca += "Content-Disposition: form-data; name=\"lng\"\r\n\r\n";
  cabeca += String(LONGITUDE, 5) + "\r\n";
#endif

  cabeca += "--" + limite + "\r\n";
  cabeca += "Content-Disposition: form-data; name=\"image\"; filename=\"frame.jpg\"\r\n";
  cabeca += "Content-Type: image/jpeg\r\n\r\n";
  const String rabo = "\r\n--" + limite + "--\r\n";

  const size_t total = cabeca.length() + tamanho + rabo.length();

  cliente.printf("POST %s HTTP/1.1\r\n", CAMINHO);
  cliente.printf("Host: %s\r\n", HOST);
  cliente.printf("Authorization: Bearer %s\r\n", token.c_str());
  cliente.printf("Content-Type: multipart/form-data; boundary=%s\r\n", limite.c_str());
  cliente.printf("Content-Length: %u\r\n", total);
  cliente.print("Connection: close\r\n\r\n");
  cliente.print(cabeca);

  const size_t PEDACO = 1024;
  for (size_t enviados = 0; enviados < tamanho; enviados += PEDACO) {
    size_t n = min(PEDACO, tamanho - enviados);
    if (cliente.write(jpeg + enviados, n) != n) {
      Serial.println("[inat] conexao caiu no meio do envio da imagem");
      cliente.stop();
      r.estado = Estado::FALHA_DE_REDE;
      return r;
    }
  }
  cliente.print(rabo);

  const int status = lerStatus(cliente);
  if (status == 401) {
    cliente.stop();
    // Some com o token morto pra não insistir nele a cada pássaro.
    token_store::limpar();
    r.estado = Estado::TOKEN_EXPIRADO;
    return r;
  }
  if (status < 200 || status >= 300) {
    Serial.printf("[inat] a API respondeu HTTP %d\n", status);
    cliente.stop();
    r.estado = Estado::FALHA_DE_REDE;
    return r;
  }

  size_t corpoTam = 0;
  char* corpo = lerCorpoPsram(cliente, 25000, &corpoTam);
  cliente.stop();
  Serial.printf("[inat] HTTP %d, resposta de %u bytes em %lums\n", status,
                (unsigned)corpoTam, (unsigned long)(millis() - comecou));
  if (!corpo) {
    r.estado = Estado::FALHA_DE_REDE;
    return r;
  }

  // Só o primeiro palpite interessa, e só alguns campos dele.
  JsonDocument filtro;
  JsonObject ftaxon = filtro["results"][0].to<JsonObject>();
  ftaxon["combined_score"] = true;
  ftaxon["taxon"]["name"] = true;
  ftaxon["taxon"]["preferred_common_name"] = true;
  ftaxon["taxon"]["iconic_taxon_name"] = true;
  ftaxon["taxon"]["id"] = true;

  JsonDocument doc;
  DeserializationError erro =
      deserializeJson(doc, corpo, corpoTam, DeserializationOption::Filter(filtro));
  free(corpo);
  if (erro) {
    Serial.printf("[inat] JSON da resposta veio quebrado: %s\n", erro.c_str());
    r.estado = Estado::FALHA_DE_REDE;
    return r;
  }

  JsonArray resultados = doc["results"].as<JsonArray>();
  if (resultados.isNull() || resultados.size() == 0) {
    // Não é erro: o serviço recebeu a imagem, olhou e preferiu não chutar.
    // Quase sempre quer dizer que não havia bicho reconhecível no quadro —
    // escuro demais, longe demais, ou sem assunto nenhum.
    Serial.println("[inat] a imagem chegou, mas nenhum táxon foi sugerido");
    r.estado = Estado::SEM_RESULTADO;
    return r;
  }

  JsonObject topo = resultados[0];
  JsonObject taxon = topo["taxon"];

  const char* comum = taxon["preferred_common_name"];
  const char* cientifico = taxon["name"];
  const char* iconico = taxon["iconic_taxon_name"];

  r.nomeComum = comum ? comum : (cientifico ? cientifico : "?");
  r.nomeCientifico = cientifico ? cientifico : "";
  r.grupo = iconico ? iconico : "";
  r.taxonId = taxon["id"] | 0;
  // O combined_score vem de 0 a 100; o resto do projeto trabalha de 0 a 1.
  r.confianca = (float)(topo["combined_score"] | 0.0) / 100.0f;
  r.estado = Estado::OK;
  return r;
}

}  // namespace inaturalist
