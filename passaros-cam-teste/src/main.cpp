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
#include <lwip/dns.h>
#include "recorte.h"
#include "resumo.h"
#include "servidor.h"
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
#define CONFIANCA_MINIMA 0.20f
#endif
#ifndef MINUTOS_ENTRE_AVISOS
#define MINUTOS_ENTRE_AVISOS 10
#endif

// Teto por rede. Com duas redes o pior caso é o dobro disso, por isso é bem
// menor que o WIFI_CONNECT_TIMEOUT_MS de antes, que valia pra tentativa única.
#define WIFI_TIMEOUT_POR_REDE_MS 8000

// Quadros descartados antes do que vale. O primeiro quadro depois do boot sai
// escuro ou esverdeado, porque o sensor ainda está ajustando exposição e
// balanço de branco. Custa centésimos, não os segundos que o Wi-Fi custa.
#define QUADROS_DE_AQUECIMENTO 3

// De quanto em quanto tempo a placa acorda sozinha só pra ler o Telegram.
// É assim que um token novo colado no grupo chega nela sem depender de passar
// bicho na frente da câmera.
#define SEGUNDOS_ENTRE_CHECAGENS 60

// Intervalo mínimo entre duas chamadas ao iNaturalist. Protege de PIR nervoso:
// um sensor que dispara sozinho a cada poucos segundos faria a placa torrar a
// cota da API (que passa a resetar a conexão) e a bateria junto.
#define SEGUNDOS_ENTRE_IDENTIFICACOES 12

// Intervalo entre o quadro de referência e o que vale. Pássaro quase nunca
// fica parado — pula, vira a cabeça, abre a asa — e é esse movimento que
// revela onde ele está no quadro.
#define MS_ENTRE_QUADROS 250

// Piso entre dois avisos quaisquer. Existe só pra não disparar rajada; a
// contenção de verdade é por espécie, logo abaixo.
#define SEGUNDOS_ENTRE_AVISOS 15

// Quanto tempo segurar um aviso da MESMA espécie. Serve pro caso do bicho que
// pousou e ficou: ninguém quer 40 fotos do mesmo sabiá parado. Espécie
// diferente passa na hora, porque aí é notícia.
#define SEGUNDOS_ENTRE_AVISOS_MESMA_ESPECIE 15

// Depois de um pássaro confirmado, fica acordada com o Wi-Fi no ar por este
// tempo em vez de dormir. Se veio um, é provável que venha outro, e assim o
// próximo não paga de novo os ~15s de acordar e conectar. Só vale com a placa
// na tomada; na bateria, baixar isto é o primeiro lugar pra mexer.
#define SEGUNDOS_DE_VIGILIA_APOS_AVE 180

// Mandar a foto mesmo quando não conseguiu identificar. Ligado de propósito:
// sem isso não dá pra distinguir "não passou bicho" de "a placa morreu", e foi
// exatamente essa dúvida que apareceu no teste de bancada.
#ifndef AVISAR_SEM_IDENTIFICAR
#define AVISAR_SEM_IDENTIFICAR 1
#endif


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
    // SVGA e não VGA: o recorte precisa de detalhe pra valer a pena, e um
    // quadro inteiro em RGB888 (800x600x3 = 1,4 MB) ainda cabe folgado nos
    // ~3,9 MB de PSRAM livre. Em XGA não caberia com segurança.
    config.frame_size = FRAMESIZE_SVGA;
    config.jpeg_quality = 10;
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
#if MODO_AUTONOMO
  esp_sleep_enable_timer_wakeup((uint64_t)SEGUNDOS_ENTRE_CHECAGENS * 1000000ULL);
#endif
  esp_deep_sleep_start();
}

void logWakeupReason() {
  esp_sleep_wakeup_cause_t reason = esp_sleep_get_wakeup_cause();
  switch (reason) {
    case ESP_SLEEP_WAKEUP_EXT0:
      motivoBoot = "pir";
      Serial.println("[boot] acordei por causa do PIR (movimento detectado)");
      break;
    case ESP_SLEEP_WAKEUP_TIMER:
      motivoBoot = "timer";
      Serial.println("[boot] acordei pelo timer, só pra ver se chegou comando no Telegram");
      break;
    default:
      motivoBoot = "normal";
      Serial.println("[boot] boot normal (ligado na tomada/USB, não foi wake de deep sleep)");
      break;
  }
}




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

