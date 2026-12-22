#include "servidor.h"

#include <WiFiClient.h>
#include <WiFiClientSecure.h>

#include "wifi_credentials.h"

namespace {

struct Endereco {
  String host;
  String caminho;
  uint16_t porta = 80;
  bool seguro = false;
  bool valido = false;
};

// Aceita http e https porque os dois casos são reais: hoje a URL aponta pro PC
// de casa em http, e quando o site estiver publicado vira https sem trocar
// mais nada além da linha no wifi_credentials.h.
Endereco separar(const String& url) {
  Endereco e;
  String resto;
  if (url.startsWith("https://")) {
    e.seguro = true;
    e.porta = 443;
    resto = url.substring(8);
  } else if (url.startsWith("http://")) {
    resto = url.substring(7);
  } else {
    return e;
  }

  const int barra = resto.indexOf('/');
  String autoridade = barra < 0 ? resto : resto.substring(0, barra);
  e.caminho = barra < 0 ? "/" : resto.substring(barra);

  const int doisPontos = autoridade.indexOf(':');
  if (doisPontos >= 0) {
    e.porta = (uint16_t)autoridade.substring(doisPontos + 1).toInt();
    autoridade = autoridade.substring(0, doisPontos);
  }
  e.host = autoridade;
  e.valido = e.host.length() > 0 && e.porta > 0;
  return e;
}

}  // namespace

bool servidor::enviar(const uint8_t* jpeg, size_t tamanho, const String& especie,
                      const String& cientifico, float confianca) {
#if !defined(SERVIDOR_URL) || !defined(SERVIDOR_TOKEN)
  (void)jpeg; (void)tamanho; (void)especie; (void)cientifico; (void)confianca;
  return false;
#else
  const Endereco destino = separar(String(SERVIDOR_URL));
  if (!destino.valido) {
    Serial.println("[site] SERVIDOR_URL não parece uma URL");
    return false;
  }

  WiFiClient simples;
  WiFiClientSecure seguro;
  if (destino.seguro) {
    // Mesma escolha do telegram.cpp e do inaturalist.cpp: criptografa, mas não
    // valida a cadeia. Guardar o certificado na placa a faria parar sozinha no
    // dia em que ele mudasse.
    seguro.setInsecure();
  }
  Client& cliente = destino.seguro ? (Client&)seguro : (Client&)simples;

  if (!cliente.connect(destino.host.c_str(), destino.porta)) {
    Serial.printf("[site] não consegui conectar em %s:%u\n", destino.host.c_str(),
                  destino.porta);
    return false;
  }

  const String limite = "----passaros" + String(millis());
  auto campo = [&](const char* nome, const String& valor) {
    return "--" + limite + "\r\nContent-Disposition: form-data; name=\"" +
           nome + "\"\r\n\r\n" + valor + "\r\n";
  };

  String cabeca;
  cabeca += campo("especie", especie);
  cabeca += campo("nome_cientifico", cientifico);
  cabeca += campo("confianca", String(confianca, 4));
  cabeca += "--" + limite + "\r\n";
  cabeca += "Content-Disposition: form-data; name=\"foto\"; filename=\"frame.jpg\"\r\n";
  cabeca += "Content-Type: image/jpeg\r\n\r\n";
  const String rabo = "\r\n--" + limite + "--\r\n";

  String pedido;
  pedido += "POST " + destino.caminho + " HTTP/1.1\r\n";
  pedido += "Host: " + destino.host + "\r\n";
  pedido += "X-Token: " + String(SERVIDOR_TOKEN) + "\r\n";
  pedido += "Content-Type: multipart/form-data; boundary=" + limite + "\r\n";
  pedido += "Content-Length: " +
            String(cabeca.length() + tamanho + rabo.length()) + "\r\n";
  pedido += "Connection: close\r\n\r\n";

  cliente.print(pedido);
  cliente.print(cabeca);

  // Em pedaços: mandar 30 KB de uma vez estoura o buffer de saída.
  const size_t PEDACO = 1024;
  for (size_t i = 0; i < tamanho; i += PEDACO) {
    const size_t quanto = (tamanho - i) < PEDACO ? (tamanho - i) : PEDACO;
    if (cliente.write(jpeg + i, quanto) != quanto) {
      Serial.println("[site] a conexão caiu no meio do envio");
      cliente.stop();
      return false;
    }
  }
  cliente.print(rabo);

  // Só a linha de status interessa; o corpo da resposta é irrelevante aqui.
  const uint32_t limiteMs = millis() + 10000;
  String status;
  while (millis() < limiteMs) {
    if (cliente.available()) {
      status = cliente.readStringUntil('\n');
      break;
    }
    delay(10);
  }
  cliente.stop();

  const int espaco = status.indexOf(' ');
  const int codigo = espaco < 0 ? 0 : status.substring(espaco + 1, espaco + 4).toInt();
  if (codigo >= 200 && codigo < 300) {
    Serial.printf("[site] avistamento arquivado (HTTP %d)\n", codigo);
    return true;
  }
  Serial.printf("[site] o site recusou (HTTP %d)\n", codigo);
  return false;
#endif
}
