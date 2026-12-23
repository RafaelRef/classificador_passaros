"""Janela ao vivo da câmera da varanda, com as caixas do YOLO.

Pra que serve
-------------
Abrir no VS Code, apertar Run, e ver a câmera do ESP32-CAM em tempo real com um
retângulo em volta do que o YOLO achar, pra acompanhar o funcionamento do
projeto enquanto o computador está ligado.

Não altera NADA no ESP32
------------------------
Este programa só conversa com a placa pelos endereços que o firmware já
publica: /capture (uma foto), /keepalive (segura o sono) e /status. Nenhuma
linha do firmware precisa mudar, e o ciclo normal continua rodando por baixo —
se um pássaro aparecer enquanto a janela está aberta, a placa fotografa,
identifica e manda no Telegram do mesmo jeito.

O que ele NÃO consegue fazer, e por quê
---------------------------------------
1. A placa dorme. Ela só fica acordada ~10s depois de um movimento, então pra
   ter imagem contínua este programa precisa pedir /keepalive de tempos em
   tempos. Isso o firmware já aceita — mas ele limita cada sessão ao vivo a 5
   minutos e só libera outra depois que a placa reinicia (o que acontece
   sozinho na próxima vez que ela acorda). Então a janela funciona em blocos de
   até 5 minutos, com pausas no meio, e não como uma câmera de segurança
   ininterrupta. Esse teto é do firmware, de propósito, pra placa não ficar
   ligada horas a fio esquentando no pilar da varanda.

2. O YOLO não sabe espécies. Ele foi treinado no COCO e reconhece "bird",
   "cat", "dog", "person" — a caixa é dele, mas o nome do pássaro não. Quem diz
   "Bem-te-vi" é o iNaturalist, que leva uns 8 segundos por consulta e tem cota
   diária. Então não dá pra identificar espécie quadro a quadro: aqui o YOLO
   desenha a caixa na hora, e quando ele vê um pássaro o programa dispara UMA
   consulta de espécie (no máximo a cada SEGUNDOS_ENTRE_ESPECIES) e mantém esse
   nome na tela enquanto o bicho estiver no quadro.

3. A janela abre do lado de fora. O VS Code não embute janela de OpenCV: ela
   aparece como uma janela separada do sistema. Aperte Q ou ESC nela pra sair.

Uso
---
    python ver_ao_vivo.py                 # com identificação de espécie
    python ver_ao_vivo.py --sem-especie   # só YOLO, sem gastar cota
"""

from __future__ import annotations

import argparse
import os
import pathlib
import queue
import sys
import threading
import time

def achar_projeto() -> pathlib.Path:
    """Descobre onde estÃ¡ o projeto, mesmo com este arquivo copiado pra longe.

    Normalmente Ã© a pasta deste arquivo. Mas uma cÃ³pia solta â na pasta de
    downloads, por exemplo â nÃ£o tem o src/ do lado, e sem isto o programa
    morreria num ImportError que nÃ£o explica nada. EntÃ£o ele procura o projeto
    nos lugares onde ele costuma estar antes de desistir.
    """
    aqui = pathlib.Path(__file__).resolve().parent
    if (aqui / "src" / "detector.py").exists():
        return aqui

    candidatos = []
    forcado = os.getenv("PASSAROS_RAIZ")
    if forcado:
        candidatos.append(pathlib.Path(forcado))
    casa = pathlib.Path.home()
    for meio in ("OneDrive/Área de Trabalho", "Área de Trabalho", "Desktop", "."):
        for nome in ("classificador de passaros V2", "classificador_passaros"):
            candidatos.append(casa / meio / nome)

    for c in candidatos:
        if (c / "src" / "detector.py").exists():
            print(f"(rodando de fora do projeto; usando {c})")
            return c

    print("Não achei a pasta do projeto a partir deste arquivo.")
    print("Roda a cópia que está dentro do projeto, ou aponta o caminho:")
    print(r"  set PASSAROS_RAIZ=C:\caminho\do\projeto")
    raise SystemExit(1)