// O que funcionou da última vez, guardado na memória que sobrevive ao deep
// sleep. Ligar direto no mesmo ponto de acesso e canal pula a varredura do ar,
// que custa ~2s de CADA acordada. E a varredura só é mesmo necessária quando a
// placa muda de lugar — o que acontece uma vez por viagem, não a cada pássaro.
RTC_DATA_ATTR uint8_t bssidSalvo[6] = {0};
RTC_DATA_ATTR int32_t canalSalvo = 0;
RTC_DATA_ATTR int redeSalva = -1;

// Prazo curto no atalho: se o ponto de acesso não está mais ali, é melhor
// descobrir em 4s e partir pra varredura do que insistir o timeout inteiro.
#define WIFI_TIMEOUT_ATALHO_MS 4000

void guardarComoFuncionou(int indice) {
  const uint8_t* b = WiFi.BSSID();
  if (!b) return;
  memcpy((void*)bssidSalvo, b, 6);
  canalSalvo = WiFi.channel();
  redeSalva = indice;
}

bool tentarAtalho() {
  if (canalSalvo <= 0 || redeSalva < 0 || redeSalva >= QUANTAS_REDES) return false;
  Serial.printf("[wifi] atalho: \"%s\" no canal %d", REDES[redeSalva].ssid,
                (int)canalSalvo);
  WiFi.begin(REDES[redeSalva].ssid, REDES[redeSalva].senha, canalSalvo, bssidSalvo);
  const unsigned long inicio = millis();
  while (WiFi.status() != WL_CONNECTED) {
    if (millis() - inicio > WIFI_TIMEOUT_ATALHO_MS) {
      Serial.println(" nao foi, vou varrer o ar");
      WiFi.disconnect();
      canalSalvo = 0;   // não insiste num atalho que já falhou
      return false;
    }
    delay(100);
  }
  Serial.printf(" conectou! IP: %s\n", WiFi.localIP().toString().c_str());
  return true;
}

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

  if (tentarAtalho()) return true;

  int vistas = WiFi.scanNetworks(/*async=*/false, /*mostrar_ocultas=*/true);

  // 1a passada: só as redes que a varredura enxergou, na ordem do arquivo.
  for (int i = 0; i < QUANTAS_REDES; i++) {
    bool porPerto = (vistas <= 0);
    for (int j = 0; j < vistas && !porPerto; j++) {
      if (WiFi.SSID(j) == REDES[i].ssid) porPerto = true;
    }
    if (porPerto && tentarRede(REDES[i])) {
      guardarComoFuncionou(i);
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
        guardarComoFuncionou(i);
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
RTC_DATA_ATTR int64_t ultimaTentativaEpoch = 0;
RTC_DATA_ATTR int ultimaEspecieId = 0;

// Até quando ficar acordada depois de ver um pássaro (0 = sem vigília).
unsigned long vigiliaAteMs = 0;

// Despertar fantasma: acordou pelo PIR, mas o pino já está baixo. O módulo PIR
// segura o sinal alto por vários segundos, então se no boot ele já caiu, o que
// disparou foi ruído elétrico e não bicho. Voltar a dormir aqui evita gastar
// rádio e encher o grupo de foto de nada.
bool despertarFantasma() {
  if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_EXT0) return false;
  // Janela curta: o pino leva um instante pra estabilizar ao sair do modo RTC,
  // e alguns módulos PIR dão pulso curto.
  for (int i = 0; i < 8; i++) {
    if (digitalRead(PIR_GPIO_NUM) == HIGH) return false;
    delay(50);
  }
  Serial.println("[pir] pino já baixo no boot — pode ter sido ruído. Tiro a foto assim mesmo.");
  return true;
}

// Tira a foto JÁ, antes de qualquer coisa de rede.
//
// Esta é a parte que mais muda o resultado prático do projeto: conectar no
// Wi-Fi leva de 15 a 20 segundos, e um pássaro não fica 20 segundos parado
// esperando. Capturando primeiro, a foto sai cerca de 1 segundo depois do PIR
// disparar, e o JPEG espera na PSRAM enquanto a rede sobe.
// Cópia do quadro de referência. É cópia porque o driver reaproveita os
// buffers dele assim que a gente devolve.
uint8_t* quadroAnterior = nullptr;
size_t quadroAnteriorTam = 0;

void soltarReferencia() {
  if (quadroAnterior) free(quadroAnterior);
  quadroAnterior = nullptr;
  quadroAnteriorTam = 0;
}

camera_fb_t* capturarAgora() {
  for (int i = 0; i < QUADROS_DE_AQUECIMENTO; i++) {
    camera_fb_t* descarta = esp_camera_fb_get();
    if (descarta) esp_camera_fb_return(descarta);
    delay(60);
  }

  // Primeiro quadro: só a referência pra comparação. Guarda uma cópia e
  // devolve o buffer na hora, senão o driver fica sem buffer livre.
  soltarReferencia();
  camera_fb_t* ref = esp_camera_fb_get();
  if (ref) {
    quadroAnterior = (uint8_t*)heap_caps_malloc(ref->len, MALLOC_CAP_SPIRAM);
    if (quadroAnterior) {
      memcpy(quadroAnterior, ref->buf, ref->len);
      quadroAnteriorTam = ref->len;
    }
    esp_camera_fb_return(ref);
  }

  delay(MS_ENTRE_QUADROS);

  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    Serial.println("[auto] a câmera não devolveu quadro");
    soltarReferencia();
    return nullptr;
  }
  // Os dois tamanhos lado a lado: se vierem iguais, os dois "quadros" são na
  // verdade o mesmo, e aí a comparação nunca acha nada (era a suspeita do
  // "0 de 7500" absoluto).
  Serial.printf("[auto] quadro de %u bytes, %dx%d (referência: %u bytes, psram livre: %u)\n",
                fb->len, fb->width, fb->height, (unsigned)quadroAnteriorTam,
                ESP.getFreePsram());
  return fb;
}

