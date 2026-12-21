#pragma once
#include <Arduino.h>

// Conversa com a API de bot do Telegram direto da placa, sem computador no
// meio. Espelha o que o src/notify.py e o src/telegram_token_listener.py já
// fazem em Python, pros dois lados do projeto falarem a mesma língua.
namespace telegram {

// Guarda as credenciais do bot. Chamar uma vez no setup().
void configurar(const char* botToken, const char* chatId);

// true se bot token e chat id foram preenchidos.
bool configurado();

// Manda texto puro. Usado pro aviso de token expirado.
bool enviarMensagem(const String& texto);

// Manda o JPEG que está na memória, com legenda. Não grava nada em disco:
// o buffer da câmera vai direto pro corpo do multipart.
bool enviarFoto(const uint8_t* jpeg, size_t tamanho, const String& legenda);

// Procura no grupo uma mensagem "/token <valor>" mais nova que a última já
// vista e, se achar, salva via token_store. Devolve true se salvou um token.
// Espera até esperaSegundos pela resposta (long polling do Telegram).
bool procurarTokenNovo(uint16_t esperaSegundos);

}  // namespace telegram
