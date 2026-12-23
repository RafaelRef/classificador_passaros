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

RTC_DATA_ATTR Motivo  r_motivo = Motivo::NENHUMA;
RTC_DATA_ATTR int64_t r_decisaoEm = 0;
RTC_DATA_ATTR char    r_decisaoEspecie[TAM_NOME] = {0};
RTC_DATA_ATTR float   r_decisaoConfianca = 0.0f;

namespace {

String haQuantoTempo(int64_t epoch, time_t agora) {
  if (epoch <= 0) return String();
  const int64_t s = (int64_t)agora - epoch;
  if (s < 60) return "há " + String((int)s) + "s";
  if (s < 3600) return "há " + String((int)(s / 60)) + " min";
  return "há " + String((int)(s / 3600)) + "h";
}

}  // namespace

void registrarDecisao(Motivo m, const String& especie, float confianca) {
  const time_t agora = time(nullptr);
  r_motivo = m;
  r_decisaoEm = relogioConfere(agora) ? (int64_t)agora : 0;
  r_decisaoConfianca = confianca;
  snprintf(r_decisaoEspecie, TAM_NOME, "%s", especie.c_str());
}

String montarStatus(int segEntreAvisos, int segMesmaEspecie, int64_t ultimoAvisoEpoch) {
  const time_t agora = time(nullptr);
  String t = "🔎 Estado da câmera";

  if (r_motivo == Motivo::NENHUMA) {
    t += "\n\nAinda não analisei nada desde que fui ligada.";
    return t;
  }

  t += "\n\nÚltima vez que algo se mexeu: " + haQuantoTempo(r_decisaoEm, agora);
  if (r_decisaoEspecie[0] != '\0') {
    t += "\n   Achei que era: " + String(r_decisaoEspecie);
    if (r_decisaoConfianca > 0.0f) {
      t += " (" + String((int)roundf(r_decisaoConfianca * 100)) + "%)";
    }
  }

  t += "\n   ";
  switch (r_motivo) {
    case Motivo::ENVIADA:
      t += "✅ Mandei a foto aqui no grupo.";
      break;
    case Motivo::NAO_E_AVE:
      t += "🤫 Fiquei quieta: reconheci com confiança e não é ave. "
           "É de propósito, pra não encher o grupo quando passa gente ou gato.";
      break;
    case Motivo::CEDO_DEMAIS:
      t += "⏳ Fiquei quieta: avisei faz menos de " + String(segEntreAvisos) + "s.";
      break;
    case Motivo::MESMA_ESPECIE:
      t += "⏳ Fiquei quieta: era a mesma espécie do aviso anterior, e o "
           "intervalo pra repetir é de " + String(segMesmaEspecie) + "s.";
      break;
    case Motivo::POUPANDO_COTA:
      t += "💤 Nem cheguei a perguntar a espécie: tem um intervalo mínimo "
           "entre consultas, pra não estourar a cota diária do iNaturalist.";
      break;
    case Motivo::FALHOU_ENVIO:
      t += "⚠️ Tentei mandar e o envio falhou, mesmo depois de 3 tentativas.";
      break;
    default:
      t += "(motivo desconhecido)";
      break;
  }

  if (ultimoAvisoEpoch > 0 && relogioConfere(agora)) {
    t += "\n\nÚltimo aviso enviado: " + haQuantoTempo(ultimoAvisoEpoch, agora);
    const int64_t desde = (int64_t)agora - ultimoAvisoEpoch;
    if (desde < segEntreAvisos) {
      t += "\nPróximo liberado em: " + String((int)(segEntreAvisos - desde)) + "s";
    } else {
      t += "\nPróximo aviso: liberado";
    }
  }

  return t;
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