// Alguns roteadores — e o hotspot de celular — entregam um DNS que não
// responde. Sem isto a placa conecta, parece tudo certo, e falha em toda
// chamada por não resolver o nome.
void garantirDNS(const char* host) {
  IPAddress ip;
  if (WiFi.hostByName(host, ip) == 1) return;
  Serial.println("[dns] o DNS da rede não resolveu; troco pros públicos 8.8.8.8 / 1.1.1.1");
  ip_addr_t d;
  IP_ADDR4(&d, 8, 8, 8, 8); dns_setserver(0, &d);
  IP_ADDR4(&d, 1, 1, 1, 1); dns_setserver(1, &d);
}

// Sem isto o ESP32 acha que é 1970 e a legenda sai com horário errado.
RTC_DATA_ATTR int64_t ultimoNtpEpoch = 0;

// O fuso precisa ser armado em TODO boot, e separado do NTP.
//
// Ele morava dentro do sincronizarHora(), depois do atalho que pula a
// sincronização quando o relógio ainda está fresco. Como o deep sleep reinicia
// o programa inteiro, a variável TZ não sobrevive ao sono — então, em toda
// acordada que pulava o NTP (quase todas, já que ele só roda a cada 6h), o
// localtime voltava a ser UTC e as legendas saíam 3 horas adiantadas. Foi
// visto num pássaro que chegou às 18h49 com "21h51" escrito na foto.
void configurarFuso() {
  setenv("TZ", "<-03>3", 1);   // Brasília, sem horário de verão
  tzset();
}

void sincronizarHora() {
  // O relógio do ESP32 segue correndo durante o deep sleep, então uma
  // sincronização vale por horas. Repetir a cada acordada era meio segundo
  // jogado fora em todo pássaro.
  const int64_t agora = (int64_t)time(nullptr);
  if (agora > 1700000000 && (agora - ultimoNtpEpoch) < 6 * 3600) {
    return;
  }

  configTime(0, 0, "a.st1.ntp.br", "pool.ntp.org");
  // O configTime monta a TZ a partir dos offsets que recebe, e aqui eles são
  // zero (UTC) de propósito, pra ele não aplicar o fuso duas vezes. Só que com
  // isso ele DESFAZ o configurarFuso() do boot — por isso o fuso é rearmado
  // logo depois, e não antes.
  configurarFuso();
  for (int i = 0; i < 24; i++) {
    time_t agora2 = time(nullptr);
    if (agora2 > 1700000000) {
      struct tm t; localtime_r(&agora2, &t);
      ultimoNtpEpoch = (int64_t)agora2;
      Serial.printf("[ntp] hora sincronizada: %02d:%02d\n", t.tm_hour, t.tm_min);
      return;
    }
    delay(250);
  }
  Serial.println("[ntp] não sincronizou a tempo, legenda vai sem horário");
}

String horarioAgora() {
  time_t agora = time(nullptr);
  if (agora < 1700000000) return String();
  struct tm t; localtime_r(&agora, &t);
  char buf[8];
  snprintf(buf, sizeof(buf), "%02d:%02d", t.tm_hour, t.tm_min);
  return String(buf);
}

