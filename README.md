# SerialNet — cliente ESP32 para o relay RLY1

Biblioteca Arduino/PlatformIO para **ESP32 com Wi-Fi interno**. Esconde o formato
RLY1, HMAC-SHA256, registro, sessão, heartbeat, replay, ACK e retransmissão.
Funciona com o relay atual de `s3_dscovery` e segue `docs/protocol.md`.
Esta versão **não usa o ENC28J60** e não é uma porta serial física.
**A aplicação controla o Wi-Fi:** a biblioteca não pede SSID/senha, não chama
`WiFi.begin()`, não liga o rádio e não tenta reconectar por conta própria.

## Instalação

- PlatformIO: copie a pasta `SerialNet` inteira para a pasta `lib/` do seu
  projeto. Inclua `#include <SerialNet.h>` em `src/main.cpp`.
- Arduino IDE: compacte a pasta `SerialNet` em ZIP e use **Sketch → Include
  Library → Add .ZIP Library**; ou copie-a para `Documentos/Arduino/libraries`.

O exemplo pronto está em `examples/BasicSender/BasicSender.ino`.

## Configuração mínima

```cpp
#include <WiFi.h>
#include <SerialNet.h>

#define DEVICE_ID     202
#define PEER_ID       203
#define PRIVATE_C_KEY "64_DIGITOS_HEXADECIMAIS_DA_CHAVE_DO_ID_202"

void setup() {
  SerialNetConfig cfg;
  cfg.id = DEVICE_ID;
  cfg.peerId = PEER_ID;
  cfg.keyHex = PRIVATE_C_KEY;
  cfg.relayIP = IPAddress(45, 65, 215, 201);
  cfg.relayPort = 3333;
  cfg.localPort = 40002;
  int r = NetSerial.begin(cfg); // Configura RLY1; NAO liga o Wi-Fi.
  Serial.println(NetSerial.resultText(r));

  // A aplicacao decide SE e QUANDO conectar. Pode ser bem mais tarde.
  WiFi.mode(WIFI_STA);
  WiFi.begin("MinhaRede_2G", "MinhaSenha");
}

void loop() {
  NetSerial.loop();
  if (NetSerial.ready()) {
    int r = NetSerial.print("ola", true, 4500);
    Serial.println(NetSerial.resultText(r));
    delay(1000);
  }
}
```

`NetSerial.begin()` sem parâmetros não é usado: a biblioteca precisa saber
ID, segredo, peer e endereço do relay. **SSID e senha não fazem parte de `cfg`.**
O `begin(cfg)` não depende de conexão ativa e apenas prepara o RLY1. Também
existe um overload com seis argumentos, sem credenciais Wi-Fi.

Se não quiser conectar no `setup()`, **não chame `WiFi.begin()` ali**: chame-o
quando sua aplicação decidir. Enquanto o Wi-Fi estiver desligado,
`NetSerial.loop()` apenas aguarda; não aciona o rádio. Após a conexão, o mesmo
`loop()` inicia UDP e o registro automaticamente. Se a aplicação desconectar,
a biblioteca fecha o socket e espera a aplicação reconectar. Ela não chama
`WiFi.reconnect()` nem `WiFi.disconnect()`.

`NetSerial.waitReady(15000)` é opcional e bloqueia até sessão ativa ou timeout;
use-o somente depois de sua aplicação iniciar o Wi-Fi, se desejar esperar.
Ele não dispensa chamadas regulares a `NetSerial.loop()` depois disso.

## Envio e confirmação

| Chamada | Retorno de sucesso | Significado |
|---|---|---|
| `NetSerial.print("ola")` | `SNET_SENT` | UDP aceito localmente; **não comprova entrega**. |
| `NetSerial.print("ola", true, 4500)` | `SNET_DELIVERED` | ACK autenticado do outro ESP32. Bloqueia até 4,5 s e tenta novamente a cada 1 s, até 3 vezes. |
| `NetSerial.write(bytes, length, true, 4500)` | `SNET_DELIVERED` | Mesmo fluxo para bytes binários, inclusive `0x00`. |

