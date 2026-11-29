#include "SerialNet.h"

#include <esp_random.h>
#include <mbedtls/md.h>
#include <string.h>

namespace {
constexpr uint8_t REGISTER = 1, REGISTER_OK = 2, HEARTBEAT = 3;
constexpr uint8_t HEARTBEAT_OK = 4, DATA_FAST = 0x10;
constexpr uint8_t DATA_RELIABLE = 0x11, DELIVERED_ACK = 0x12, ERROR_PACKET = 0x20;
constexpr uint16_t ACK_REQUESTED = 1, RESPONSE = 2, RETRANSMISSION = 8;
constexpr size_t PREFIX = 44, TAG = 16;
constexpr uint32_t REGISTER_RETRY_MS = 2500, ACTIVATE_TIMEOUT_MS = 3000;
constexpr uint32_t HEARTBEAT_MS = 10000, SESSION_TIMEOUT_MS = 20000;
constexpr uint32_t RETRY_MS = 1000;
constexpr uint32_t DNS_RETRY_MS = 5000;
constexpr char DEFAULT_RELAY_HOST[] = "serialnet.com.br";

void put16(uint8_t* p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
void put32(uint8_t* p, uint32_t v) {
  for (int i = 3; i >= 0; --i) { p[i] = v; v >>= 8; }
}
void put64(uint8_t* p, uint64_t v) {
  for (int i = 7; i >= 0; --i) { p[i] = v; v >>= 8; }
}
uint16_t get16(const uint8_t* p) { return (uint16_t(p[0]) << 8) | p[1]; }
uint32_t get32(const uint8_t* p) {
  uint32_t v = 0;
  for (int i = 0; i < 4; ++i) v = (v << 8) | p[i];
  return v;
}
uint64_t get64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
  return v;
}
int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
uint32_t fingerprint(const uint8_t* bytes, size_t length) {
  uint32_t hash = 2166136261UL;
  for (size_t i = 0; i < length; ++i) hash = (hash ^ bytes[i]) * 16777619UL;
  return (hash ^ static_cast<uint32_t>(length)) * 16777619UL;
}
}  // namespace

SerialNetClass NetSerial;

const char* SerialNetClass::resultText(int result) {
  switch (result) {
    case SNET_SENT: return "UDP enviado localmente; sem confirmacao do peer";
    case SNET_DELIVERED: return "ACK autenticado: recebido pelo peer";
    case SNET_STARTING: return "configurado; aguardando Wi-Fi/registro";
    case SNET_READY: return "sessao RLY1 ativa";
    case SNET_INVALID_CONFIG: return "configuracao invalida";
    case SNET_NO_WIFI: return "Wi-Fi desconectado";
    case SNET_NOT_READY: return "sessao RLY1 ainda nao ativa";
    case SNET_TOO_LARGE: return "payload maior que 1140 bytes";
    case SNET_UDP_ERROR: return "falha local ao enviar UDP";
    case SNET_TIMEOUT: return "sem ACK no prazo";
    case SNET_REJECTED: return "peer rejeitou o pacote";
    case SNET_PEER_OFFLINE: return "relay informou peer offline";
    case SNET_NOT_ALLOWED: return "relay negou roteamento";
    case SNET_BUSY: return "outro envio confiavel em andamento";
    case SNET_NO_DESTINATION: return "destinatario nao definido";
    default: return "resultado desconhecido";
  }
}