RAIZ = achar_projeto()
sys.path.insert(0, str(RAIZ))

import cv2  # noqa: E402
import numpy as np  # noqa: E402

try:
    from dotenv import load_dotenv

    load_dotenv(RAIZ / ".env")
except ImportError:  # pragma: no cover
    pass

from src.detector import AnimalDetector  # noqa: E402
from src.esp32cam import ESP32Cam  # noqa: E402

# Pedir /keepalive bem antes dos 10s de HANGOVER_MS do firmware: se um pedido
# se perder no Wi-Fi, ainda sobra margem pra placa não dormir no meio da sessão.
SEGUNDOS_ENTRE_KEEPALIVE = 4.0

# Teto de consultas de espécie. O iNaturalist leva ~8s e tem cota: uma a cada
# 15s é suficiente pra acompanhar quem está no comedouro sem torrar o dia.
SEGUNDOS_ENTRE_ESPECIES = 15.0

# Quanto tempo o nome da espécie continua na tela depois da última vez que o
# YOLO viu um pássaro. Sem isso o rótulo sumiria a cada quadro em que a
# detecção pisca.
SEGUNDOS_MOSTRANDO_ESPECIE = 20.0

JANELA = "Passaros da varanda — ao vivo"

VERDE = (80, 220, 100)
CINZA = (160, 160, 160)
AMARELO = (60, 220, 240)
VERMELHO = (80, 80, 240)
BRANCO = (240, 240, 240)
PRETO = (20, 20, 20)


def limpar_token(bruto: str) -> str:
    """Aceita o token colado de qualquer jeito plausível.

    A página do iNaturalist devolve um JSON — {"api_token":"eyJ..."} — e é
    natural copiar o bloco inteiro em vez de só o miolo. Também é fácil sobrar
    aspas ou um "Bearer" na frente. Nada disso é erro de quem colou, então o
    programa desembrulha em vez de dar 401 e culpar o token.
    """
    t = (bruto or "").strip()
    if not t:
        return ""
    if t.startswith("{"):
        try:
            import json

            t = str(json.loads(t).get("api_token", "")).strip()
        except (ValueError, AttributeError):
            pass
    t = t.strip().strip('"').strip("'").strip()
    if t.lower().startswith("bearer "):
        t = t[7:].strip()
    return t


def texto(img, s, xy, cor=BRANCO, escala=0.5, grossura=1):
    """Escreve com um contorno escuro atrás, pra ler em cima de qualquer fundo."""
    cv2.putText(img, s, xy, cv2.FONT_HERSHEY_SIMPLEX, escala, PRETO, grossura + 2,
                cv2.LINE_AA)
    cv2.putText(img, s, xy, cv2.FONT_HERSHEY_SIMPLEX, escala, cor, grossura,
                cv2.LINE_AA)


