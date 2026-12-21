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

String lerCorpo(WiFiClientSecure& cliente, uint32_t timeoutMs) {
  uint32_t limite = millis() + timeoutMs;
  while (cliente.connected() && millis() < limite) {
    String linha = cliente.readStringUntil('\n');
    if (linha == "\r" || linha.isEmpty()) break;
  }
  String corpo;
  while ((cliente.connected() || cliente.available()) && millis() < limite) {
    while (cliente.available()) corpo += (char)cliente.read();
    if (!cliente.available()) delay(10);
    if (corpo.length() > 0 && !cliente.connected()) break;
  }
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
