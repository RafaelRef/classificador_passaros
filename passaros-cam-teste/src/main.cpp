#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include "esp_camera.h"
#include "driver/rtc_io.h"
#include "wifi_credentials.h"
#include "inaturalist.h"
#include "telegram.h"
#include "token_store.h"
#include <time.h>

// ===== Mapeamento de pinos - ESP32-CAM AI-Thinker =====
#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27
#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       39
#define Y6_GPIO_NUM       36
#define Y5_GPIO_NUM       21
#define Y4_GPIO_NUM       19
#define Y3_GPIO_NUM       18
#define Y2_GPIO_NUM        5
#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22

// ===== Sensor PIR (HC-SR501) =====
// GPIO13 é um dos poucos pinos livres no ESP32-CAM AI-Thinker (os outros vão
// quase todos pra câmera) e também um dos pinos RTC capazes de acordar o chip
// do deep sleep. A saída do HC-SR501 já é em lógica 3.3V (regulada internamente
// pelo próprio módulo, mesmo alimentado em 5V), então liga direto sem
// conversor de nível: VCC -> 5V, OUT -> GPIO13, GND -> GND.
#define PIR_GPIO_NUM GPIO_NUM_13

// Quanto tempo esperar sem WiFi antes de desistir e voltar a dormir (evita
// ficar acordado (e gastando bateria) indefinidamente se o roteador cair).
#define WIFI_CONNECT_TIMEOUT_MS 15000

// Depois que o PIR volta a ficar baixo (bicho foi embora), continua
// acordado por mais esse tempo — dá margem pro pipeline Python pegar mais
// algumas capturas antes de dormir de novo.
#define HANGOVER_MS 10000

// Teto de segurança: dorme depois desse tempo acordado não importa o quê
// (ex: PIR com defeito travado em HIGH). Evita esvaziar a bateria.
#define MAX_AWAKE_MS 120000

// Quanto tempo um único /keepalive segura o ESP acordado. O dashboard pinga
// enquanto a janela "ao vivo" estiver aberta; se o navegador for fechado, a
// aba travar ou o Wi-Fi cair, os pings param e ele dorme sozinho depois desse
// tempo. Tem que ser folgado em relação ao intervalo de ping do dashboard
// (hoje 5s) pra um ping perdido não derrubar a sessão.
#define LIVE_GRACE_MS 20000

// Teto absoluto de uma sessão ao vivo, contado do primeiro keepalive. Sem
// isso, uma aba esquecida aberta na cozinha segura o ESP acordado até a
// bateria acabar — que é exatamente o que o deep sleep existe pra evitar.
#define MAX_LIVE_MS 300000

WebServer server(80);
unsigned long lastMotionMs = 0;
unsigned long bootMs = 0;
bool pirEstavaAlto = false;

// Sessão "ao vivo" pedida pelo dashboard. liveAteMs é renovado a cada
// /keepalive; liveInicioMs guarda quando a sessão começou, pra aplicar o teto
// do MAX_LIVE_MS. Os dois em zero significam "nenhuma sessão em curso".
unsigned long liveAteMs = 0;
unsigned long liveInicioMs = 0;

// Uma vez que uma sessão ao vivo bate o MAX_LIVE_MS, nenhuma outra é aceita
// até o ESP dormir e acordar de novo. Sem isso o teto seria inútil: a sessão
// venceria, o ping seguinte abriria uma sessão nova do zero, e uma aba
// esquecida aberta seguraria o ESP acordado pra sempre, em blocos de 5min.
bool liveTetoAtingido = false;

// Preenchido no boot por logWakeupReason(), exposto em /status pro dashboard
// poder dizer "acordou com movimento" em vez de só "está acordado".
const char *motivoBoot = "desconhecido";

// Quanto falta de "limite" quando já se passou "decorrido". Em unsigned, a
// subtração ao contrário daria um número gigante em vez de negativo, então o
// caso de já ter estourado precisa ser tratado à mão.
unsigned long restante(unsigned long decorrido, unsigned long limite) {
  return decorrido >= limite ? 0UL : limite - decorrido;
}

bool sessaoAoVivoAtiva() {
  if (liveAteMs == 0 || liveTetoAtingido) return false;
  unsigned long agora = millis();
  if (agora - liveInicioMs > MAX_LIVE_MS) {
    liveTetoAtingido = true;  // trava até o próximo boot
    return false;
  }
  // Comparação por diferença com sinal: segura contra o millis() dar a volta.
  if ((long)(agora - liveAteMs) >= 0) return false;  // keepalive venceu
  return true;
}

