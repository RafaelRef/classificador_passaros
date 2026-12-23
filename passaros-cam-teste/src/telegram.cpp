#include "telegram.h"
#include "token_store.h"

#include <ArduinoJson.h>
#include <Preferences.h>
#include <WiFiClientSecure.h>

namespace {

const char* HOST = "api.telegram.org";
const uint16_t PORTA = 443;
const char* PREFIXO_COMANDO = "/token";
const char* NVS_NAMESPACE = "passaros";
const char* CHAVE_OFFSET = "tg_offset";

String g_botToken;
String g_chatId;

// Por que o offset vai pra NVS: o Telegram só para de reenviar um update
// depois que você confirma ele com um offset maior. Como a placa dorme entre
// um pássaro e outro, guardar o offset só na RAM faria ela reprocessar
// mensagens velhas a cada boot — e reinstalar um token já vencido por cima
// de um novo.
int32_t lerOffset() {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, true)) return 0;
  int32_t v = prefs.getInt(CHAVE_OFFSET, 0);
  prefs.end();
  return v;
}

void salvarOffset(int32_t offset) {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, false)) return;
  prefs.putInt(CHAVE_OFFSET, offset);
  prefs.end();
}

// Abre a conexão TLS. setInsecure() aceita o certificado sem validar a cadeia.
// O tráfego continua criptografado (ninguém escutando a rede lê o bot token),
// mas não protege contra alguém que consiga se passar pelo servidor dentro da
// rede local. A alternativa, fixar o certificado raiz, faz a placa parar de
// funcionar sozinha no dia em que o Telegram trocar o certificado — e uma
// placa muda numa casa de praia é pior que esse risco. Se um dia quiser
// apertar, é aqui que se troca por setCACert().
bool conectar(WiFiClientSecure& cliente) {
  cliente.setInsecure();
  cliente.setTimeout(15000);
  if (!cliente.connect(HOST, PORTA)) {
    Serial.println("[telegram] nao consegui conectar em api.telegram.org");
    return false;
  }
  return true;
}

// Lê a resposta HTTP, descarta os cabeçalhos e devolve só o corpo.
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

