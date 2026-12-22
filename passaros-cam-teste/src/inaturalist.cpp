#include "inaturalist.h"
#include "token_store.h"

#include <ArduinoJson.h>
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

// Desfaz o "chunked transfer encoding": a resposta vem em pedaços, cada um
// precedido do seu tamanho em hexadecimal. Sem desfazer, esses números entram
// no meio do JSON e o parser quebra.
String desfazerChunked(const String& bruto) {
  String saida;
  int i = 0;
  while (i < (int)bruto.length()) {
    int fimLinha = bruto.indexOf('\n', i);
    if (fimLinha < 0) break;
    String cabeca = bruto.substring(i, fimLinha);
    cabeca.trim();
    int ponto = cabeca.indexOf(';');          // extensões de chunk, raras
    if (ponto >= 0) cabeca = cabeca.substring(0, ponto);
    long tamanho = strtol(cabeca.c_str(), nullptr, 16);
    if (tamanho <= 0) break;                  // chunk 0 = fim
    i = fimLinha + 1;
    if (i + tamanho > (int)bruto.length()) tamanho = bruto.length() - i;
    saida += bruto.substring(i, i + tamanho);
    i += tamanho + 2;                         // pula o CRLF do fim do chunk
  }
  return saida.length() ? saida : bruto;
}

String lerCorpo(WiFiClientSecure& cliente, uint32_t timeoutMs) {
  uint32_t limite = millis() + timeoutMs;
  bool chunked = false;

  // Cabeçalhos terminam na primeira linha em branco.
  while (millis() < limite) {
    String linha = cliente.readStringUntil('\n');
    String l = linha; l.trim();
    if (l.length() == 0) break;
    l.toLowerCase();
    if (l.startsWith("transfer-encoding:") && l.indexOf("chunked") >= 0) chunked = true;
    if (!cliente.connected() && !cliente.available()) break;
  }

  // Só para quando a conexão fechou E o buffer esvaziou. A versão anterior
  // parava assim que connected() virava false, mesmo com bytes ainda no
  // buffer — era isso que truncava a resposta do iNaturalist e virava
  // "JSON da resposta veio quebrado: IncompleteInput".
  String corpo;
  while (millis() < limite) {
    bool leuAlgo = false;
    while (cliente.available()) {
      corpo += (char)cliente.read();
      leuAlgo = true;
    }
    if (!cliente.connected() && !cliente.available()) break;
    if (!leuAlgo) delay(5);
  }

  if (chunked) corpo = desfazerChunked(corpo);
  return corpo;
}

}  // namespace

namespace inaturalist {

Resultado identificar(const uint8_t* jpeg, size_t tamanho) {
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

  String corpo = lerCorpo(cliente, 25000);
  cliente.stop();

  // Só o primeiro palpite interessa, e só alguns campos dele.
  JsonDocument filtro;
  JsonObject ftaxon = filtro["results"][0].to<JsonObject>();
  ftaxon["combined_score"] = true;
  ftaxon["taxon"]["name"] = true;
  ftaxon["taxon"]["preferred_common_name"] = true;
  ftaxon["taxon"]["iconic_taxon_name"] = true;
  ftaxon["taxon"]["id"] = true;

  JsonDocument doc;
  DeserializationError erro = deserializeJson(doc, corpo, DeserializationOption::Filter(filtro));
  if (erro) {
    Serial.printf("[inat] JSON da resposta veio quebrado: %s\n", erro.c_str());
    r.estado = Estado::FALHA_DE_REDE;
    return r;
  }

  JsonArray resultados = doc["results"].as<JsonArray>();
  if (resultados.isNull() || resultados.size() == 0) {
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
