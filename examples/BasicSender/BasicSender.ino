#include <WiFi.h>       // A aplicacao, nao a SerialNet, controla o Wi-Fi.
#include <SerialNet.h>  // Protocolo RLY1, HMAC, registro, ACK e retransmissoes.

// ===== 1. DADOS DA REDE: responsabilidade da SUA aplicacao =====
// Sao usados apenas por iniciarWifi(), abaixo. Nao entram no SerialNetConfig.
#define WIFI_SSID      "SUA_REDE_2G"
#define WIFI_PASSWORD  "SUA_SENHA"

// ===== 2. IDENTIDADE RLY1: um ID e uma chave DIFERENTES por ESP32 =====
// Exemplo para cliente 202 enviando ao 203. No outro cliente, use a chave
// cadastrada para 203 e escolha outra porta local (ex.: 40003).
#define DEVICE_ID      202
#define PEER_ID        203
#define PRIVATE_C_KEY  "COLOQUE_AQUI_OS_64_DIGITOS_HEXADECIMAIS_DA_CHAVE_DESTE_ID"
#define LOCAL_UDP_PORT 40002

uint32_t ultimoEnvioMs = 0;

// Esta funcao pertence ao programa do usuario, NAO a biblioteca. Chame-a
// quando quiser ligar o Wi-Fi: no setup(), ao apertar um botao, apos um sensor
// iniciar ou em qualquer outra condicao definida pela sua aplicacao.
void iniciarWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.println("[APP] Wi-Fi solicitado pela aplicacao.");
}

void setup() {
  Serial.begin(115200);

  // Configura somente o RLY1. Isto NAO liga nem tenta reconectar o Wi-Fi.
  // Pode ser chamado mesmo que o Wi-Fi esteja desligado neste momento.
  SerialNetConfig cfg;
  cfg.id = DEVICE_ID;           // Identidade deste ESP32 no relay.
  cfg.keyHex = PRIVATE_C_KEY;   // Chave privada de DEVICE_ID: 64 digitos hex.
  cfg.localPort = LOCAL_UDP_PORT; // Porta UDP deste cliente.
  cfg.confirmTimeoutMs = 4500; // Prazo do printc(), definido uma vez no setup.
  // A biblioteca usa serialnet.com.br:53333 (relay Raspberry Pi) por padrao.
  // Se estiver na mesma LAN do Pi e o roteador nao oferecer NAT loopback:
  // cfg.relayIP = IPAddress(192, 168, 101, 103);
  // A porta 53333/UDP externa deve ser encaminhada ao Raspberry Pi.

  const int inicio = NetSerial.begin(cfg);
  Serial.printf("[APP] SerialNet: %s (%d)\n",
                NetSerial.resultText(inicio), inicio);
  if (inicio == SNET_INVALID_CONFIG) {
    Serial.println("[APP] Corrija ID, porta, prazo e chave de 64 digitos hex.");
    return;
  }

  // A DECISAO DE CONECTAR E AQUI, NO SEU PROGRAMA. Para deixar o Wi-Fi
  // desligado inicialmente, comente esta linha e chame iniciarWifi() depois,
  // por exemplo quando um botao for pressionado. A SerialNet aguardara.
  iniciarWifi();
}

void loop() {
  // Nao conecta nem reconecta o Wi-Fi. Apenas observa se a aplicacao ja o
  // conectou; quando sim, abre o UDP e mantem registro/sessao RLY1.
  NetSerial.loop();

  // Sem Wi-Fi, print() retornaria SNET_NO_WIFI. Com Wi-Fi mas sem sessao
  // autenticada com o relay, retornaria SNET_NOT_READY.
  if (NetSerial.ready() && millis() - ultimoEnvioMs >= 1000) {
    ultimoEnvioMs = millis();

    // Envio confiavel ao ID 203. O 'c' significa confirmacao por ACK.
    // O ID 203 passa a ser o ultimo destino selecionado, mesmo se falhar.
    const int resultado = NetSerial.printc("ola", PEER_ID);
    Serial.printf("[APP] Envio: %s (%d)\n",
                  NetSerial.resultText(resultado), resultado);

    // Sem 'c': envia sem aguardar ACK para o ultimo destino (203).
    // SNET_SENT confirma apenas a escrita UDP local, NAO a entrega.
    const int rapido = NetSerial.print("ola sem confirmacao");
    Serial.printf("[APP] Rapido: %s (%d)\n",
                  NetSerial.resultText(rapido), rapido);
  }

  // Retira o ultimo pacote recebido. O payload pode ser binario; aqui so
  // adicionamos '\0' porque este exemplo espera uma mensagem de texto.
  if (NetSerial.available()) {
    uint8_t dados[SerialNetClass::MAX_PAYLOAD + 1];
    size_t tamanho = 0;
    uint32_t origemId = 0;
    if (NetSerial.read(dados, sizeof(dados) - 1, tamanho, origemId)) {
      dados[tamanho] = '\0';
      Serial.printf("[APP] De ID %lu (%u bytes): %s\n",
                    static_cast<unsigned long>(origemId),
                    static_cast<unsigned>(tamanho), dados);
    }
  }
}