// Em quanto tempo o loop() vai mandar dormir, considerando todas as condições
// que ele checa. É o mínimo entre elas, porque basta uma estourar.
unsigned long dormeEmMs() {
  unsigned long agora = millis();
  unsigned long porMovimento = restante(agora - lastMotionMs, HANGOVER_MS);
  unsigned long porTetoAcordado = restante(agora - bootMs, MAX_AWAKE_MS);
  unsigned long menor = porMovimento < porTetoAcordado ? porMovimento : porTetoAcordado;

  if (sessaoAoVivoAtiva()) {
    // Durante a sessão ao vivo o loop ignora as duas condições acima, então o
    // que vale é o que terminar primeiro: o keepalive vencer ou o teto da
    // sessão estourar.
    unsigned long porKeepalive = (long)(liveAteMs - agora) > 0 ? liveAteMs - agora : 0UL;
    unsigned long porTetoLive = restante(agora - liveInicioMs, MAX_LIVE_MS);
    menor = porKeepalive < porTetoLive ? porKeepalive : porTetoLive;
  }
  return menor;
}

void enviarStatus() {
  unsigned long agora = millis();
  bool aoVivo = sessaoAoVivoAtiva();

  char json[384];
  snprintf(json, sizeof(json),
           "{\"acordado_ms\":%lu,\"sem_movimento_ms\":%lu,\"dorme_em_ms\":%lu,"
           "\"pir\":\"%s\",\"ao_vivo\":%s,\"ao_vivo_restante_ms\":%lu,"
           "\"hangover_ms\":%lu,\"max_awake_ms\":%lu,\"max_live_ms\":%lu,"
           "\"motivo_boot\":\"%s\"}",
           agora - bootMs,
           agora - lastMotionMs,
           dormeEmMs(),
           digitalRead(PIR_GPIO_NUM) == HIGH ? "HIGH" : "LOW",
           aoVivo ? "true" : "false",
           aoVivo ? restante(agora - liveInicioMs, MAX_LIVE_MS) : 0UL,
           (unsigned long)HANGOVER_MS,
           (unsigned long)MAX_AWAKE_MS,
           (unsigned long)MAX_LIVE_MS,
           motivoBoot);

  server.sendHeader("Connection", "close");
  server.send(200, "application/json", json);
}

void handleStatus() {
  enviarStatus();
}

// Segura o ESP acordado enquanto o dashboard estiver com a janela ao vivo
// aberta. Responde o mesmo JSON do /status pra quem pingou já receber a
// contagem regressiva atualizada, sem precisar de uma segunda requisição.
void handleKeepalive() {
  if (liveTetoAtingido) {
    // 409: o pedido faz sentido, mas não vai ser atendido neste ciclo. O
    // dashboard usa isso pra fechar a janela ao vivo dizendo por quê, em vez
    // de ficar pingando à toa.
    server.sendHeader("Connection", "close");
    server.send(409, "application/json",
                "{\"erro\":\"teto da sessao ao vivo atingido\",\"ao_vivo\":false}");
    return;
  }

  unsigned long agora = millis();
  if (!sessaoAoVivoAtiva()) {
    liveInicioMs = agora;  // sessão nova (ou a anterior já tinha vencido)
  }
  liveAteMs = agora + LIVE_GRACE_MS;
  if (liveAteMs == 0) liveAteMs = 1;  // 0 é o sentinela de "sem sessão"
  enviarStatus();
}

void handleCapture() {
  uint32_t t0 = millis();
  camera_fb_t *fb = esp_camera_fb_get();
  uint32_t t1 = millis();
  if (!fb) {
    server.send(503, "text/plain", "Falha ao capturar frame");
    return;
  }
  server.sendHeader("Connection", "close");
  server.setContentLength(fb->len);
  server.send(200, "image/jpeg", "");
  WiFiClient client = server.client();
  size_t written = client.write(fb->buf, fb->len);
  client.stop();
  uint32_t t2 = millis();
  size_t fb_len = fb->len;
  esp_camera_fb_return(fb);
  Serial.printf(
    "[capture] grab=%lums send=%lums bytes=%u/%u heap=%u rssi=%d\n",
    (unsigned long)(t1 - t0), (unsigned long)(t2 - t1),
    (unsigned)written, (unsigned)fb_len,
    (unsigned)ESP.getFreeHeap(), WiFi.RSSI()
  );
}

