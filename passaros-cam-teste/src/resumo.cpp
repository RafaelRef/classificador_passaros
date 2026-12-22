#include "resumo.h"

#include <time.h>

namespace resumo {
namespace {

// Doze espécies num dia já seria um dia e tanto num comedouro de varanda; o
// limite existe só pra reservar o espaço na memória do RTC, que é pequena.
constexpr int MAX_ESPECIES = 12;
constexpr int TAM_NOME = 28;

RTC_DATA_ATTR int32_t  r_taxon[MAX_ESPECIES] = {0};
RTC_DATA_ATTR uint16_t r_vezes[MAX_ESPECIES] = {0};
RTC_DATA_ATTR char     r_nome[MAX_ESPECIES][TAM_NOME] = {{0}};
RTC_DATA_ATTR uint8_t  r_quantas = 0;

RTC_DATA_ATTR uint16_t r_avistamentosHoje = 0;
RTC_DATA_ATTR int32_t  r_chaveDoDia = 0;
RTC_DATA_ATTR int64_t  r_primeiroHoje = 0;
RTC_DATA_ATTR int64_t  r_ultimoHoje = 0;

RTC_DATA_ATTR uint16_t r_avistamentosTotal = 0;
RTC_DATA_ATTR int64_t  r_ligadaDesde = 0;

// Identifica o dia pelo calendário local, não por blocos de 24h desde algum
// marco: o resumo tem que virar à meia-noite de Juqueí.
int32_t chaveDoDia(time_t quando) {
  struct tm t;
  localtime_r(&quando, &t);
  return (int32_t)t.tm_year * 1000 + t.tm_yday;
}

String horaDe(int64_t epoch) {
  if (epoch <= 0) return String();
  time_t q = (time_t)epoch;
  struct tm t;
  localtime_r(&q, &t);
  char buf[8];
  snprintf(buf, sizeof(buf), "%02d:%02d", t.tm_hour, t.tm_min);
  return String(buf);
}

bool relogioConfere(time_t agora) { return agora > 1700000000; }

}  // namespace

void registrar(int taxonId, const String& nomeComum) {
  const time_t agora = time(nullptr);
  if (!relogioConfere(agora)) return;   // sem hora certa não dá pra dizer "hoje"

  if (r_ligadaDesde == 0) r_ligadaDesde = (int64_t)agora;

  // Virou o dia: zera as contas do dia, preserva as de sempre.
  const int32_t hoje = chaveDoDia(agora);
  if (hoje != r_chaveDoDia) {
    r_chaveDoDia = hoje;
    r_quantas = 0;
    r_avistamentosHoje = 0;
    r_primeiroHoje = 0;
    r_ultimoHoje = 0;
  }

  r_avistamentosHoje++;
  r_avistamentosTotal++;
  if (r_primeiroHoje == 0) r_primeiroHoje = (int64_t)agora;
  r_ultimoHoje = (int64_t)agora;

  // Já conhecida? Só soma.
  for (int i = 0; i < r_quantas; i++) {
    if (r_taxon[i] == taxonId) {
      r_vezes[i]++;
      return;
    }
  }

  if (r_quantas >= MAX_ESPECIES) return;   // cheio: conta no total, perde o nome
  r_taxon[r_quantas] = taxonId;
  r_vezes[r_quantas] = 1;
  snprintf(r_nome[r_quantas], TAM_NOME, "%s", nomeComum.c_str());
  r_quantas++;
}

String montar() {
  const time_t agora = time(nullptr);
  if (!relogioConfere(agora)) {
    return "Ainda não sei que horas são, então não consigo fechar o resumo.";
  }

  // Se o dia virou desde o último pássaro, o que está guardado é de ontem.
  const bool doDia = (chaveDoDia(agora) == r_chaveDoDia);

  struct tm t;
  localtime_r(&agora, &t);
  char cabecalho[48];
  snprintf(cabecalho, sizeof(cabecalho), "📊 Resumo de hoje (%02d/%02d)",
           t.tm_mday, t.tm_mon + 1);
  String texto = cabecalho;

  const uint16_t avistamentos = doDia ? r_avistamentosHoje : 0;
  const uint8_t especies = doDia ? r_quantas : 0;

  if (avistamentos == 0) {
    texto += "\n\nNenhum pássaro ainda hoje.";
  } else {
    texto += "\n\n" + String(avistamentos) +
             (avistamentos == 1 ? " avistamento, " : " avistamentos, ") +
             String(especies) +
             (especies == 1 ? " espécie" : " espécies");
    texto += "\n";
    for (int i = 0; i < especies; i++) {
      texto += "\n• " + String(r_nome[i]);
      if (r_vezes[i] > 1) texto += " — " + String(r_vezes[i]) + "x";
    }
    const String primeiro = horaDe(r_primeiroHoje);
    const String ultimo = horaDe(r_ultimoHoje);
    if (primeiro.length() && ultimo.length()) {
      texto += "\n\n";
      texto += (primeiro == ultimo) ? ("Foi às " + primeiro)
                                    : ("Primeiro às " + primeiro +
                                       ", último às " + ultimo);
    }
  }

  // "Desde que foi ligada" e não "desde sempre": tirar da tomada zera.
  if (r_ligadaDesde > 0 && r_avistamentosTotal > avistamentos) {
    const int dias = (int)(((int64_t)agora - r_ligadaDesde) / 86400) + 1;
    texto += "\n\nDesde que foi ligada: " + String(r_avistamentosTotal) +
             (r_avistamentosTotal == 1 ? " avistamento" : " avistamentos");
    texto += " em " + String(dias) + (dias == 1 ? " dia" : " dias");
  }

  return texto;
}

}  // namespace resumo