bool SerialNetClass::decodeKey(const char* hex) {
  if (!hex || strlen(hex) != 64) return false;
  for (size_t i = 0; i < sizeof(key_); ++i) {
    const int hi = hexDigit(hex[2 * i]), lo = hexDigit(hex[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    key_[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return true;
}

int SerialNetClass::begin(uint32_t id, uint32_t peerId,
                          const char* keyHex, IPAddress relayIP,
                          uint16_t relayPort, uint16_t localPort) {
  SerialNetConfig c;
  c.id = id; c.peerId = peerId;
  c.keyHex = keyHex; c.relayIP = relayIP;
  c.relayPort = relayPort; c.localPort = localPort;
  return begin(c);
}

int SerialNetClass::begin(const SerialNetConfig& c) {
  if (state_ != State::Stopped) udp_.stop();
  state_ = State::Stopped;
  udpReady_ = false;
  if (c.id == 0 || c.id == 0xffffffffUL || c.peerId == c.id ||
      c.peerId == 0xffffffffUL ||
      c.relayPort == 0 || c.localPort == 0 ||
      c.confirmTimeoutMs == 0 || c.confirmTimeoutMs > 60000 ||
      !decodeKey(c.keyHex))
    return setResult(SNET_INVALID_CONFIG);
  config_ = c;
  config_.keyHex = nullptr; // O segredo fica apenas na forma binaria.
  relayIpOverride_ = c.relayIP != IPAddress(0, 0, 0, 0);
  dnsAttempted_ = false;
  lastDnsMs_ = 0;
  lastPeer_ = c.peerId;
  pendingPeer_ = 0;
  waitingAck_ = inboxFull_ = false;
  memset(recent_, 0, sizeof(recent_));
  recentNext_ = receivedCount_ = droppedCount_ = 0;
  resetSession();
  state_ = State::Wifi;
  return setResult(SNET_STARTING);
}

uint64_t SerialNetClass::random64() {
  uint64_t v;
  do { v = (uint64_t(esp_random()) << 32) | esp_random(); } while (!v);
  return v;
}

bool SerialNetClass::hmac(const uint8_t* frame, size_t length, uint8_t out[32]) {
  if (length < HEADER || length > MAX_UDP) return false;
  const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (!md) return false;
  uint8_t input[PREFIX + MAX_PAYLOAD];
  memcpy(input, frame, PREFIX);
  memcpy(input + PREFIX, frame + HEADER, length - HEADER);
  const int ok = mbedtls_md_hmac(md, key_, sizeof(key_), input,
                                  PREFIX + length - HEADER, out);
  return ok == 0;
}

bool SerialNetClass::verifyTag(const uint8_t* frame, size_t length) {
  uint8_t digest[32];
  if (!hmac(frame, length, digest)) return false;
  volatile uint8_t difference = 0;
  for (size_t i = 0; i < TAG; ++i)
    difference = static_cast<uint8_t>(difference | (digest[i] ^ frame[PREFIX + i]));
  memset(digest, 0, sizeof(digest));
  return difference == 0;
}

bool SerialNetClass::sendPacket(uint8_t type, uint16_t flags, uint32_t dst,
                                uint64_t message, uint64_t session,
                                uint64_t counter, const uint8_t* payload,
                                size_t length) {
  if (!udpReady_ || length > MAX_PAYLOAD || (length && !payload)) return false;
  memset(tx_, 0, HEADER);
  memcpy(tx_, "RLY1", 4);
  tx_[4] = 1; tx_[5] = type;
  put16(tx_ + 6, flags); put16(tx_ + 8, HEADER);
  put16(tx_ + 10, static_cast<uint16_t>(length));
  put32(tx_ + 12, config_.id); put32(tx_ + 16, dst);
  put64(tx_ + 20, message); put64(tx_ + 28, session);
  put64(tx_ + 36, counter);
  if (length) memcpy(tx_ + HEADER, payload, length);
  uint8_t digest[32];
  if (!hmac(tx_, HEADER + length, digest)) return false;
  memcpy(tx_ + PREFIX, digest, TAG);
  memset(digest, 0, sizeof(digest));
  if (!udp_.beginPacket(config_.relayIP, config_.relayPort)) return false;
  const size_t written = udp_.write(tx_, HEADER + length);
  const bool ended = udp_.endPacket() == 1;
  return written == HEADER + length && ended;
}

void SerialNetClass::resetSession() {
  state_ = State::Registering;
  session_ = txCounter_ = serverCounter_ = serverBits_ = 0;
  registerMessage_ = activationMessage_ = heartbeatMessage_ = 0;
  registerMs_ = activationMs_ = heartbeatMs_ = replyMs_ = 0;
}

void SerialNetClass::sendRegister(uint32_t now) {
  esp_fill_random(nonce_, sizeof(nonce_));
  registerMessage_ = random64();
  registerMs_ = now;
  sendPacket(REGISTER, 0, 0, registerMessage_, 0, 0, nonce_, sizeof(nonce_));
}

void SerialNetClass::sendActivation(uint32_t now) {
  state_ = State::Activating;
  activationMessage_ = random64();
  txCounter_ = 1;
  activationMs_ = now;
  sendPacket(HEARTBEAT, 0, 0, activationMessage_, session_, 1, nullptr, 0);
}

void SerialNetClass::sendHeartbeat(uint32_t now) {
  heartbeatMs_ = now;
  heartbeatMessage_ = random64();
  sendPacket(HEARTBEAT, 0, 0, heartbeatMessage_, session_, ++txCounter_, nullptr, 0);
}

bool SerialNetClass::acceptCounter(uint64_t counter) {
  if (!counter) return false;
  if (counter > serverCounter_) {
    const uint64_t delta = counter - serverCounter_;
    serverBits_ = delta >= 64 ? 1ULL : ((serverBits_ << delta) | 1ULL);
    serverCounter_ = counter;
    return true;
  }
  const uint64_t behind = serverCounter_ - counter;
  if (behind >= 64 || (serverBits_ & (1ULL << behind))) return false;
  serverBits_ |= 1ULL << behind;
  return true;
}

void SerialNetClass::sendAck(uint32_t source, uint64_t message,
                             uint64_t ackId, bool duplicate) {
  uint8_t payload[12] = {};
  put64(payload, message); // status 0=RECEIVED; tres bytes reservados zerados.
  sendPacket(DELIVERED_ACK, RESPONSE | (duplicate ? RETRANSMISSION : 0),
             source, ackId, session_, ++txCounter_, payload, sizeof(payload));
}

void SerialNetClass::handleData(uint8_t type, uint16_t flags, uint32_t source,
                                uint64_t message, const uint8_t* payload,
                                size_t length) {
  if (source == 0 || source == config_.id || message == 0) {
    ++droppedCount_; return;
  }
  const bool reliable = type == DATA_RELIABLE &&
      (flags == ACK_REQUESTED || flags == (ACK_REQUESTED | RETRANSMISSION));
  if (!reliable && !(type == DATA_FAST && flags == 0)) {
    ++droppedCount_; return;
  }
  if (reliable) {
    for (const RecentMessage& item : recent_) {
      if (item.source == source && item.id == message) {
        // Nunca confirmar um ID antigo reutilizado com conteudo diferente.
        if (item.length != length || item.fingerprint != fingerprint(payload, length)) {
          ++droppedCount_;
          return;
        }
        sendAck(source, message, item.ackId, true);
        return;
      }
    }
  }
  if (inboxFull_) { ++droppedCount_; return; } // Sem espaco: nao gerar ACK.
  memcpy(inbox_, payload, length);
  inboxLength_ = length;
  inboxSource_ = source;
  inboxFull_ = true;
  ++receivedCount_;
  if (reliable) {
    RecentMessage& item = recent_[recentNext_++ % RECENT];
    item.source = source;
    item.id = message;
    item.ackId = random64();
    item.length = static_cast<uint16_t>(length);
    item.fingerprint = fingerprint(payload, length);
    sendAck(source, message, item.ackId, false);
  }
}

void SerialNetClass::receivePacket() {
  const int size = udp_.parsePacket();
  if (size <= 0) return;
  const IPAddress from = udp_.remoteIP();
  const uint16_t port = udp_.remotePort();
  if (size < static_cast<int>(HEADER) || size > static_cast<int>(MAX_UDP)) {
    while (udp_.available()) udp_.read();
    ++droppedCount_; return;
  }
  const int n = udp_.read(rx_, sizeof(rx_));
  if (n != size || from != config_.relayIP || port != config_.relayPort ||
      memcmp(rx_, "RLY1", 4) != 0 || rx_[4] != 1 ||
      get16(rx_ + 8) != HEADER || get16(rx_ + 10) != size - HEADER ||
      get32(rx_ + 16) != config_.id || !verifyTag(rx_, size)) {
    ++droppedCount_; return;
  }
  const uint8_t type = rx_[5];
  const uint16_t flags = get16(rx_ + 6);
  const uint32_t source = get32(rx_ + 12);
  const uint64_t message = get64(rx_ + 20);
  const uint64_t sid = get64(rx_ + 28), counter = get64(rx_ + 36);
  if (state_ == State::Registering && type == REGISTER_OK && flags == RESPONSE &&
      source == 0 && size == 76 && message == registerMessage_ &&
      sid != 0 && counter == 0 && memcmp(rx_ + HEADER, nonce_, 16) == 0) {
    session_ = sid;
    sendActivation(millis());
    return;
  }
  if (state_ == State::Activating && type == HEARTBEAT_OK &&
      flags == RESPONSE && source == 0 && size == 60 &&
      message == activationMessage_ && sid == session_ && counter == 1) {
    state_ = State::Active;
    serverCounter_ = serverBits_ = 1;
    replyMs_ = heartbeatMs_ = millis();
    return;
  }
  if (state_ != State::Active || sid != session_ || !acceptCounter(counter)) {
    ++droppedCount_; return;
  }
  const uint8_t* payload = rx_ + HEADER;
  const size_t length = static_cast<size_t>(size) - HEADER;
  if (type == DATA_FAST || type == DATA_RELIABLE) {
    replyMs_ = millis();
    handleData(type, flags, source, message, payload, length);
  } else if (type == DELIVERED_ACK && source == pendingPeer_ &&
             (flags == RESPONSE || flags == (RESPONSE | RETRANSMISSION)) &&
             length == 12 && message != 0 && payload[8] <= 3 && payload[9] == 0 &&
             payload[10] == 0 && payload[11] == 0 &&
             waitingAck_ && get64(payload) == pendingMessage_) {
    deliveryResult_ = payload[8] <= 1 ? SNET_DELIVERED : SNET_REJECTED;
    waitingAck_ = false;
    replyMs_ = millis();
  } else if (type == ERROR_PACKET && source == 0 && flags == 6 &&
             length >= 12 && get16(payload + 2) == 0 &&
             get64(payload + 4) == message && waitingAck_ &&
             message == pendingMessage_) {
    const uint16_t code = get16(payload);
    deliveryResult_ = code == 5 ? SNET_PEER_OFFLINE :
                      code == 6 ? SNET_NOT_ALLOWED : SNET_REJECTED;
    waitingAck_ = false;
    replyMs_ = millis();
  } else if (type == HEARTBEAT_OK && source == 0 && flags == RESPONSE &&
             length == 0 && message == heartbeatMessage_) {
    replyMs_ = millis();
  }
}

void SerialNetClass::loop() {
  if (state_ == State::Stopped) return;
  if (WiFi.status() != WL_CONNECTED) {
    if (udpReady_) { udp_.stop(); udpReady_ = false; }
    if (!relayIpOverride_) {
      config_.relayIP = IPAddress(0, 0, 0, 0);
      dnsAttempted_ = false;
    }
    if (state_ != State::Wifi) { resetSession(); state_ = State::Wifi; }
    return;
  }
  if (config_.relayIP == IPAddress(0, 0, 0, 0)) {
    const uint32_t now = millis();
    if (dnsAttempted_ && now - lastDnsMs_ < DNS_RETRY_MS) return;
    dnsAttempted_ = true;
    lastDnsMs_ = now;
    IPAddress resolved;
    if (!WiFi.hostByName(DEFAULT_RELAY_HOST, resolved) ||
        resolved == IPAddress(0, 0, 0, 0)) return;
    config_.relayIP = resolved;
  }
  if (!udpReady_) {
    if (!udp_.begin(config_.localPort)) return;
    udpReady_ = true;
    resetSession();
  }
  // Limite por iteracao para nao monopolizar o loop da aplicacao.
  // receivePacket() chama parsePacket() exatamente uma vez por datagrama.
  for (int i = 0; i < 8; ++i) receivePacket();
  // receivePacket() pode aceitar REGISTER_OK e gravar activationMs_ usando
  // millis(). O tempo dos timeouts deve ser lido depois desse processamento;
  // caso contrario, a subtracao unsigned parece um timeout de ~2^32 ms.
  const uint32_t now = millis();
  if (state_ == State::Registering &&
      (registerMessage_ == 0 || now - registerMs_ >= REGISTER_RETRY_MS))
    sendRegister(now);
  else if (state_ == State::Activating && now - activationMs_ >= ACTIVATE_TIMEOUT_MS)
    resetSession();
  else if (state_ == State::Active) {
    if (now - replyMs_ >= SESSION_TIMEOUT_MS) resetSession();
    else if (now - heartbeatMs_ >= HEARTBEAT_MS) sendHeartbeat(now);
  }
}

int SerialNetClass::waitReady(uint32_t timeoutMs) {
  if (state_ == State::Stopped) return setResult(SNET_INVALID_CONFIG);
  const uint32_t start = millis();
  while (!ready() && millis() - start < timeoutMs) { loop(); delay(1); }
  return setResult(ready() ? SNET_READY :
                   WiFi.status() == WL_CONNECTED ? SNET_TIMEOUT : SNET_NO_WIFI);
}

int SerialNetClass::print(const char* text, uint32_t destinationId) {
  if (!text) return setResult(SNET_INVALID_CONFIG);
  return sendData(reinterpret_cast<const uint8_t*>(text), strlen(text),
                  destinationId, false);
}

int SerialNetClass::printc(const char* text, uint32_t destinationId) {
  if (!text) return setResult(SNET_INVALID_CONFIG);
  return sendData(reinterpret_cast<const uint8_t*>(text), strlen(text),
                  destinationId, true);
}

int SerialNetClass::write(const uint8_t* bytes, size_t length,
                           uint32_t destinationId) {
  return sendData(bytes, length, destinationId, false);
}

int SerialNetClass::writec(const uint8_t* bytes, size_t length,
                            uint32_t destinationId) {
  return sendData(bytes, length, destinationId, true);
}

int SerialNetClass::sendData(const uint8_t* bytes, size_t length,
                             uint32_t destinationId, bool confirm) {
  if (length > MAX_PAYLOAD) return setResult(SNET_TOO_LARGE);
  if (length && !bytes) return setResult(SNET_INVALID_CONFIG);
  if (state_ == State::Stopped) return setResult(SNET_INVALID_CONFIG);
  if (destinationId != 0) {
    if (destinationId == config_.id || destinationId == 0xffffffffUL)
      return setResult(SNET_INVALID_CONFIG);
    lastPeer_ = destinationId;
  }
  if (lastPeer_ == 0) return setResult(SNET_NO_DESTINATION);
  const uint32_t peer = lastPeer_;
  if (WiFi.status() != WL_CONNECTED) return setResult(SNET_NO_WIFI);
  loop();
  if (!ready()) return setResult(SNET_NOT_READY);
  if (waitingAck_) return setResult(SNET_BUSY);
  const uint64_t message = random64();
  if (!confirm) {
    const bool ok = sendPacket(DATA_FAST, 0, peer, message,
                               session_, ++txCounter_, bytes, length);
    return setResult(ok ? SNET_SENT : SNET_UDP_ERROR);
  }
  pendingMessage_ = message;
  pendingPeer_ = peer;
  pendingLength_ = length;
  if (length) memcpy(pending_, bytes, length);
  waitingAck_ = true;
  deliveryResult_ = SNET_TIMEOUT;
  const uint32_t start = millis();
  uint32_t lastAttempt = start;
  uint8_t retries = 0;
  bool sent = sendPacket(DATA_RELIABLE, ACK_REQUESTED, peer,
                         message, session_, ++txCounter_, pending_, length);
  while (waitingAck_ && millis() - start < config_.confirmTimeoutMs) {
    loop();
    if (WiFi.status() != WL_CONNECTED) {
      waitingAck_ = false;
      pendingPeer_ = 0;
      return setResult(SNET_NO_WIFI);
    }
    if (!ready()) {
      waitingAck_ = false;
      pendingPeer_ = 0;
      return setResult(SNET_NOT_READY);
    }
    const uint32_t now = millis();
    if (waitingAck_ && now - lastAttempt >= RETRY_MS && retries < 3) {
      ++retries;
      lastAttempt = now;
      sent = sendPacket(DATA_RELIABLE, ACK_REQUESTED | RETRANSMISSION,
                        peer, message, session_, ++txCounter_,
                        pending_, pendingLength_) || sent;
    }
    delay(1);
  }
  const int result = waitingAck_ ? (sent ? SNET_TIMEOUT : SNET_UDP_ERROR)
                                 : deliveryResult_;
  waitingAck_ = false;
  pendingPeer_ = 0;
  return setResult(result);
}

bool SerialNetClass::read(uint8_t* bytes, size_t capacity, size_t& length,
                          uint32_t& sourceId) {
  if (!inboxFull_ || capacity < inboxLength_ || (inboxLength_ && !bytes)) return false;
  length = inboxLength_;
  sourceId = inboxSource_;
  if (length) memcpy(bytes, inbox_, length);
  inboxFull_ = false;
  return true;
}
