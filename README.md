# SerialNet 0.2 — cliente RLY1 para ESP32

Biblioteca Arduino/PlatformIO para ESP32 com Wi-Fi interno. A aplicação controla
o Wi-Fi; a SerialNet cuida de UDP, HMAC-SHA256, registro, sessão, heartbeat,
replay e confirmação de entrega. Não usa ENC28J60 e não criptografa os dados.

## Instalação

No PlatformIO, coloque em `platformio.ini`:

```ini
lib_deps = https://github.com/bruno-exe/SerialNet.git
```

Ou copie esta pasta para `lib/SerialNet`. No Arduino IDE, instale um ZIP da
biblioteca em **Sketch → Incluir Biblioteca → Adicionar Biblioteca .ZIP**.
Inclua `#include <SerialNet.h>` no código. Um exemplo completo está em
`examples/BasicSender/BasicSender.ino`.

## Configuração e uso

```cpp
#include <WiFi.h>
#include <SerialNet.h>

#define DEVICE_ID 202
#define PRIVATE_C_KEY "CHAVE_DE_64_DIGITOS_HEXADECIMAIS_DESTE_ID"

void setup() {
  Serial.begin(115200);
  SerialNetConfig cfg;
  cfg.id = DEVICE_ID;
  cfg.keyHex = PRIVATE_C_KEY;
  cfg.localPort = 40002;
  cfg.confirmTimeoutMs = 4500;  // Prazo de cada printc()/writec(), em ms.
  NetSerial.begin(cfg);         // Não conecta o Wi-Fi.

  WiFi.mode(WIFI_STA);
  WiFi.begin("MinhaRede_2G", "MinhaSenha");  // Responsabilidade da aplicação.
}

void loop() {
  NetSerial.loop();
  if (NetSerial.ready()) {
    int confirmado = NetSerial.printc("ola", 203); // ACK do ID 203.
    int rapido = NetSerial.print("ola");           // Sem ACK; usa último ID (203).
    Serial.printf("confirmado=%d rapido=%d\n", confirmado, rapido);
    delay(5000);
  }
}
```

`cfg.peerId` é opcional: se preenchido, define um destino inicial. Se não for
preenchido, o primeiro `print()`/`printc()` precisa informar um ID. Um ID
explícito válido vira o novo destino padrão, mesmo que o envio falhe. Sem
destino inicial ou anterior, a biblioteca retorna `SNET_NO_DESTINATION` (-11).
Não é necessário reiniciar a sessão para trocar de destinatário.

| Chamada | Comportamento | Sucesso |
|---|---|---|
| `NetSerial.print("oi", 203)` | Envia texto sem ACK ao ID 203 e o seleciona. | `SNET_SENT` |
| `NetSerial.print("oi")` | Envia sem ACK ao último ID selecionado. | `SNET_SENT` |
| `NetSerial.printc("oi", 204)` | Envia ao ID 204 e aguarda ACK autenticado. | `SNET_DELIVERED` |
| `NetSerial.printc("oi")` | Envia com ACK ao último ID selecionado. | `SNET_DELIVERED` |
| `NetSerial.write(bytes, n, 203)` | Igual a `print`, para dados binários. | `SNET_SENT` |
| `NetSerial.writec(bytes, n, 203)` | Igual a `printc`, para dados binários. | `SNET_DELIVERED` |

`printc`/`writec` bloqueiam até ACK, erro ou `cfg.confirmTimeoutMs`, mantendo
o processamento RLY1 durante a espera. Há até três retransmissões internas,
com o mesmo `message_id`. `SNET_DELIVERED` significa que o destinatário
colocou o pacote em seu inbox; **não** que executou a mensagem. `SNET_SENT`
significa apenas que o UDP foi aceito localmente. Não trate `SNET_TIMEOUT`
como prova de que o outro lado não recebeu; o ACK pode ter se perdido.

A API antiga `print("oi", true, 4500)` e `write(bytes, n, true, 4500)` foi
substituída. O prazo agora fica no `cfg` e `true` virou o sufixo `c`.
Chamadas antigas precisam ser atualizadas antes de compilar.

## Endereço do Raspberry Pi

Por padrão, a biblioteca resolve `serialnet.com.br` quando o Wi-Fi conecta e
usa **UDP 53333**, a porta do relay Raspberry Pi. Não é preciso pôr IP nem
porta no exemplo. O domínio HTTPS do site **não encaminha UDP por si só**:
configure no roteador uma regra para encaminhar a porta UDP externa 53333 ao
Raspberry Pi `192.168.101.103:53333`, se quiser acesso pela Internet. Se o
endereço externo usar outra porta, defina `cfg.relayPort` no `setup()`.

Na mesma rede do Pi, se o roteador não oferecer NAT loopback, use o IP local:

```cpp
cfg.relayIP = IPAddress(192, 168, 101, 103);
```

Isso é uma opção de rede; o padrão continua dentro da biblioteca. O DNS é
tentado novamente a cada 5 s se falhar e é resolvido outra vez após reconexão
do Wi-Fi. A biblioteca não liga nem reconecta o Wi-Fi; a aplicação decide
quando fazê-lo. `NetSerial.waitReady(15000)` é opcional e espera a sessão RLY1.

## Recepção e erros

Chame `NetSerial.loop()` com frequência. O inbox armazena **um pacote**;
`read()` retorna também o ID de origem, que pode ser qualquer dispositivo
autorizado no relay:

```cpp
uint8_t bytes[1140];
size_t length;
uint32_t sourceId;
if (NetSerial.read(bytes, sizeof(bytes), length, sourceId)) {
  // Processar bytes[0..length-1]. Dados binários não têm terminador '\0'.
}
```

Se o inbox estiver cheio, um pacote confiável novo não recebe ACK. A
deduplicação considera **ID de origem + message_id**, evitando colisões entre
remetentes. Envie e receba apenas da mesma task; não chame métodos em ISR nem
em tasks concorrentes.

Erros: `SNET_NO_WIFI` (-2), `SNET_NOT_READY` (-3), `SNET_TOO_LARGE` (-4),
`SNET_UDP_ERROR` (-5), `SNET_TIMEOUT` (-6), `SNET_REJECTED` (-7),
`SNET_PEER_OFFLINE` (-8), `SNET_NOT_ALLOWED` (-9), `SNET_BUSY` (-10) e
`SNET_NO_DESTINATION` (-11). Consulte `NetSerial.resultText(resultado)` para
texto. Wi-Fi conectado não comprova acesso ao relay.

## Limites e segurança

- Cada ID precisa de chave própria de 32 bytes cadastrada no relay. Dispositivos
  comprados no site podem conversar apenas com IDs ativos da mesma conta.
- Cada datagrama leva no máximo 1.140 bytes de dados. Mensagens maiores
  precisam ser divididas pela aplicação.
- Cada envio é para **um** ID; não existe broadcast. Para enviar a vários,
  faça uma chamada por destinatário. O relay Pi atual suporta 32 sessões
  simultâneas, incluindo a do remetente.
- Apenas um envio confiável fica pendente por vez. HMAC autentica o pacote,
  mas **não cifra** o conteúdo. Não inclua chaves em logs ou repositórios.