String montarLegenda(const inaturalist::Resultado& r) {
  String legenda = r.nomeComum;
  if (r.nomeCientifico.length() > 0 && r.nomeCientifico != r.nomeComum) {
    legenda += " (" + r.nomeCientifico + ")";
  }
  legenda += "\nConfianca: " + String((int)roundf(r.confianca * 100)) + "%";
  String h = horarioAgora();
  if (h.length()) legenda += "\nHorario: " + h;
  if (r.taxonId > 0) {
    legenda += "\nhttps://www.inaturalist.org/taxa/" + String(r.taxonId);
  }
  legenda += "\n— direto da camera 🪶";
  return legenda;
}

void pedirTokenNovo() {
  telegram::enviarMensagem(
      "O token do iNaturalist venceu, entao parei de identificar.\n\n"
      "Pega um novo em https://www.inaturalist.org/users/api_token e cola "
      "aqui no grupo assim:\n\n/token <cole-aqui>");
  Serial.println("[auto] pedi token novo no Telegram, escutando a resposta...");
  telegram::procurarTokenNovo(45);
}

// Uma falha de TLS no meio do envio aconteceu de verdade no teste de bancada
// (erro -3, "Failed to send chunk"), e a conexão seguinte funcionou. Perder a
// foto de um pássaro por um tropeço de rede de 2 segundos seria bobagem.
bool enviarFotoComRetry(const uint8_t* jpeg, size_t tam, const String& legenda) {
  for (int tentativa = 1; tentativa <= 3; tentativa++) {
    if (telegram::enviarFoto(jpeg, tam, legenda)) return true;
    if (tentativa < 3) {
      Serial.printf("[telegram] envio falhou (tentativa %d de 3), tento de novo em 2s\n", tentativa);
      delay(2000);
    }
  }
  Serial.println("[telegram] desisti depois de 3 tentativas");
  return false;
}

// Mesma teimosia do envio de foto, agora pra texto.
//
// Sem isto, um único "connection reset by peer" engolia a resposta do /resumo
// em silêncio: a serial registrava que o comando foi lido, e quem pediu no
// grupo não recebia nada. Visto acontecendo com a janela ao vivo aberta —
// servir /capture e abrir TLS pro Telegram ao mesmo tempo aperta a memória,
// porque cada conexão segura custa dezenas de KB.
bool enviarMensagemComRetry(const String& texto) {
  for (int tentativa = 1; tentativa <= 3; tentativa++) {
    if (telegram::enviarMensagem(texto)) return true;
    if (tentativa < 3) {
      Serial.printf("[telegram] mensagem falhou (tentativa %d de 3), tento de novo em 2s\n",
                    tentativa);
      delay(2000);
    }
  }
  Serial.println("[telegram] desisti de mandar a mensagem depois de 3 tentativas");
  return false;
}

// Processa um quadro que JÁ foi capturado. Quem chamou é dono do buffer.
//
// `forcado` vem de um "/foto" pedido no grupo. Nesse caso todos os freios são
// furados: eles existem pra conter avistamento automático repetido, não pra
// ignorar uma pessoa pedindo.
void processarAvistamento(camera_fb_t* fb, bool forcado = false);

