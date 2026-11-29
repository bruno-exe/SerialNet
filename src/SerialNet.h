#pragma once

#ifndef ARDUINO_ARCH_ESP32
#error "SerialNet requer Arduino ESP32 e Wi-Fi interno."
#endif

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <type_traits>

// Valores positivos indicam sucesso. Uma escrita UDP local (SNET_SENT) nao
// confirma entrega; somente SNET_DELIVERED confirma ACK autenticado do peer.
enum SerialNetResult : int {
  SNET_SENT = 1,
  SNET_DELIVERED = 2,
  SNET_STARTING = 3,
  SNET_READY = 4,
  SNET_INVALID_CONFIG = -1,
  SNET_NO_WIFI = -2,
  SNET_NOT_READY = -3,
  SNET_TOO_LARGE = -4,
  SNET_UDP_ERROR = -5,
  SNET_TIMEOUT = -6,
  SNET_REJECTED = -7,
  SNET_PEER_OFFLINE = -8,
  SNET_NOT_ALLOWED = -9,
  SNET_BUSY = -10,
  SNET_NO_DESTINATION = -11
};

struct SerialNetConfig {
  uint32_t id = 0;
  uint32_t peerId = 0;            // Destino inicial opcional; 0 = escolher no primeiro print/printc.
  const char* keyHex = nullptr;       // 64 caracteres hexadecimais = 32 bytes.
  IPAddress relayIP = IPAddress(0, 0, 0, 0); // Opcional: zero usa DNS serialnet.com.br.
  uint16_t relayPort = 53333;     // Porta UDP padrao do relay Raspberry Pi.
  uint16_t localPort = 40010;
  uint32_t confirmTimeoutMs = 4500; // Espera maxima pelo ACK de printc/writec.
};

class SerialNetClass {
public:
  static constexpr size_t MAX_PAYLOAD = 1140;

  // Configura apenas o protocolo. Nunca liga/desliga ou reconecta o Wi-Fi.
  // A aplicacao pode chamar begin() antes ou depois de conectar a rede.
  // loop() espera Wi-Fi conectado e entao inicia UDP/registro RLY1.
  int begin(const SerialNetConfig& config);
  // Overload legado; para o Raspberry, prefira begin(config) sem relayIP.
  int begin(uint32_t id, uint32_t peerId, const char* keyHex, IPAddress relayIP,
            uint16_t relayPort = 53333, uint16_t localPort = 40010);
  void loop();
  int waitReady(uint32_t timeoutMs = 15000);
  bool ready() const {
    return state_ == State::Active && udpReady_ && WiFi.status() == WL_CONNECTED;
  }

  // destinationId=0 usa o ultimo ID selecionado (ou cfg.peerId inicial).
  // print/write: DATA_FAST, sem confirmacao. printc/writec: DATA_RELIABLE,
  // espera ACK pelo prazo definido em cfg.confirmTimeoutMs.
  // Um ID valido informado torna-se o novo destino padrao, mesmo se o envio falhar.
  int print(const char* text, uint32_t destinationId = 0);
  int printc(const char* text, uint32_t destinationId = 0);
  int write(const uint8_t* bytes, size_t length, uint32_t destinationId = 0);
  int writec(const uint8_t* bytes, size_t length, uint32_t destinationId = 0);
  // Impede que print("ola", true) da API antiga seja interpretado como ID 1.
  template <typename T,
            typename std::enable_if<std::is_same<T, bool>::value, int>::type = 0>
  int print(const char*, T) = delete;
  template <typename T,
            typename std::enable_if<std::is_same<T, bool>::value, int>::type = 0>
  int write(const uint8_t*, size_t, T) = delete;
  uint32_t lastDestination() const { return lastPeer_; }

  // Retira um pacote recebido; o ACK confiavel e emitido depois de copia-lo
  // para o inbox interno, nao depois de sua aplicacao processar o conteudo.
  bool available() const { return inboxFull_; }
  bool read(uint8_t* bytes, size_t capacity, size_t& length,
            uint32_t& sourceId);

  int lastResult() const { return lastResult_; }
  static const char* resultText(int result);
  uint32_t receivedCount() const { return receivedCount_; }
  uint32_t droppedCount() const { return droppedCount_; }

private:
  enum class State : uint8_t { Stopped, Wifi, Registering, Activating, Active };
  static constexpr size_t HEADER = 60;
  static constexpr size_t MAX_UDP = 1200;
  static constexpr size_t RECENT = 64;
  struct RecentMessage {
    uint32_t source = 0;
    uint64_t id = 0;
    uint64_t ackId = 0;
    uint32_t fingerprint = 0;
    uint16_t length = 0;
  };

  bool decodeKey(const char* hex);
  bool hmac(const uint8_t* frame, size_t length, uint8_t out[32]);
  bool verifyTag(const uint8_t* frame, size_t length);
  bool sendPacket(uint8_t type, uint16_t flags, uint32_t dst, uint64_t message,
                  uint64_t session, uint64_t counter,
                  const uint8_t* payload, size_t length);
  void resetSession();
  void sendRegister(uint32_t now);
  void sendActivation(uint32_t now);
  void sendHeartbeat(uint32_t now);
  void receivePacket();
  void handleData(uint8_t type, uint16_t flags, uint32_t source,
                  uint64_t message, const uint8_t* payload, size_t length);
  void sendAck(uint32_t source, uint64_t message, uint64_t ackId, bool duplicate);
  int sendData(const uint8_t* bytes, size_t length, uint32_t destinationId, bool confirm);
  bool acceptCounter(uint64_t counter);
  uint64_t random64();
  int setResult(int value) { lastResult_ = value; return value; }

  SerialNetConfig config_;
  WiFiUDP udp_;
  State state_ = State::Stopped;
  bool udpReady_ = false;
  bool relayIpOverride_ = false;
  bool dnsAttempted_ = false;
  uint32_t lastDnsMs_ = 0;
  uint32_t lastPeer_ = 0;
  uint8_t key_[32] = {};
  uint8_t tx_[MAX_UDP] = {};
  uint8_t rx_[MAX_UDP] = {};
  uint8_t nonce_[16] = {};
  uint64_t registerMessage_ = 0, activationMessage_ = 0;
  uint64_t session_ = 0, txCounter_ = 0;
  uint64_t serverCounter_ = 0, serverBits_ = 0;
  uint64_t heartbeatMessage_ = 0;
  uint32_t registerMs_ = 0, activationMs_ = 0;
  uint32_t heartbeatMs_ = 0, replyMs_ = 0;

  bool waitingAck_ = false;
  uint32_t pendingPeer_ = 0;
  uint64_t pendingMessage_ = 0;
  uint8_t pending_[MAX_PAYLOAD] = {};
  size_t pendingLength_ = 0;
  int deliveryResult_ = SNET_TIMEOUT;

  bool inboxFull_ = false;
  uint8_t inbox_[MAX_PAYLOAD] = {};
  size_t inboxLength_ = 0;
  uint32_t inboxSource_ = 0;
  RecentMessage recent_[RECENT] = {};
  size_t recentNext_ = 0;
  uint32_t receivedCount_ = 0, droppedCount_ = 0;
  int lastResult_ = SNET_NOT_READY;
};

extern SerialNetClass NetSerial;
