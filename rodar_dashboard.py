"""Sobe o dashboard a partir da raiz do projeto, venha de onde vier a chamada.

Existe porque a sessão de trabalho abre numa pasta antiga do projeto, e
`python -m src.dashboard` importa o `src` do diretório ATUAL — o que fazia
subir silenciosamente o dashboard errado, sem as rotas novas. Chamando este
arquivo por caminho absoluto, o Python coloca a pasta DELE no início do
sys.path, e aí o `src` importado é sempre o certo.
"""
import pathlib
import runpy
import sys

raiz = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(raiz))
runpy.run_module("src.dashboard", run_name="__main__")