Os retornos são `int`; compare com as constantes `SNET_*` e use
`NetSerial.resultText(resultado)` para texto. Erros comuns:

- `SNET_NO_WIFI`: ESP32 desconectado do Wi-Fi; cabe à aplicação conectá-lo.
- `SNET_NOT_READY`: Wi-Fi pode estar conectado, mas registro/sessão RLY1 ainda não estão ativos.
- `SNET_TIMEOUT`: nenhum ACK do peer no prazo. Pode ser perda de UDP, relay indisponível, peer desligado ou ACK perdido; **não prova que o peer não recebeu**.
- `SNET_PEER_OFFLINE` / `SNET_NOT_ALLOWED`: relay respondeu explicitamente.
- `SNET_UDP_ERROR`: falha local ao montar/enviar UDP.
- `SNET_TOO_LARGE`: mais de 1.140 bytes de dados.
- `SNET_BUSY`: já existe envio confiável em andamento (não chame em múltiplas tasks).

`WiFi.status()==WL_CONNECTED` só prova conexão ao roteador; não prova Internet.
Por isso, a biblioteca **não inventa** um erro “sem Internet”: só o contato
autenticado com o relay/peer pode indicar o caminho completo. Sem resposta,
o resultado será `SNET_NOT_READY` ou `SNET_TIMEOUT`.

## Recebimento

Chame `NetSerial.loop()` o mais frequentemente possível. Se
`NetSerial.available()` for verdadeiro, use:

```cpp
uint8_t bytes[1140];
size_t length;
uint32_t sourceId;
if (NetSerial.read(bytes, sizeof(bytes), length, sourceId)) {
  // Processar bytes[0..length-1]. Nao presumir texto nem '\0'.
}
```

Há um inbox de **um pacote**. O ACK confiável significa que o pacote entrou
nesse inbox; **não** que a aplicação executou o conteúdo. Leia-o rapidamente.
Se o inbox estiver cheio, novos pacotes confiáveis não recebem ACK e o remetente
tentará novamente. Chamadas da biblioteca devem ocorrer da mesma task Arduino,
não de ISR nem de tasks concorrentes. Envio com confirmação bloqueia enquanto
espera ACK, mas continua processando rede por dentro.

## Pré-requisitos no relay

Cada cliente precisa de **ID e chave de 32 bytes diferentes** cadastrados no
relay; a chave informada ao cliente é a representação de **64 dígitos hex** da
chave daquele ID. Para 202→203, configure a permissão `ALLOW 202 203` no
relay. Para tráfego bidirecional, configure também `ALLOW 203 202`. A porta
UDP 3333 precisa ser encaminhada ao ESP32-S3 relay no roteador; os clientes
podem estar em redes externas distintas. Uma porta local distinta por ESP32
facilita o diagnóstico, mas NAT pode substituir a porta externa.

Não coloque segredos reais no exemplo distribuído, em prints ou em repositório
público. Este exemplo usa uma chave propositalmente inválida: substitua-a antes
de gravar. Não grave a biblioteca com a mesma chave em dois IDs.

## Limites atuais

- Cada datagrama UDP RLY1 tem no máximo 1.200 bytes: cabeçalho 60 + dados
  **1.140 bytes**. Não há divisão/reagrupamento automático de mensagens de 10 KB.
- Um envio confiável fica pendente por vez. Isso simplifica o uso, mas a taxa
  máxima depende do RTT e dos ACKs. Para câmera/imagem, a aplicação deve
  segmentar o fluxo e definir sua própria política de taxa/ordem.
- Os dados são autenticados com HMAC, **não criptografados**: quem observar a
  rede ainda pode ler o payload. Acrescente criptografia se houver dados
  sensíveis.
- Esta é uma primeira versão para teste em hardware; compile e valide nos dois
  ESP32 e relay antes de usar como serviço de produção.
