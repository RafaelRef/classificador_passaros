#pragma once
#include <Arduino.h>

// Guarda o token do iNaturalist na NVS (a partição de dados da flash).
//
// Por que NVS e não memória RTC: a RTC sobrevive ao deep sleep, mas some se a
// placa perder energia. Como a ideia é deixar o ESP na tomada da varanda, uma
// queda de luz apagaria o token e o sistema ficaria mudo até alguém notar.
// A NVS sobrevive aos dois.
namespace token_store {

// Lê o token salvo. String vazia = nunca foi configurado.
String ler();

// Salva (ou substitui) o token. Devolve false se a gravação falhar.
bool salvar(const String& token);

// Esquece o token salvo. Usado quando a API devolve 401, pra não insistir
// num token que já sabemos que morreu.
void limpar();

}  // namespace token_store