void processarAvistamento(camera_fb_t* fb, bool forcado) {
  if (!fb) return;

  const int64_t agoraEpoch = (int64_t)time(nullptr);

  // Freio ANTES de gastar a chamada. A versão anterior só segurava o envio, e
  // quando a identificação falhava nem isso — então um PIR disparando sozinho
  // a cada 13s virava uma chamada à API a cada 13s, e o iNaturalist começava a
  // resetar a conexão. Visto ao vivo na bancada.
  if (!forcado && ultimaTentativaEpoch > 0 &&
      (agoraEpoch - ultimaTentativaEpoch) < SEGUNDOS_ENTRE_IDENTIFICACOES) {
    Serial.printf("[auto] identifiquei faz %llds, pulo esta pra não torrar a cota\n",
                  (long long)(agoraEpoch - ultimaTentativaEpoch));
    resumo::registrarDecisao(resumo::Motivo::POUPANDO_COTA, "", 0.0f);
    return;
  }
  ultimaTentativaEpoch = agoraEpoch;

  // Acha o bicho comparando os dois quadros e recorta só ele. Esta é a parte
  // que faz o papel do YOLO no pipeline em Python: sem ela, a análise do
  // iNaturalist é gasta numa varanda inteira com um pássaro de 12 pixels no
  // meio. Se não der certo por qualquer motivo, o quadro inteiro vai do mesmo
  // jeito — pior, mas funciona.
  const uint8_t* paraIdentificar = fb->buf;
  size_t tamParaIdentificar = fb->len;
  uint8_t* corte = nullptr;
  size_t corteTam = 0;

  if (quadroAnterior) {
    recorte::Caixa caixa =
        recorte::acharMovimento(quadroAnterior, quadroAnteriorTam, fb->buf,
                                fb->len, fb->width, fb->height);
    if (caixa.valida && recorte::recortar(fb->buf, fb->len, fb->width,
                                          fb->height, caixa, &corte, &corteTam)) {
      Serial.printf("[recorte] bicho em %d,%d de %dx%d (%d pontos mudaram) -> %u bytes\n",
                    caixa.x, caixa.y, caixa.w, caixa.h, caixa.pixelsMudados,
                    (unsigned)corteTam);
      paraIdentificar = corte;
      tamParaIdentificar = corteTam;
    }
  }
  soltarReferencia();

  garantirDNS("api.inaturalist.org");

  // A chamada ao iNaturalist tropeça de vez em quando num erro de TLS no meio
  // da resposta. Uma segunda tentativa quase sempre resolve, e vale muito mais
  // que perder a identificação de um pássaro que já foi fotografado.
  inaturalist::Resultado r;
  for (int tentativa = 1; tentativa <= 2; tentativa++) {
    r = inaturalist::identificar(paraIdentificar, tamParaIdentificar);
    if (r.estado != inaturalist::Estado::FALHA_DE_REDE) break;
    if (tentativa < 2) {
      Serial.println("[inat] falha de rede, tento de novo em 2s");
      delay(2000);
    }
  }

  if (r.estado == inaturalist::Estado::TOKEN_EXPIRADO ||
      r.estado == inaturalist::Estado::SEM_TOKEN) {
    pedirTokenNovo();
    r = inaturalist::identificar(paraIdentificar, tamParaIdentificar);
  }

  // Daqui pra frente só o quadro inteiro importa: ele é o que vai pro Telegram,
  // porque você quer ver a cena, não um retângulo sem contexto.
  if (corte) {
    free(corte);
    corte = nullptr;
    paraIdentificar = nullptr;
  }

  // Mesmo sem conseguir identificar, a foto vale: é ela que te diz o que a
  // câmera viu e por que o palpite não veio.
  // A ordem desta decisão já esteve errada e vale explicar por quê.
  //
  // Antes eu checava "é ave?" ANTES de olhar a confiança, então um palpite de
  // "Ser Humano com 2%" virava "é um humano identificado, fica quieto". Mas 2%
  // não identifica coisa nenhuma — isso é "não sei", e não sei é outro caso.
  //
  // Agora: só confio no palpite se ele passar da confiança mínima. Se passar e
  // não for ave, aí sim fico quieto (na varanda passa gente e gato, e ninguém
  // quer foto disso). Se não passar, mando a foto dizendo que não soube — é o
  // que o firmware antigo fazia, e o Rafael sentiu falta na hora: sem isso, não
  // dá pra distinguir "não passou bicho" de "a placa morreu".
  bool avisar = false;
  String legenda;

  const bool confiavel =
      r.estado == inaturalist::Estado::OK && r.confianca >= CONFIANCA_MINIMA;

  if (r.estado == inaturalist::Estado::OK) {
    Serial.printf("[auto] palpite: %s [%s] %.0f%%\n", r.nomeComum.c_str(),
                  r.grupo.c_str(), r.confianca * 100);
  }

  if (forcado) {
    // Pediram a foto: ela vai, seja lá o que a câmera tenha visto.
    avisar = true;
    legenda = "📸 Foto pedida no grupo";
    if (confiavel) {
      legenda += "\n" + r.nomeComum + " (" +
                 String((int)roundf(r.confianca * 100)) + "%)";
    } else if (r.estado == inaturalist::Estado::OK) {
      legenda += "\nPalpite fraco: " + r.nomeComum + " (" +
                 String((int)roundf(r.confianca * 100)) + "%)";
    } else {
      legenda += "\nNada identificável no quadro";
    }
    String h = horarioAgora();
    if (h.length()) legenda += "\nHorario: " + h;
  } else if (confiavel && r.ehAve()) {
    avisar = true;
    legenda = montarLegenda(r);
  } else if (confiavel) {
    Serial.printf("[auto] é %s e não é ave, fico quieto\n", r.nomeComum.c_str());
    resumo::registrarDecisao(resumo::Motivo::NAO_E_AVE, r.nomeComum, r.confianca);
  } else {
#if AVISAR_SEM_IDENTIFICAR
    avisar = true;
    legenda = "Movimento detectado, mas não soube dizer a espécie.";
    if (r.estado == inaturalist::Estado::OK) {
      legenda += "\nPalpite fraco: " + r.nomeComum + " (" +
                 String((int)roundf(r.confianca * 100)) + "%)";
    }
    String h = horarioAgora();
    if (h.length()) legenda += "\nHorario: " + h;
    legenda += "\n— direto da camera 🪶";
#else
    Serial.println("[auto] não soube dizer e estou configurado pra ficar quieto");
#endif
  }

  if (!avisar) return;

  // time() conta pelo relógio RTC, que segue correndo no deep sleep, então os
  // intervalos valem de uma acordada pra outra.
  //
  // A regra aqui já foi "10 minutos de silêncio depois de qualquer aviso", e
  // isso estava errado pro uso real: o Rafael mostrou um segundo pássaro
  // minutos depois do primeiro e não recebeu nada. Num comedouro cada visita
  // interessa. O que incomoda é o mesmo bicho pousado rendendo 40 fotos — e
  // isso é contenção POR ESPÉCIE, não por tempo.
  const int64_t agora = agoraEpoch;
  const int64_t desdeUltimo = ultimoAvisoEpoch > 0 ? agora - ultimoAvisoEpoch : 999999;
  const bool mesmaEspecie = (r.taxonId > 0 && r.taxonId == ultimaEspecieId);

  if (!forcado && desdeUltimo < SEGUNDOS_ENTRE_AVISOS) {
    Serial.printf("[auto] avisei faz %llds, piso de %ds entre avisos\n",
                  (long long)desdeUltimo, SEGUNDOS_ENTRE_AVISOS);
    resumo::registrarDecisao(resumo::Motivo::CEDO_DEMAIS, r.nomeComum, r.confianca);
    return;
  }
  if (!forcado && mesmaEspecie &&
      desdeUltimo < (int64_t)SEGUNDOS_ENTRE_AVISOS_MESMA_ESPECIE) {
    Serial.printf("[auto] já avisei %s faz %llds, segurando (espécie diferente passaria)\n",
                  r.nomeComum.c_str(), (long long)desdeUltimo);
    resumo::registrarDecisao(resumo::Motivo::MESMA_ESPECIE, r.nomeComum, r.confianca);
    return;
  }

  const bool enviou = enviarFotoComRetry(fb->buf, fb->len, legenda);
  resumo::registrarDecisao(enviou ? resumo::Motivo::ENVIADA
                                  : resumo::Motivo::FALHOU_ENVIO,
                           r.nomeComum, r.confianca);
  if (enviou) {
    ultimoAvisoEpoch = agora;
    if (confiavel && r.ehAve()) {
      ultimaEspecieId = r.taxonId;
      resumo::registrar(r.taxonId, r.nomeComum);
      // Arquiva no site DEPOIS do Telegram: o aviso no celular não espera o
      // histórico. Se falhar, perdeu-se um registro, não o aviso.
      servidor::enviar(fb->buf, fb->len, r.nomeComum, r.nomeCientifico, r.confianca);
      // Veio um pássaro: fica de vigília em vez de dormir, pro próximo não
      // pagar de novo o preço de acordar e conectar.
      vigiliaAteMs = millis() + (unsigned long)SEGUNDOS_DE_VIGILIA_APOS_AVE * 1000UL;
      Serial.printf("[auto] foto e espécie enviadas; fico de vigília %ds\n",
                    SEGUNDOS_DE_VIGILIA_APOS_AVE);
    } else {
      Serial.println("[auto] foto enviada (sem espécie)");
    }
  }
}

