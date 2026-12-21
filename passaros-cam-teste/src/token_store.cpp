#include "token_store.h"
#include <Preferences.h>

namespace {
// O namespace da NVS tem limite de 15 caracteres.
const char* NVS_NAMESPACE = "passaros";
const char* CHAVE_TOKEN = "inat_token";
}  // namespace

namespace token_store {

String ler() {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, /*readOnly=*/true)) {
    // Namespace ainda não existe (primeira vez que a placa roda).
    return String();
  }
  String token = prefs.getString(CHAVE_TOKEN, "");
  prefs.end();
  return token;
}

bool salvar(const String& token) {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, /*readOnly=*/false)) {
    Serial.println("[token] nao consegui abrir a NVS pra gravar");
    return false;
  }
  size_t escritos = prefs.putString(CHAVE_TOKEN, token);
  prefs.end();
  if (escritos == 0) {
    Serial.println("[token] a gravacao na NVS falhou");
    return false;
  }
  Serial.printf("[token] token novo salvo (%u caracteres)\n", token.length());
  return true;
}

void limpar() {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, /*readOnly=*/false)) return;
  prefs.remove(CHAVE_TOKEN);
  prefs.end();
  Serial.println("[token] token invalido removido da NVS");
}

}  // namespace token_store