class Especiador:
    """Consulta o iNaturalist numa thread, pra janela não travar 8 segundos."""

    def __init__(self):
        from src.identify import build_identifier
        from src.token_store import TokenStore

        caminho = os.getenv("INATURALIST_TOKEN_PATH", "data/inaturalist_token.txt")
        loja = TokenStore(RAIZ / caminho,
                          initial_token=limpar_token(os.getenv("INATURALIST_TOKEN", "")))

        # Sem token, toda consulta voltaria 401 e a janela ficaria piscando erro
        # a cada 15 segundos sem dizer o motivo. O token do iNaturalist vence em
        # ~24h, e quem costuma recebê-lo é a placa (pelo /token no grupo do
        # Telegram) — o computador pode muito bem nunca ter visto um.
        if not (loja.get() or "").strip():
            raise RuntimeError(
                "sem token do iNaturalist. Pega um em "
                "https://www.inaturalist.org/users/api_token e poe no .env "
                "como INATURALIST_TOKEN=... (vence em ~24h)"
            )
        self._identificador = build_identifier(
            os.getenv("IDENTIFY_BACKEND", "inaturalist"),
            inaturalist_token_provider=loja.get,
        )
        self._pedidos: queue.Queue = queue.Queue(maxsize=1)
        self.resultado: str | None = None
        self.resultado_em: float = 0.0
        self.erro: str | None = None
        self._ultima_consulta = 0.0
        threading.Thread(target=self._rodar, daemon=True).start()

    def talvez_pedir(self, frame: np.ndarray) -> None:
        agora = time.monotonic()
        if agora - self._ultima_consulta < SEGUNDOS_ENTRE_ESPECIES:
            return
        if self._pedidos.full():
            return
        self._ultima_consulta = agora
        self._pedidos.put(frame.copy())

    def _rodar(self) -> None:
        while True:
            frame = self._pedidos.get()
            try:
                ident = self._identificador.identify(frame)
            except Exception as e:  # token vencido, rede fora, etc.
                self.erro = f"{type(e).__name__}: {e}"[:60]
                continue
            self.erro = None
            if ident is None:
                self.resultado = "nao identificado"
            else:
                pct = int(round(ident.confidence * 100))
                self.resultado = f"{ident.species_common_name} ({pct}%)"
            self.resultado_em = time.monotonic()