// Dispara um ciclo autônomo inteiro na hora, sem depender de movimento.
//
// Nasceu de uma dor concreta de bancada: pra testar qualquer coisa era preciso
// passar a mão na frente do PIR e torcer. Com isto dá pra abrir no navegador e
// ver o ciclo rodar. Na varanda serve pra confirmar que a placa ainda
// identifica, sem ter que esperar passar bicho.
void handleTestar() {
  Serial.println("[teste] ciclo disparado pelo navegador");
  camera_fb_t* fb = capturarAgora();
  if (!fb) {
    server.send(500, "text/plain", "a camera nao devolveu quadro");
    return;
  }
  processarAvistamento(fb);
  esp_camera_fb_return(fb);
  server.send(200, "text/plain",
              "ciclo rodado. Veja a serial pro recorte e o Telegram pro aviso.\n");
}
#endif  // MODO_AUTONOMO

void setup() {
  Serial.begin(115200);
  delay(1000);

  // Antes de qualquer coisa que leia a hora: o fuso não sobrevive ao sono.
  configurarFuso();

  // Depois do deep sleep o pino continua em modo RTC, com o pulldown que o
  // goToSleep() armou pra poder acordar por ext0. Sem devolver ele pro modo
  // normal, digitalRead() lê esse pulldown e não o sensor — e aí TODO
  // despertar parece fantasma. Isso custou um teste inteiro pra achar.
  rtc_gpio_deinit(PIR_GPIO_NUM);

  // Pulldown interno: evita leitura de HIGH por ruído caso o fio do PIR
  // alguma hora se solte (pino flutuando cai pra LOW em vez de oscilar).
  pinMode(PIR_GPIO_NUM, INPUT_PULLDOWN);
  logWakeupReason();

  bootMs = millis();
  lastMotionMs = bootMs;

  setupCamera();

#if MODO_AUTONOMO
  telegram::configurar(TELEGRAM_BOT_TOKEN, TELEGRAM_CHAT_ID);

  // Só registra a suspeita de ruído. NÃO volta a dormir por causa dela:
  // perder um pássaro de verdade é muito pior do que gastar uma foto à toa,
  // ainda mais com a placa na tomada. Se um dia ela for pra bateria e o grupo
  // encher de foto de vento, é aqui que se troca por um goToSleep().
  despertarFantasma();

  // ===== A ORDEM AQUI É O PONTO DO PROJETO =====
  // Antes a placa ligava o Wi-Fi e só depois tirava a foto, o que levava de 15
  // a 20 segundos. Nenhum pássaro fica 20 segundos parado esperando: a foto
  // saía do lugar onde o bicho ESTAVA. Agora a foto sai cerca de 1 segundo
  // depois do PIR disparar, e o JPEG espera na PSRAM enquanto a rede sobe.
  camera_fb_t* quadro = nullptr;
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0) {
    quadro = capturarAgora();
    Serial.printf("[auto] foto tirada %lums depois do boot\n",
                  (unsigned long)(millis() - bootMs));
  }