void handlePir() {
  server.send(200, "text/plain", digitalRead(PIR_GPIO_NUM) == HIGH ? "HIGH" : "LOW");
}

void handleRoot() {
  server.send(200, "text/plain", "passaros-cam-teste ok. GET /capture para um JPEG.");
}

void setupCamera() {
  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
  config.pin_sscb_sda = SIOD_GPIO_NUM;
  config.pin_sscb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  // OV5640 é conhecido por esquentar e gerar um véu arroxeado que piora com
  // o tempo quando rodado nos 20MHz "padrão" (pensados pro OV2640). Baixar o
  // clock reduz o aquecimento e resolve isso, ao custo de menos fps.
  config.xclk_freq_hz = 6000000;
  config.pixel_format = PIXFORMAT_JPEG;

  if (psramFound()) {
    config.frame_size = FRAMESIZE_VGA;
    config.jpeg_quality = 12;
    config.fb_count = 2;
    config.fb_location = CAMERA_FB_IN_PSRAM;
    config.grab_mode = CAMERA_GRAB_LATEST;
  } else {
    config.frame_size = FRAMESIZE_QVGA;
    config.jpeg_quality = 15;
    config.fb_count = 1;
    config.fb_location = CAMERA_FB_IN_DRAM;
  }

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("Camera init failed with error 0x%x\n", err);
    return;
  }
  Serial.println("Camera init OK!");
}

void goToSleep() {
  liveAteMs = 0;
  liveInicioMs = 0;
  liveTetoAtingido = false;
  Serial.println("[sleep] indo dormir até o PIR detectar movimento de novo...");
  Serial.flush();

  Serial.println("[wifi] desconectando...");
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  esp_camera_deinit();

  // Se o PIR ainda estiver em HIGH (bicho parado bem na frente, ou hold time
  // do módulo ainda não acabou), espera ele baixar — senão o chip acorda de
  // novo instantaneamente ao entrar em deep sleep com ext0 armado em nível
  // alto. Com teto de segurança pra não travar aqui pra sempre.
  unsigned long waitStart = millis();
  while (digitalRead(PIR_GPIO_NUM) == HIGH && (millis() - waitStart) < MAX_AWAKE_MS) {
    delay(100);
  }

  rtc_gpio_pulldown_en(PIR_GPIO_NUM);
  rtc_gpio_pullup_dis(PIR_GPIO_NUM);
  esp_sleep_enable_ext0_wakeup(PIR_GPIO_NUM, 1); // acorda quando o PIR for HIGH
  esp_deep_sleep_start();
}

void logWakeupReason() {
  esp_sleep_wakeup_cause_t reason = esp_sleep_get_wakeup_cause();
  switch (reason) {
    case ESP_SLEEP_WAKEUP_EXT0:
      motivoBoot = "pir";
      Serial.println("[boot] acordei por causa do PIR (movimento detectado)");
      break;
    default:
      motivoBoot = "normal";
      Serial.println("[boot] boot normal (ligado na tomada/USB, não foi wake de deep sleep)");
      break;
  }
}


// ===== Compatibilidade com credenciais antigas =====
// Quem ainda tiver um wifi_credentials.h de uma rede só continua compilando.
#if !defined(WIFI_SSID_1) && defined(WIFI_SSID)
#define WIFI_SSID_1     WIFI_SSID
#define WIFI_PASSWORD_1 WIFI_PASSWORD
#endif
#ifndef MODO_AUTONOMO
#define MODO_AUTONOMO 0
#endif
#ifndef CONFIANCA_MINIMA
#define CONFIANCA_MINIMA 0.55f
#endif
#ifndef MINUTOS_ENTRE_AVISOS
#define MINUTOS_ENTRE_AVISOS 10
#endif

// Teto por rede. Com duas redes o pior caso é o dobro disso, por isso é bem
// menor que o WIFI_CONNECT_TIMEOUT_MS de antes, que valia pra tentativa única.
#define WIFI_TIMEOUT_POR_REDE_MS 8000

struct RedeWifi {
  const char* ssid;
  const char* senha;
};

static const RedeWifi REDES[] = {
  { WIFI_SSID_1, WIFI_PASSWORD_1 },
#ifdef WIFI_SSID_2
  { WIFI_SSID_2, WIFI_PASSWORD_2 },
#endif
};
static const int QUANTAS_REDES = sizeof(REDES) / sizeof(REDES[0]);