namespace telegram {

void configurar(const char* botToken, const char* chatId) {
  g_botToken = botToken ? botToken : "";
  g_chatId = chatId ? chatId : "";
}

bool configurado() {
  return g_botToken.length() > 0 && g_chatId.length() > 0;
}

bool enviarMensagem(const String& texto) {
  if (!configurado()) {
    Serial.println("[telegram] sem bot token/chat id, nao mando nada");
    return false;
  }
  WiFiClientSecure cliente;
  if (!conectar(cliente)) return false;

  // chat_id e text vão como form-urlencoded simples.
  String corpo = "chat_id=" + g_chatId + "&text=";
  for (size_t i = 0; i < texto.length(); i++) {
    char c = texto[i];
    if (isalnum((unsigned char)c)) {
      corpo += c;
    } else {
      char buf[4];
      snprintf(buf, sizeof(buf), "%%%02X", (unsigned char)c);
      corpo += buf;
    }
  }

  cliente.printf("POST /bot%s/sendMessage HTTP/1.1\r\n", g_botToken.c_str());
  cliente.printf("Host: %s\r\n", HOST);
  cliente.print("Content-Type: application/x-www-form-urlencoded\r\n");
  cliente.printf("Content-Length: %u\r\n", corpo.length());
  cliente.print("Connection: close\r\n\r\n");
  cliente.print(corpo);

  String resposta = lerCorpo(cliente, 15000);
  cliente.stop();
  bool ok = resposta.indexOf("\"ok\":true") >= 0;
  if (!ok) Serial.printf("[telegram] sendMessage falhou: %s\n", resposta.substring(0, 160).c_str());
  return ok;
}

bool enviarFoto(const uint8_t* jpeg, size_t tamanho, const String& legenda) {
  if (!configurado()) return false;
  if (jpeg == nullptr || tamanho == 0) return false;

  WiFiClientSecure cliente;
  if (!conectar(cliente)) return false;

  const String limite = "----passaros" + String(millis());

  String cabeca;
  cabeca += "--" + limite + "\r\n";
  cabeca += "Content-Disposition: form-data; name=\"chat_id\"\r\n\r\n";
  cabeca += g_chatId + "\r\n";
  cabeca += "--" + limite + "\r\n";
  cabeca += "Content-Disposition: form-data; name=\"caption\"\r\n\r\n";
  cabeca += legenda + "\r\n";
  cabeca += "--" + limite + "\r\n";
  cabeca += "Content-Disposition: form-data; name=\"photo\"; filename=\"passaro.jpg\"\r\n";
  cabeca += "Content-Type: image/jpeg\r\n\r\n";
  const String rabo = "\r\n--" + limite + "--\r\n";

  const size_t total = cabeca.length() + tamanho + rabo.length();

  cliente.printf("POST /bot%s/sendPhoto HTTP/1.1\r\n", g_botToken.c_str());
  cliente.printf("Host: %s\r\n", HOST);
  cliente.printf("Content-Type: multipart/form-data; boundary=%s\r\n", limite.c_str());
  cliente.printf("Content-Length: %u\r\n", total);
  cliente.print("Connection: close\r\n\r\n");
  cliente.print(cabeca);

  // Manda o JPEG em pedaços: escrever 50 KB de uma vez estoura o buffer do TLS.
  const size_t PEDACO = 1024;
  for (size_t enviados = 0; enviados < tamanho; enviados += PEDACO) {
    size_t n = min(PEDACO, tamanho - enviados);
    if (cliente.write(jpeg + enviados, n) != n) {
      Serial.println("[telegram] conexao caiu no meio do envio da foto");
      cliente.stop();
      return false;
    }
  }
  cliente.print(rabo);

  String resposta = lerCorpo(cliente, 25000);
  cliente.stop();
  bool ok = resposta.indexOf("\"ok\":true") >= 0;
  if (!ok) Serial.printf("[telegram] sendPhoto falhou: %s\n", resposta.substring(0, 160).c_str());
  return ok;
}

Comandos procurarComandos(uint16_t esperaSegundos) {
  Comandos achados;
  if (!configurado()) return achados;

  WiFiClientSecure cliente;
  if (!conectar(cliente)) return achados;

  const int32_t offset = lerOffset();
  cliente.printf("GET /bot%s/getUpdates?offset=%d&timeout=%u&allowed_updates=[\"message\"] HTTP/1.1\r\n",
                 g_botToken.c_str(), offset, esperaSegundos);
  cliente.printf("Host: %s\r\n", HOST);
  cliente.print("Connection: close\r\n\r\n");

  // O long polling do Telegram segura a resposta até esperaSegundos, então o
  // timeout da leitura precisa ser maior que isso.
  String corpo = lerCorpo(cliente, (uint32_t)esperaSegundos * 1000UL + 15000UL);
  cliente.stop();
  if (corpo.isEmpty()) return achados;

  // Filtro: sem isso o JSON inteiro do Telegram não cabe confortavelmente.
  JsonDocument filtro;
  filtro["result"][0]["update_id"] = true;
  filtro["result"][0]["message"]["text"] = true;
  filtro["result"][0]["message"]["chat"]["id"] = true;

  JsonDocument doc;
  DeserializationError erro = deserializeJson(doc, corpo, DeserializationOption::Filter(filtro));
  if (erro) {
    Serial.printf("[telegram] JSON do getUpdates veio quebrado: %s\n", erro.c_str());
    return achados;
  }

  int32_t maiorUpdate = offset - 1;
  for (JsonObject update : doc["result"].as<JsonArray>()) {
    int32_t updateId = update["update_id"] | 0;
    if (updateId > maiorUpdate) maiorUpdate = updateId;

    const char* texto = update["message"]["text"];
    if (texto == nullptr) continue;

    // Só aceita do grupo configurado: qualquer um pode achar o bot e mandar
    // um "/token" falso, e aí a placa passaria a usar a credencial de outro.
    String idDaMensagem = String((int64_t)(update["message"]["chat"]["id"] | 0LL));
    if (idDaMensagem != g_chatId) continue;

    String t = String(texto);
    t.trim();

    // "/foto" pede uma foto da varanda agora, sem esperar passar bicho. Nasceu
    // de um pedido direto: com o site ainda não publicado, o Telegram é a
    // única janela pra ver o que está acontecendo lá fora.
    if (t == "/foto" || t.startsWith("/foto@")) {
      achados.pediuFoto = true;
      continue;
    }

    if (t == "/resumo" || t.startsWith("/resumo@")) {
      achados.pediuResumo = true;
      continue;
    }

    if (t == "/status" || t.startsWith("/status@")) {
      achados.pediuStatus = true;
      continue;
    }

    if (!t.startsWith(PREFIXO_COMANDO)) continue;

    String novo = t.substring(strlen(PREFIXO_COMANDO));
    novo.trim();
    if (novo.isEmpty()) continue;

    if (token_store::salvar(novo)) achados.tokenNovo = true;
  }

  // Confirma os updates lidos pra não receber o mesmo comando de novo no
  // próximo boot — senão um "/foto" viraria uma foto a cada acordada, pra
  // sempre.
  if (maiorUpdate >= offset) salvarOffset(maiorUpdate + 1);
  return achados;
}

bool procurarTokenNovo(uint16_t esperaSegundos) {
  return procurarComandos(esperaSegundos).tokenNovo;
}

}  // namespace telegram