#endif

  if (!conectarWifi()) {
    Serial.println("Nenhuma rede conhecida respondeu, voltando a dormir pra economizar bateria.");
#if MODO_AUTONOMO
    if (quadro) esp_camera_fb_return(quadro);
#endif
    goToSleep();
  }

  // Sem isso, o Wi-Fi entra em modo de economia de energia e cada captura
  // HTTP fica progressivamente mais lenta até travar.
  WiFi.setSleep(false);

#if MODO_AUTONOMO
  sincronizarHora();

  if (quadro) {
    processarAvistamento(quadro);
    esp_camera_fb_return(quadro);
    quadro = nullptr;
  }

  // Despertar só pra ler o grupo: confere e volta a dormir, sem gastar foto.
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER) {
    garantirDNS("api.telegram.org");
    const telegram::Comandos pedidos = telegram::procurarComandos(0);
    if (pedidos.pediuResumo) {
      Serial.println("[telegram] pediram /resumo no grupo");
      enviarMensagemComRetry(resumo::montar());
    }
    if (pedidos.pediuStatus) {
      Serial.println("[telegram] pediram /status no grupo");
      enviarMensagemComRetry(resumo::montarStatus(SEGUNDOS_ENTRE_AVISOS,
                                                  SEGUNDOS_ENTRE_AVISOS_MESMA_ESPECIE,
                                                  ultimoAvisoEpoch));
    }
    if (pedidos.pediuFoto) {
      Serial.println("[telegram] pediram /foto no grupo");
      camera_fb_t* sobDemanda = capturarAgora();
      if (sobDemanda) {
        processarAvistamento(sobDemanda, /*forcado=*/true);
        esp_camera_fb_return(sobDemanda);
      } else {
        enviarMensagemComRetry("Pediram foto, mas a câmera não respondeu.");
      }
    } else {
      Serial.println("[sleep] nada a fazer neste despertar de timer");
    }
    goToSleep();
  }
#endif

  server.on("/", handleRoot);
  server.on("/capture", handleCapture);
  server.on("/pir", handlePir);
  server.on("/status", handleStatus);
  server.on("/keepalive", handleKeepalive);