bool tentarRede(const RedeWifi& rede) {
  Serial.printf("[wifi] tentando \"%s\"", rede.ssid);
  WiFi.begin(rede.ssid, rede.senha);
  unsigned long inicio = millis();
  while (WiFi.status() != WL_CONNECTED) {
    if (millis() - inicio > WIFI_TIMEOUT_POR_REDE_MS) {
      Serial.println(" nao foi");
      WiFi.disconnect();
      return false;
    }
    delay(250);
    Serial.print(".");
  }
  Serial.printf(" conectou! IP: %s\n", WiFi.localIP().toString().c_str());
  return true;
}

// Varre o ar antes de tentar: em Juqueí a rede de São Paulo não existe, e
// vice-versa. Sem a varredura, todo boot gastaria o timeout inteiro numa rede
// ausente antes de chegar na certa. A varredura custa ~2s e economiza até 8s
// de rádio ligado por acordada.
bool conectarWifi() {
  WiFi.mode(WIFI_STA);
  int vistas = WiFi.scanNetworks(/*async=*/false, /*mostrar_ocultas=*/true);

  // 1a passada: só as redes que a varredura enxergou, na ordem do arquivo.
  for (int i = 0; i < QUANTAS_REDES; i++) {
    bool porPerto = (vistas <= 0);
    for (int j = 0; j < vistas && !porPerto; j++) {
      if (WiFi.SSID(j) == REDES[i].ssid) porPerto = true;
    }
    if (porPerto && tentarRede(REDES[i])) {
      WiFi.scanDelete();
      return true;
    }
  }

  // 2a passada: o que sobrou, caso a varredura tenha falhado ou a rede esteja
  // oculta e não apareça na lista.
  if (vistas > 0) {
    for (int i = 0; i < QUANTAS_REDES; i++) {
      bool porPerto = false;
      for (int j = 0; j < vistas && !porPerto; j++) {
        if (WiFi.SSID(j) == REDES[i].ssid) porPerto = true;
      }
      if (!porPerto && tentarRede(REDES[i])) {
        WiFi.scanDelete();
        return true;
      }
    }
  }
  WiFi.scanDelete();
  return false;
}

#if MODO_AUTONOMO
// Sobrevive ao deep sleep (não a uma queda de luz — e tudo bem: depois de
// faltar energia, voltar a avisar é o comportamento certo).
RTC_DATA_ATTR int64_t ultimoAvisoEpoch = 0;

String montarLegenda(const inaturalist::Resultado& r) {
  String legenda = r.nomeComum;
  if (r.nomeCientifico.length() > 0 && r.nomeCientifico != r.nomeComum) {
    legenda += " (" + r.nomeCientifico + ")";
  }
  legenda += "\nConfianca: " + String((int)roundf(r.confianca * 100)) + "%";
  if (r.taxonId > 0) {
    legenda += "\nhttps://www.inaturalist.org/taxa/" + String(r.taxonId);
  }
  return legenda;
}

void pedirTokenNovo() {
  telegram::enviarMensagem(
      "O token do iNaturalist venceu, entao parei de identificar.\n\n"
      "Pega um novo em https://www.inaturalist.org/users/api_token e cola "
      "aqui no grupo assim:\n\n/token <cole-aqui>");
  Serial.println("[auto] pedi token novo no Telegram, escutando a resposta...");
  // Fica escutando um minuto: se voce colar agora, ja volta a funcionar sem
  // precisar esperar o proximo passaro.
  telegram::procurarTokenNovo(60);
}