class Guardiao:
    """Segura o sono da placa numa thread, e conta o que o firmware devolve."""

    def __init__(self, cam: ESP32Cam):
        self.cam = cam
        self.estado: dict = {}
        self.teto_batido = False
        threading.Thread(target=self._rodar, daemon=True).start()

    def _rodar(self) -> None:
        while True:
            try:
                resp = self.cam.keepalive()
                # O firmware responde 409 quando a sessão ao vivo bateu os 5
                # minutos, e o esp32cam.py traduz isso pra estado "teto". Não
                # adianta insistir: só libera no próximo boot da placa.
                self.teto_batido = resp.get("estado") == "teto"
                if resp.get("estado") == "acordado":
                    self.estado = resp
            except Exception:
                pass
            time.sleep(SEGUNDOS_ENTRE_KEEPALIVE)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sem-especie", action="store_true",
                    help="só as caixas do YOLO, sem consultar o iNaturalist")
    ap.add_argument("--url", default=os.getenv("ESP32_CAM_URL", ""),
                    help="URL de captura da placa (padrão: ESP32_CAM_URL do .env)")
    args = ap.parse_args()

    if not args.url:
        print("Falta o endereço da placa. Põe ESP32_CAM_URL no .env, por exemplo:")
        print("  ESP32_CAM_URL=http://192.168.15.62/capture")
        print("ou roda com --url http://192.168.15.62/capture")
        return 1

    cam = ESP32Cam(args.url)
    print(f"placa: {cam.base_url}")
    print("carregando o YOLO (demora uns segundos na primeira vez)...")
    detector = AnimalDetector(ignore_humans=False)   # aqui queremos ver tudo
    print(f"YOLO pronto, rodando em {detector.device}")

    especiador = None
    if not args.sem_especie:
        try:
            especiador = Especiador()
            print("identificação de espécie ligada")
        except Exception as e:
            print(f"AVISO: {e}")
            print("       seguindo só com as caixas do YOLO.")
            especiador = None

    guardiao = Guardiao(cam)
    cv2.namedWindow(JANELA, cv2.WINDOW_NORMAL)

    ultimo_passaro = 0.0
    quadros = 0
    t_fps = time.monotonic()
    fps = 0.0
    sem_imagem_desde: float | None = None

    print("janela aberta — Q ou ESC pra sair")
    try:
        while True:
            jpeg = cam.frame()

            if jpeg is None:
                # Placa dormindo, ou o teto de 5 minutos bateu. Mostra o porquê
                # em vez de fechar: ela volta sozinha no próximo despertar.
                if sem_imagem_desde is None:
                    sem_imagem_desde = time.monotonic()
                espera = int(time.monotonic() - sem_imagem_desde)
                tela = np.zeros((400, 640, 3), dtype=np.uint8)
                if guardiao.teto_batido:
                    texto(tela, "A placa atingiu o teto de 5 min ao vivo.", (24, 170),
                          AMARELO, 0.6)
                    texto(tela, "Ela so libera outra sessao depois de reiniciar,", (24, 200), BRANCO)
                    texto(tela, "o que acontece sozinho no proximo despertar.", (24, 224), BRANCO)
                else:
                    texto(tela, "Placa dormindo — esperando ela acordar...", (24, 180),
                          AMARELO, 0.6)
                    texto(tela, "Ela acorda por movimento, ou pelo timer a cada 60s.", (24, 212), BRANCO)
                texto(tela, f"ha {espera}s", (24, 260), CINZA)
                texto(tela, "Q ou ESC pra sair", (24, 370), CINZA, 0.45)
                cv2.imshow(JANELA, tela)
                if cv2.waitKey(300) & 0xFF in (ord("q"), 27):
                    break
                continue

            sem_imagem_desde = None
            frame = cv2.imdecode(np.frombuffer(jpeg, dtype=np.uint8), cv2.IMREAD_COLOR)
            if frame is None:
                continue

            deteccoes = detector.detect(frame)
            tem_passaro = any(d.class_name == "bird" for d in deteccoes)
            if tem_passaro:
                ultimo_passaro = time.monotonic()
                if especiador is not None:
                    especiador.talvez_pedir(frame)

            for d in deteccoes:
                x, y, w, h = d.box
                eh_passaro = d.class_name == "bird"
                cor = VERDE if eh_passaro else CINZA
                cv2.rectangle(frame, (x, y), (x + w, y + h), cor, 2)

                rotulo = f"{d.class_name} {int(round(d.confidence * 100))}%"
                # O nome da espécie vai só na caixa do pássaro: pendurá-lo num
                # gato seria mentira, já que a consulta é da cena inteira.
                if eh_passaro and especiador is not None and especiador.resultado:
                    if time.monotonic() - especiador.resultado_em < SEGUNDOS_MOSTRANDO_ESPECIE:
                        rotulo = f"{especiador.resultado}"
                texto(frame, rotulo, (x, max(16, y - 8)), cor, 0.55, 2)

            quadros += 1
            if time.monotonic() - t_fps >= 1.0:
                fps = quadros / (time.monotonic() - t_fps)
                quadros = 0
                t_fps = time.monotonic()

            estado = guardiao.estado
            linha = f"AO VIVO  {fps:.1f} fps  {frame.shape[1]}x{frame.shape[0]}"
            restante = estado.get("ao_vivo_restante_s") or estado.get("live_restante_s")
            if restante:
                linha += f"  |  sessao: {int(restante)}s"
            texto(frame, linha, (12, 24), VERDE if tem_passaro else BRANCO, 0.55, 2)

            if especiador is not None:
                if especiador.erro:
                    texto(frame, f"especie: {especiador.erro}", (12, 48), VERMELHO)
                elif especiador.resultado:
                    idade = int(time.monotonic() - especiador.resultado_em)
                    texto(frame, f"ultima especie: {especiador.resultado} (ha {idade}s)",
                          (12, 48), AMARELO)
            if ultimo_passaro and time.monotonic() - ultimo_passaro < 3:
                texto(frame, "passaro no quadro", (12, frame.shape[0] - 14), VERDE, 0.55, 2)

            cv2.imshow(JANELA, frame)
            if cv2.waitKey(1) & 0xFF in (ord("q"), 27):
                break
    except KeyboardInterrupt:
        pass
    finally:
        cv2.destroyAllWindows()
        print("janela fechada. A placa volta a dormir sozinha em ~10s.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