#if MODO_AUTONOMO
  server.on("/testar", handleTestar);
#endif
  server.begin();

  // O cronômetro de dormir reinicia AQUI, e não no boot.
  //
  // Contando do boot, ligar o Wi-Fi (até 15s) mais sincronizar a hora já
  // consumiam os 10 segundos inteiros, e a placa dormia no mesmo segundo em
  // que o servidor subia — visto na serial. Na prática o dashboard nunca
  // conseguia falar com ela, e depois de um avistamento (que leva uns 25s de
  // API) era pior ainda. O prazo só faz sentido a partir do momento em que ela
  // está de fato atendendo.
  lastMotionMs = millis();
  Serial.println("Servidor HTTP no ar. Capture em /capture, ciclo de teste em /testar");
}

void loop() {
  server.handleClient();

  bool pirAlto = digitalRead(PIR_GPIO_NUM) == HIGH;
  if (pirAlto) {
    lastMotionMs = millis();
    if (!pirEstavaAlto) {
      Serial.println("[pir] movimento detectado!");
#if MODO_AUTONOMO
      // Já estava acordada e passou bicho de novo: captura na hora. O
      // intervalo entre avisos lá dentro é que impede virar spam.
      camera_fb_t* fb = capturarAgora();
      if (fb) {
        processarAvistamento(fb);
        esp_camera_fb_return(fb);
      }
#endif
    }
  } else if (pirEstavaAlto) {
    Serial.println("[pir] movimento parou");
  }
  pirEstavaAlto = pirAlto;

  unsigned long now = millis();
  bool semMovimentoHaTempoDemais = (now - lastMotionMs) > HANGOVER_MS;
  bool acordadoHaTempoDemais = (now - bootMs) > MAX_AWAKE_MS;

#if MODO_AUTONOMO
  // Olhar o grupo de vez em quando enquanto está acordada: o Wi-Fi já está no
  // ar, e sem isto um "/foto" mandado durante a vigília só seria visto minutos
  // depois, quando ela finalmente dormisse e acordasse pelo timer.
  //
  // ISTO PRECISA VIR ANTES do desvio da sessão ao vivo logo abaixo. Estava
  // depois, e o efeito era perverso: com a janela ao vivo aberta — exatamente
  // quando a pessoa está de olho e mais propensa a mandar um comando — a placa
  // saía do loop antes de chegar aqui e ignorava o grupo por completo. Quem
  // pedia /resumo não recebia nada e concluía que a placa estava lenta.
  static unsigned long ultimaOlhadaMs = 0;
  if (millis() - ultimaOlhadaMs > 15000UL) {
    ultimaOlhadaMs = millis();
    const telegram::Comandos pedidosAcordada = telegram::procurarComandos(0);
    if (pedidosAcordada.pediuResumo) {
      Serial.println("[telegram] pediram /resumo (estava acordada)");
      enviarMensagemComRetry(resumo::montar());
    }
    if (pedidosAcordada.pediuStatus) {
      Serial.println("[telegram] pediram /status (estava acordada)");
      enviarMensagemComRetry(resumo::montarStatus(SEGUNDOS_ENTRE_AVISOS,
                                                  SEGUNDOS_ENTRE_AVISOS_MESMA_ESPECIE,
                                                  ultimoAvisoEpoch));
    }
    if (pedidosAcordada.pediuFoto) {
      Serial.println("[telegram] pediram /foto (estava acordada)");
      camera_fb_t* sobDemanda = capturarAgora();
      if (sobDemanda) {
        processarAvistamento(sobDemanda, /*forcado=*/true);
        esp_camera_fb_return(sobDemanda);
      }
    }
  }
#endif

  // Enquanto alguém estiver assistindo pelo dashboard, as duas condições acima
  // ficam suspensas — senão a janela ao vivo morreria 10s depois do bicho sair
  // do quadro, que é justamente quando a pessoa ainda está olhando. O que
  // limita a sessão são o vencimento do keepalive e o MAX_LIVE_MS, os dois
  // dentro de sessaoAoVivoAtiva().
  if (sessaoAoVivoAtiva()) {
    return;
  }

  // Vigília depois de um pássaro: segura o sono pra que o próximo seja
  // fotografado e enviado em segundos, e não nos ~15s de acordar e conectar.
  if (vigiliaAteMs && (long)(millis() - vigiliaAteMs) < 0) {
    return;
  }
  vigiliaAteMs = 0;

  if (semMovimentoHaTempoDemais || acordadoHaTempoDemais) {
    goToSleep();
  }
}