// O ciclo que roda sem computador nenhum: foto -> iNaturalist -> Telegram.
void cicloAutonomo() {
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    Serial.println("[auto] a camera nao devolveu quadro");
    return;
  }
  Serial.printf("[auto] quadro de %u bytes, mandando pro iNaturalist\n", fb->len);

  inaturalist::Resultado r = inaturalist::identificar(fb->buf, fb->len);

  if (r.estado == inaturalist::Estado::TOKEN_EXPIRADO ||
      r.estado == inaturalist::Estado::SEM_TOKEN) {
    pedirTokenNovo();
    r = inaturalist::identificar(fb->buf, fb->len);
  }

  if (r.estado != inaturalist::Estado::OK) {
    Serial.println("[auto] sem identificacao desta vez");
    esp_camera_fb_return(fb);
    return;
  }

  Serial.printf("[auto] palpite: %s [%s] %.0f%%\n", r.nomeComum.c_str(),
                r.grupo.c_str(), r.confianca * 100);

  // Aqui o iNaturalist faz o papel que o YOLO fazia no computador: o PIR
  // dispara com vento, gato e gente, e sem esse filtro tudo isso viraria
  // mensagem no grupo.
  if (!r.ehAve()) {
    Serial.println("[auto] nao e ave, fico quieto");
    esp_camera_fb_return(fb);
    return;
  }
  if (r.confianca < CONFIANCA_MINIMA) {
    Serial.println("[auto] confianca baixa demais, fico quieto");
    esp_camera_fb_return(fb);
    return;
  }

  // time() no ESP32 conta pelo relogio RTC, que continua correndo durante o
  // deep sleep — entao o intervalo entre avisos vale de uma acordada pra outra.
  const int64_t agora = (int64_t)time(nullptr);
  const int64_t espera = (int64_t)MINUTOS_ENTRE_AVISOS * 60;
  if (ultimoAvisoEpoch > 0 && (agora - ultimoAvisoEpoch) < espera) {
    Serial.println("[auto] avisei faz pouco, segurando pra nao encher o grupo");
    esp_camera_fb_return(fb);
    return;
  }

  if (telegram::enviarFoto(fb->buf, fb->len, montarLegenda(r))) {
    ultimoAvisoEpoch = agora;
    Serial.println("[auto] foto e especie enviadas no Telegram");
  }
  esp_camera_fb_return(fb);
}
#endif  // MODO_AUTONOMO

void setup() {
  Serial.begin(115200);
  delay(1000);

  // Pulldown interno: evita leitura de HIGH por ruído caso o fio do PIR
  // alguma hora se solte (pino flutuando cai pra LOW em vez de oscilar).
  pinMode(PIR_GPIO_NUM, INPUT_PULLDOWN);
  logWakeupReason();

  bootMs = millis();
  lastMotionMs = bootMs;

  setupCamera();

  if (!conectarWifi()) {
    Serial.println("Nenhuma rede conhecida respondeu, voltando a dormir pra economizar bateria.");
    goToSleep();
  }

  // Sem isso, o Wi-Fi entra em modo de economia de energia e cada captura
  // HTTP fica progressivamente mais lenta até travar.
  WiFi.setSleep(false);

  server.on("/", handleRoot);
  server.on("/capture", handleCapture);
  server.on("/pir", handlePir);
  server.on("/status", handleStatus);
  server.on("/keepalive", handleKeepalive);
  server.begin();
  Serial.println("Servidor HTTP no ar. Capture em /capture");

#if MODO_AUTONOMO
  telegram::configurar(TELEGRAM_BOT_TOKEN, TELEGRAM_CHAT_ID);
  Serial.println("[auto] modo autonomo ligado: identifico e aviso sem computador");
  // Se acordou por movimento, ja tem bicho na frente da camera agora.
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0) {
    cicloAutonomo();
  }
#endif
}

void loop() {
  server.handleClient();

  bool pirAlto = digitalRead(PIR_GPIO_NUM) == HIGH;
  if (pirAlto) {
    lastMotionMs = millis();
    if (!pirEstavaAlto) {
      Serial.println("[pir] movimento detectado!");
#if MODO_AUTONOMO
      // Movimento novo enquanto ja estava acordada: vale outra olhada. O
      // intervalo entre avisos la dentro e que impede virar spam.
      cicloAutonomo();
#endif
    }
  } else if (pirEstavaAlto) {
    Serial.println("[pir] movimento parou");
  }
  pirEstavaAlto = pirAlto;

  unsigned long now = millis();
  bool semMovimentoHaTempoDemais = (now - lastMotionMs) > HANGOVER_MS;
  bool acordadoHaTempoDemais = (now - bootMs) > MAX_AWAKE_MS;

  // Enquanto alguém estiver assistindo pelo dashboard, as duas condições acima
  // ficam suspensas — senão a janela ao vivo morreria 10s depois do bicho sair
  // do quadro, que é justamente quando a pessoa ainda está olhando. O que
  // limita a sessão são o vencimento do keepalive e o MAX_LIVE_MS, os dois
  // dentro de sessaoAoVivoAtiva().
  if (sessaoAoVivoAtiva()) {
    return;
  }

  if (semMovimentoHaTempoDemais || acordadoHaTempoDemais) {
    goToSleep();
  }
}
