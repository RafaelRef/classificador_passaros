# Pássaros App — protótipo (Fase 1, 2 e 3 em andamento)

Protótipo do sistema de identificação automática de pássaros pra varanda da casa
de praia. Dá pra testar com a webcam do computador (Fase 1) ou com o ESP32-CAM de
campo, que já está montado e funcionando (Fase 2 — veja a seção
[Hardware de campo](#hardware-de-campo-esp32-cam) mais abaixo).

## Arquitetura

```
webcam/ESP32-CAM -> detecção de ser vivo (YOLO) -> identificação de espécie -> log (SQLite) -> notificação
   capture.py           detector.py                  identify.py            storage.py         notify.py
```

Cada peça é trocável independente das outras (por isso as classes abstratas em
cada módulo). Isso significa: você pode trocar a webcam pelo ESP32-CAM, ou o
Telegram pelo WhatsApp, depois, sem reescrever o resto.

## Setup

```bash
python3 -m venv .venv
source .venv/bin/activate   # no Windows: .venv\Scripts\activate
pip install -r requirements.txt
cp .env.example .env
```

Rodar em modo 100% de teste (sem nenhuma credencial, só a webcam):

```bash
python -m src.main
```

Isso já valida o pipeline inteiro: câmera liga, detecta quando algo se move na
frente dela, "identifica" (modo mock, sem IA de verdade ainda) e imprime no
terminal + salva no banco (`data/sightings.db`) e a foto (`data/captures/`).

Pra usar o ESP32-CAM de campo em vez da webcam, no `.env`:

```
CAMERA_SOURCE=esp32
ESP32_CAM_URL=http://<ip-da-camera>/capture
```

O IP aparece no Serial Monitor do firmware quando ele conecta no Wi-Fi (veja a
seção [Hardware de campo](#hardware-de-campo-esp32-cam)).

## Ligando a identificação de verdade (iNaturalist)

1. Crie uma conta em [inaturalist.org](https://www.inaturalist.org) (gratuita).
2. Gere um token em https://www.inaturalist.org/users/api_token (válido por
   ~24h).
3. No `.env`: `IDENTIFY_BACKEND=inaturalist` e `INATURALIST_TOKEN=<seu token>`.

O token expira a cada ~24h. Criar uma OAuth Application no iNaturalist pra
automatizar a renovação exige ser "App Owner" aprovado, o que só é liberado
depois de ~2 meses de conta — então em vez disso, a renovação é manual via
Telegram: quando o token expira, o app manda um aviso no grupo, você gera um
token novo (mesmo link do passo 2) e responde no grupo com
`/token SEU_TOKEN_AQUI`. O app salva esse valor em
`data/inaturalist_token.txt` e volta a identificar — sem precisar editar o
`.env` nem reiniciar nada. Precisa do Telegram configurado (próxima seção).

## Ligando a notificação de verdade (Telegram)

1. No Telegram, fale com **@BotFather**, mande `/newbot` e siga o passo a passo.
   Guarde o token que ele te der.
2. Adicione o bot a um grupo com a família (ou converse direto com ele).
3. Mande qualquer mensagem no grupo/chat, depois acesse
   `https://api.telegram.org/bot<SEU_TOKEN>/getUpdates` no navegador pra achar o
   `chat_id`.
4. No `.env`: `NOTIFY_BACKEND=telegram`, `TELEGRAM_BOT_TOKEN=...`,
   `TELEGRAM_CHAT_ID=...`.

## Sobre WhatsApp

Dá pra integrar, mas com um trade-off que vale considerar (ver comentário no
topo de `src/notify.py` para o detalhe completo): a via oficial (Meta Cloud API)
exige verificação de conta Business e aprovação de templates; a via não-oficial
(ex: whatsapp-web.js, em Node.js) é mais rápida de configurar mas roda por fora
do suporte oficial do WhatsApp. Recomendo validar tudo com Telegram primeiro, e
se depois de usar vocês preferirem mesmo WhatsApp, a gente troca só essa peça.

## Hardware de campo (ESP32-CAM)

O ESP32-CAM já está montado e o firmware (pasta `passaros-cam-teste/`, projeto
PlatformIO separado) está funcionando: ele conecta no Wi-Fi de casa e serve uma
foto JPEG a cada chamada em `GET /capture` — é isso que o `ESP32CamSource` em
`src/capture.py` consome.

Por que ESP32-CAM e não um Raspberry Pi: não tem tomada perto da estante (só
Wi-Fi), e o ESP32-CAM consome bem menos energia, então uma bateria + painel
solar pequeno dá conta. Também é programado pela mesma Arduino IDE/PlatformIO
que você já usa.

### Gravando o firmware

```bash
cd passaros-cam-teste
cp include/wifi_credentials.h.example include/wifi_credentials.h
# edite include/wifi_credentials.h com o SSID/senha da sua rede
# (esse arquivo é gitignored, nunca é commitado)

pip install -U platformio   # se ainda não tiver o CLI
pio run -t upload --upload-port /dev/cu.usbserial-XXX   # ajuste a porta
```

Depois de gravar, abra o Serial Monitor (115200 baud) pra pegar o IP que a
câmera recebeu — é esse IP que vai no `ESP32_CAM_URL` do `.env` (ver seção
acima).

### Pegadinhas de hardware já resolvidas

- **Sensor é um OV5640, não o OV2640 padrão.** Nos 20MHz de clock "de fábrica"
  (pensados pro OV2640), o OV5640 esquenta e a imagem fica com um véu
  arroxeado que piora com o tempo. Resolvido baixando `xclk_freq_hz` pra 6MHz
  em `passaros-cam-teste/src/main.cpp` — como bônus, as capturas também
  ficaram mais rápidas e consistentes.
- **Conexões TCP mal fechadas travavam a câmera** depois de algumas capturas
  seguidas. Resolvido fechando a conexão explicitamente
  (`Connection: close` + `client.stop()`) e desligando o modo de economia de
  energia do Wi-Fi (`WiFi.setSleep(false)`).
- Mesmo com isso, a latência de cada `/capture` varia bastante (tipicamente
  0.3–8s) — normal pra antena do AI-Thinker. O `ESP32CamSource` já tem
  timeout de 15s e `main.py` já tolera e re-tenta uma captura que falhe.

### Sensor PIR (deep sleep) — em andamento

Pra economizar bateria de verdade (WiFi+câmera ligados o tempo todo custa
muito mais energia que ficar em sono profundo entre detecções), o firmware já
tem a lógica de deep sleep pronta: acorda quando o PIR (HC-SR501) detecta
movimento, serve capturas por um tempo, e volta a dormir sozinho.

Fiação (direto nos pads do módulo ESP32-CAM, sem precisar de resistor):

| HC-SR501 | ESP32-CAM |
|---|---|
| VCC | 5V |
| GND | GND |
| OUT | GPIO 13 |

**Status: validado e funcionando.** Com os fios soldados direto nos pads do
módulo (em vez de jumpers soltos em protoboard, que tinham o GND mal
compartilhado) e o potenciômetro de sensibilidade do PIR ajustado (estava
sensível demais), o ciclo completo funciona: detecta movimento real, acorda do
deep sleep sozinho e volta a dormir sozinho sem movimento. O endpoint
`GET /pir` (estado bruto do pino) ficou no firmware como ferramenta de
diagnóstico remoto, caso precise depurar de novo no futuro sem acesso físico à
placa.

### Endpoints do firmware

| rota | o que faz |
|---|---|
| `GET /` | texto curto, serve de "você está vivo?" |
| `GET /capture` | um JPEG agora — é o que o `ESP32CamSource` consome |
| `GET /pir` | estado bruto do pino (`HIGH`/`LOW`), diagnóstico |
| `GET /status` | JSON com há quanto tempo está acordado, há quanto tempo sem movimento, em quanto tempo vai dormir, e se há sessão ao vivo em curso |
| `GET/POST /keepalive` | segura ele acordado por mais `LIVE_GRACE_MS`; responde 409 quando a sessão ao vivo bate o teto de `MAX_LIVE_MS` |

`/status` e `/keepalive` existem pro cartão da câmera no dashboard (seção
abaixo). Os três tempos que mandam no sono são constantes no topo do
`main.cpp`: `HANGOVER_MS` (10s sem movimento), `MAX_AWAKE_MS` (2min de teto) e,
só durante uma sessão ao vivo, `LIVE_GRACE_MS` (20s por ping) com `MAX_LIVE_MS`
(5min) de teto absoluto.

## Modo autônomo: a placa sozinha, sem computador

Com `MODO_AUTONOMO 1` no `wifi_credentials.h`, o ESP32 faz o ciclo inteiro sem
nenhum computador no meio:

```
PIR dispara -> foto (~1,6s) -> liga o Wi-Fi -> iNaturalist -> é ave?
                                            -> Telegram com foto + espécie
```

É o modo pra pendurar no pilar da varanda ligado na tomada. O Python e o
dashboard não participam.

**A ordem acima não é detalhe, é o projeto.** A primeira versão ligava o Wi-Fi
antes de fotografar, e entre o PIR disparar e a foto sair passavam uns 20
segundos. Nenhum pássaro fica 20 segundos parado esperando: a foto saía do
lugar onde o bicho esteve. Agora a captura vem primeiro e o JPEG espera na
PSRAM enquanto a rede sobe — medido na placa, 1633 ms do boot até a foto.

Pontos que valem saber:

- **Três quadros são descartados antes do que vale.** O primeiro quadro depois
  do boot sai escuro porque o sensor ainda está ajustando exposição. Na prática
  a foto passou de 9,7 KB para 20-22 KB, e foi o que fez o iNaturalist sair de
  "nenhum táxon sugerido" para identificar de verdade.
- **Dois freios diferentes, não confundir.** `MINUTOS_ENTRE_AVISOS` segura o
  *envio* pro Telegram, pra não encher o grupo. `SEGUNDOS_ENTRE_IDENTIFICACOES`
  (25s) segura a *chamada da API*, e é o que protege a cota quando o PIR fica
  nervoso — no teste de bancada ele disparou sozinho a cada 13 segundos e o
  iNaturalist passou a resetar a conexão.
- **O filtro de despertar fantasma só avisa, não bloqueia.** Ele registra
  quando o pino do PIR já está baixo no boot, mas a foto sai do mesmo jeito:
  perder um pássaro é muito pior do que gastar uma foto à toa, ainda mais com a
  placa na tomada. Numa versão a bateria vale reconsiderar.
- **`rtc_gpio_deinit()` no boot é obrigatório.** O `goToSleep()` arma o pino do
  PIR em modo RTC com pulldown pra poder acordar por ext0, e ele continua assim
  depois de acordar. Sem devolver o pino pro modo normal, `digitalRead()` lê o
  próprio pulldown em vez do sensor, e todo despertar parece fantasma.

- **O token do iNaturalist não é gravado na placa.** Na primeira vez que ela
  roda sem token, manda o link no Telegram e fica um minuto escutando; você
  cola `/token <valor>` no grupo e ela guarda na NVS. Quando o token vence
  (HTTP 401), ela repete isso sozinha.
- **A NVS, e não a memória RTC**, guarda o token: a RTC some se faltar luz.
- **Só `/token` vindo do `TELEGRAM_CHAT_ID` configurado é aceito**, senão
  qualquer um que achasse o bot poderia trocar a credencial da placa.
- **O iNaturalist faz o papel do YOLO**: como o PIR dispara com vento, gato e
  gente, a placa só avisa se o `iconic_taxon_name` vier `Aves` e a confiança
  passar de `CONFIANCA_MINIMA`.
- **Os dois modos convivem.** Mesmo com `MODO_AUTONOMO 1`, os endpoints HTTP
  continuam no ar enquanto a placa está acordada, então o teste de bancada
  pelo dashboard continua funcionando.
- **TLS sem validação de cadeia** (`setInsecure()` em `telegram.cpp` e
  `inaturalist.cpp`). O tráfego vai criptografado, mas não protege contra
  alguém se passando pelo servidor dentro da rede local. A troca por
  `setCACert()` está comentada nos dois arquivos; o custo dela é a placa parar
  sozinha no dia em que o certificado do serviço mudar.

### Duas redes Wi-Fi

O `wifi_credentials.h` aceita duas redes (`WIFI_SSID_1` e `WIFI_SSID_2`). A
placa varre o ar e tenta primeiro a que está por perto, então dá pra deixar a
casa da praia e a de casa salvas e não regravar nada ao viajar.

## Rodando sem parar (sem monitor, anti-spam)

- `HEADLESS=true` no `.env` roda sem abrir a janela de preview da câmera, pra
  deixar o pipeline ligado num servidor ou Raspberry sem tela.
- `NOTIFY_COOLDOWN_MINUTES` (padrão 10): depois de avisar uma espécie no
  Telegram, espera esse tempo antes de avisar a mesma espécie de novo. Todo
  avistamento continua indo pro banco e pro dashboard; só a mensagem espera.
  `0` desliga.
- Se um avistamento der erro (internet caiu, iNaturalist ou Telegram fora do
  ar), o erro aparece no terminal e o app segue pro próximo, sem travar a
  identificação. Se a fila de avistamentos esperando passar de 20, os novos são
  descartados até a rede voltar, pra não estourar a memória.

## Dashboard web

Página somente-leitura que lê direto de `data/sightings.db` — não precisa do
pipeline (`src/main.py`) rodando ao mesmo tempo, só mostra o que já foi
coletado até agora.

```bash
python -m src.dashboard
```

Abre em http://localhost:5050. Horários e agrupamento por dia usam o fuso
de `TIMEZONE` (padrão `America/Sao_Paulo`); o banco guarda tudo em UTC. Mostra avistamentos no período, espécies
diferentes, avistamento mais recente, gráfico de avistamentos por dia
(agrupa por semana/mês automaticamente se o período for muito longo, pra não
virar um gráfico ilegível), ranking de espécies, e a lista de avistamentos
recentes com miniatura da foto, confiança e horário. Tem filtro por data
(atalhos de "Hoje"/"7 dias"/"30 dias"/"Tudo" ou um intervalo customizado).

### A câmera no dashboard

Com `ESP32_CAM_URL` preenchido no `.env`, aparece um cartão no topo da página
com o estado da câmera e, quando ela está acordada, um botão "Ver ao vivo" que
abre uma janela com as capturas se renovando. Sem essa variável, o cartão
simplesmente não existe — quem está mexendo só no dashboard não precisa de
câmera nenhuma.

Enquanto a janela ao vivo está aberta, o navegador chama `/camera/keepalive` a
cada 5s, e isso segura o ESP acordado. **Sem isso a janela duraria 10 segundos**:
é o `HANGOVER_MS` do firmware, que manda dormir assim que o bicho sai da frente
do sensor. Fechar a janela (ou esconder a aba) para os pings, e ele volta a
dormir sozinho. Uma sessão ao vivo dura no máximo 5 minutos, e depois disso o
ESP recusa novos pedidos até dormir e acordar de novo — senão uma aba esquecida
aberta seguraria ele acordado até a bateria acabar.

**Não dá pra acordar a câmera pelo site, e isso não é falta de código.** Em deep
sleep o ESP32 desliga o rádio Wi-Fi e a CPU: não existe nada escutando a rede
pra receber o pedido. A única fonte de despertar armada é o GPIO do PIR, ou
seja, movimento de verdade na frente da câmera. Por isso o cartão nunca afirma
"está dormindo", e sim "sem resposta": da rede, dormindo, sem bateria, travado e
fora do alcance do Wi-Fi são exatamente a mesma coisa.

Se um dia valer a pena acordar remotamente, o caminho é armar também
`esp_sleep_enable_timer_wakeup()` no firmware, pro ESP acordar sozinho de tempos
em tempos e checar se há pedido pendente no servidor. Custa bateria a cada
despertar, mesmo quando ninguém pediu nada — foi por isso que ficou de fora.

> **Em validação.** O software está pronto e testado contra um ESP32 simulado,
> mas o firmware ainda não foi gravado nem testado na placa de verdade. O passo
> a passo pra validar está em [INTEGRACAO-CAMERA.md](INTEGRACAO-CAMERA.md).

### Trabalhando só no dashboard (sem o resto do projeto)

`data/sightings.db` e `data/captures/` são ignorados pelo Git de propósito
(são os dados reais da família) — então um clone novo deste repositório chega
sem nenhum avistamento, e o dashboard ficaria vazio. Pra desenvolver a parte
visual sem precisar do hardware nem dos dados reais (ex: numa outra sessão
do Claude Code, outra máquina, etc):

```bash
git clone https://github.com/RafaelRef/classificador_passaros.git
cd classificador_passaros
python3 -m venv .venv && source .venv/bin/activate
pip install -r requirements.txt   # ou só "pip install flask opencv-python numpy python-dotenv requests", mais rápido, se for mexer só no dashboard
python -m scripts.seed_dashboard_data    # gera ~40 avistamentos + fotos fake em data/
python -m src.dashboard
```

Só mexa em `src/dashboard.py` e `src/templates/dashboard.html` (e, se
precisar de uma consulta nova ao banco, em `src/storage.py`) — esses três
arquivos cobrem o dashboard inteiro. Commitar e dar push nesse repositório
deixa as mudanças prontas pra puxar (`git pull`) em qualquer outra cópia do
projeto, incluindo a que já está rodando com os dados reais.

## Próximos passos (Fase 3 em diante)

- Dimensionar e testar a bateria + painel solar com o consumo real do
  ESP32-CAM em deep sleep.
- Proteção contra intempérie (case) pra deixar o conjunto na varanda.
- Montagem definitiva no local de observação + teste prolongado.
- Deploy do pipeline rodando continuamente perto da câmera (ou num servidor,
  puxando imagens do ESP32-CAM pela rede).
