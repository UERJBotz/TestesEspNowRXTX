#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <stdlib.h>
#include <string.h>

constexpr uint8_t INITIAL_WIFI_CHANNEL = 6;
#ifndef ESP_NOW_TEST_IS_INITIATOR
#define ESP_NOW_TEST_IS_INITIATOR 1
#endif
constexpr bool IS_INITIATOR = ESP_NOW_TEST_IS_INITIATOR != 0;
constexpr int INITIAL_TX_POWER_DBM = 20;
constexpr int MIN_TX_POWER_DBM = 2;
constexpr int MAX_TX_POWER_DBM = 20;
uint8_t currentChannel = INITIAL_WIFI_CHANNEL;

const uint8_t BROADCAST_MAC[6] = {
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};

constexpr uint32_t PACKET_MAGIC = 0xC3A11A7E;
constexpr uint32_t PING_INTERVAL_MS = 1000;
constexpr uint32_t PONG_TIMEOUT_MS = 700;
constexpr uint32_t REPORT_INTERVAL_MS = 10000;
constexpr UBaseType_t RX_QUEUE_LENGTH = 8;

enum PacketType : uint8_t {
  PACKET_PING = 1,
  PACKET_PONG = 2,
};

struct __attribute__((packed)) TestPacket {
  uint32_t magic;
  uint8_t type;
  uint32_t sequence;
  int8_t pingRssi;
};

struct ReceivedFrame {
  TestPacket packet;
  uint8_t mac[6];
  int8_t rssi;
};

QueueHandle_t rxQueue;
volatile uint32_t droppedFrames = 0;
volatile uint32_t rxCallbackFrames = 0;
volatile uint32_t malformedFrames = 0;
bool ready = false;

uint32_t nextSequence = 0;
uint32_t sentAtUs = 0;
uint32_t lastPingMs = 0;
uint32_t lastReportMs = 0;
bool waitingForPong = false;
uint32_t pendingSequence = 0;

struct WindowStats {
  uint32_t sent = 0;
  uint32_t received = 0;
  uint32_t lost = 0;
  uint64_t rttTotalUs = 0;
  uint32_t rttMinUs = UINT32_MAX;
  uint32_t rttMaxUs = 0;
  int32_t pongRssiTotal = 0;
  int8_t pongRssiMin = INT8_MAX;
  int8_t pongRssiMax = INT8_MIN;
  uint32_t pingRssiSamples = 0;
  int32_t pingRssiTotal = 0;
  int8_t pingRssiMin = INT8_MAX;
  int8_t pingRssiMax = INT8_MIN;
};

WindowStats stats;
uint32_t totalSent = 0;
uint32_t totalReceived = 0;
uint32_t totalLost = 0;
uint32_t invalidPackets = 0;
uint32_t reportedRxCallbackFrames = 0;
uint32_t reportedMalformedFrames = 0;
uint32_t reportedDroppedFrames = 0;
int currentTxPowerDbm = INITIAL_TX_POWER_DBM;
char serialCommandBuffer[24];
size_t serialCommandLength = 0;

void onDataReceived(const esp_now_recv_info_t *info, const uint8_t *data,
                    int length) {
  if (info == nullptr || info->src_addr == nullptr || info->rx_ctrl == nullptr ||
      data == nullptr || rxQueue == nullptr) {
    ++malformedFrames;
    return;
  }

  ++rxCallbackFrames;
  if (length != sizeof(TestPacket)) {
    ++malformedFrames;
    return;
  }

  ReceivedFrame frame{};
  memcpy(&frame.packet, data, sizeof(frame.packet));
  memcpy(frame.mac, info->src_addr, sizeof(frame.mac));
  frame.rssi = info->rx_ctrl->rssi;

  if (xQueueSend(rxQueue, &frame, 0) != pdTRUE) {
    ++droppedFrames;
  }
}

bool addPeer(const uint8_t *mac) {
  esp_now_peer_info_t peer{};
  memcpy(peer.peer_addr, mac, sizeof(peer.peer_addr));
  peer.channel = 0;
  peer.encrypt = false;

  const esp_err_t result = esp_now_add_peer(&peer);
  if (result == ESP_OK || result == ESP_ERR_ESPNOW_EXIST) {
    return true;
  }

  Serial.printf("Falha ao adicionar peer: %d\r\n", result);
  return false;
}

bool setRadioChannel(uint8_t channel) {
  if (channel < 1 || channel > 13) {
    Serial.println("Canal invalido. Use um canal de 1 a 13.");
    return false;
  }
  if (channel == currentChannel) {
    Serial.printf("Este ESP ja esta no canal %u.\r\n", currentChannel);
    return true;
  }

  const esp_err_t result =
      esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  if (result != ESP_OK) {
    Serial.printf("Falha ao ajustar canal para %u: %d\r\n", channel, result);
    return false;
  }
  currentChannel = channel;
  Serial.printf("Canal local ajustado para %u. Ajuste tambem a outra placa.\r\n",
                currentChannel);
  return true;
}

void handleSerialCommand(char *command) {
  if (command[0] == 'c' || command[0] == 'C') {
    char *end = nullptr;
    const long channel = strtol(command + 1, &end, 10);
    while (*end == ' ' || *end == '\t') {
      ++end;
    }
    if (end == command + 1 || *end != '\0' || channel < 1 || channel > 13) {
      Serial.println("Canal invalido. Use c <canal>, de 1 a 13; exemplo: c 6");
      return;
    }
    setRadioChannel(static_cast<uint8_t>(channel));
    return;
  }

  if (command[0] != 'p' && command[0] != 'P') {
    Serial.println("Comandos: p <dBm> (2-20) ou c <canal> (1-13).");
    return;
  }

  char *end = nullptr;
  const long dbm = strtol(command + 1, &end, 10);
  while (*end == ' ' || *end == '\t') {
    ++end;
  }
  if (end == command + 1 || *end != '\0' ||
      dbm < MIN_TX_POWER_DBM || dbm > MAX_TX_POWER_DBM) {
    Serial.println("Potencia invalida. Use p <dBm>, de 2 a 20; exemplo: p 12");
    return;
  }

  const esp_err_t result =
      esp_wifi_set_max_tx_power(static_cast<int8_t>(dbm * 4));
  if (result != ESP_OK) {
    Serial.printf("Falha ao ajustar potencia TX: %d\r\n", result);
    return;
  }

  currentTxPowerDbm = static_cast<int>(dbm);
  Serial.printf("Limite maximo de TX configurado: %d dBm\r\n",
                currentTxPowerDbm);
}

void processSerialCommands() {
  while (Serial.available() > 0) {
    const char input = static_cast<char>(Serial.read());
    if (input == '\r' || input == '\n') {
      if (serialCommandLength > 0) {
        serialCommandBuffer[serialCommandLength] = '\0';
        handleSerialCommand(serialCommandBuffer);
        serialCommandLength = 0;
      }
    } else if (serialCommandLength < sizeof(serialCommandBuffer) - 1) {
      serialCommandBuffer[serialCommandLength++] = input;
    } else {
      serialCommandLength = 0;
      Serial.println("Comando muito longo; use p <dBm>.");
    }
  }
}

void sendPing() {
  TestPacket packet{
      PACKET_MAGIC,
      PACKET_PING,
      ++nextSequence,
      0,
  };

  const esp_err_t result =
      esp_now_send(BROADCAST_MAC, reinterpret_cast<const uint8_t *>(&packet),
                   sizeof(packet));
  if (result != ESP_OK) {
    Serial.printf("Falha ao enviar PING: %d\r\n", result);
    return;
  }

  pendingSequence = packet.sequence;
  sentAtUs = micros();
  waitingForPong = true;
  ++stats.sent;
  ++totalSent;
}

void sendPong(const ReceivedFrame &frame) {
  if (!addPeer(frame.mac)) {
    return;
  }

  TestPacket packet{
      PACKET_MAGIC,
      PACKET_PONG,
      frame.packet.sequence,
      frame.rssi,
  };

  const esp_err_t result =
      esp_now_send(frame.mac, reinterpret_cast<const uint8_t *>(&packet),
                   sizeof(packet));
  if (result != ESP_OK) {
    Serial.printf("Falha ao enviar PONG: %d\r\n", result);
  }
}

void processReceivedFrames() {
  ReceivedFrame frame{};
  while (xQueueReceive(rxQueue, &frame, 0) == pdTRUE) {
    if (frame.packet.magic != PACKET_MAGIC) {
      ++invalidPackets;
      continue;
    }

    if (!IS_INITIATOR && frame.packet.type == PACKET_PING) {
      ++stats.received;
      ++totalReceived;
      ++stats.pingRssiSamples;
      stats.pingRssiTotal += frame.rssi;
      if (frame.rssi < stats.pingRssiMin) stats.pingRssiMin = frame.rssi;
      if (frame.rssi > stats.pingRssiMax) stats.pingRssiMax = frame.rssi;
      sendPong(frame);
    } else if (IS_INITIATOR && frame.packet.type == PACKET_PONG &&
               waitingForPong && frame.packet.sequence == pendingSequence) {
      const uint32_t rttUs = micros() - sentAtUs;
      waitingForPong = false;
      ++stats.received;
      ++totalReceived;
      stats.rttTotalUs += rttUs;
      if (rttUs < stats.rttMinUs) stats.rttMinUs = rttUs;
      if (rttUs > stats.rttMaxUs) stats.rttMaxUs = rttUs;
      stats.pongRssiTotal += frame.rssi;
      if (frame.rssi < stats.pongRssiMin) stats.pongRssiMin = frame.rssi;
      if (frame.rssi > stats.pongRssiMax) stats.pongRssiMax = frame.rssi;
      ++stats.pingRssiSamples;
      stats.pingRssiTotal += frame.packet.pingRssi;
      if (frame.packet.pingRssi < stats.pingRssiMin) {
        stats.pingRssiMin = frame.packet.pingRssi;
      }
      if (frame.packet.pingRssi > stats.pingRssiMax) {
        stats.pingRssiMax = frame.packet.pingRssi;
      }
    } else {
      ++invalidPackets;
    }
  }
}

void printReceiveDiagnostics() {
  const uint32_t callbacks = rxCallbackFrames;
  const uint32_t malformed = malformedFrames;
  const uint32_t dropped = droppedFrames;
  Serial.printf("RX callback: %lu | quadros malformados: %lu | fila cheia: %lu"
                " | pacotes ignorados: %lu\r\n",
                static_cast<unsigned long>(callbacks -
                                           reportedRxCallbackFrames),
                static_cast<unsigned long>(malformed -
                                           reportedMalformedFrames),
                static_cast<unsigned long>(dropped - reportedDroppedFrames),
                static_cast<unsigned long>(invalidPackets));
  reportedRxCallbackFrames = callbacks;
  reportedMalformedFrames = malformed;
  reportedDroppedFrames = dropped;
  invalidPackets = 0;
}

void printInitiatorReport() {
  const float lossPercent =
      stats.sent == 0 ? 0.0f : 100.0f * stats.lost / stats.sent;

  Serial.printf("\r\n--- Janela de %lu s (iniciador, limite TX %d dBm) ---\r\n",
                REPORT_INTERVAL_MS / 1000, currentTxPowerDbm);
  Serial.printf("Enviados: %lu | respostas: %lu | perdidos: %lu (%.1f%%)\r\n",
                static_cast<unsigned long>(stats.sent),
                static_cast<unsigned long>(stats.received),
                static_cast<unsigned long>(stats.lost), lossPercent);

  if (stats.received > 0) {
    Serial.printf("RTT: media %.2f ms | min %.2f ms | max %.2f ms\r\n",
                  static_cast<double>(stats.rttTotalUs) / stats.received / 1000.0,
                  stats.rttMinUs / 1000.0, stats.rttMaxUs / 1000.0);
    Serial.printf("RSSI recebido (PONG): media %.1f dBm | min %d | max %d\r\n",
                  static_cast<double>(stats.pongRssiTotal) / stats.received,
                  stats.pongRssiMin, stats.pongRssiMax);
    Serial.printf("RSSI no outro ESP (PING): media %.1f dBm | min %d | max %d\r\n",
                  static_cast<double>(stats.pingRssiTotal) /
                      stats.pingRssiSamples,
                  stats.pingRssiMin, stats.pingRssiMax);
  }

  Serial.printf("Total acumulado: enviados %lu | respostas %lu | perdidos %lu\r\n",
                static_cast<unsigned long>(totalSent),
                static_cast<unsigned long>(totalReceived),
                static_cast<unsigned long>(totalLost));
  Serial.printf("Frames descartados por fila cheia: %lu\r\n",
                static_cast<unsigned long>(droppedFrames));
  printReceiveDiagnostics();
  stats = WindowStats{};
}

void printResponderReport() {
  Serial.printf("\r\n--- Janela de %lu s (respondedor, limite TX %d dBm) ---\r\n",
                REPORT_INTERVAL_MS / 1000, currentTxPowerDbm);
  Serial.printf("PINGs recebidos: %lu | RSSI do PING: ",
                static_cast<unsigned long>(stats.received));
  if (stats.pingRssiSamples > 0) {
    Serial.printf("media %.1f dBm | min %d | max %d\r\n",
                  static_cast<double>(stats.pingRssiTotal) /
                      stats.pingRssiSamples,
                  stats.pingRssiMin, stats.pingRssiMax);
  } else {
    Serial.println("sem amostras");
  }
  Serial.printf("Frames descartados por fila cheia: %lu\r\n",
                static_cast<unsigned long>(droppedFrames));
  printReceiveDiagnostics();
  stats = WindowStats{};
}

void setup() {
  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, IS_INITIATOR ? HIGH : LOW);

  Serial.begin(115200);
  delay(500);
  Serial.println("\nTeste de latencia e sinal ESP-NOW - ESP32-C3");

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  Serial.print("MAC deste ESP: ");
  Serial.println(WiFi.macAddress());

  const esp_err_t txPowerResult = esp_wifi_set_max_tx_power(
      static_cast<int8_t>(INITIAL_TX_POWER_DBM * 4));
  if (txPowerResult != ESP_OK) {
    Serial.printf("Falha ao configurar potencia TX inicial: %d\r\n",
                  txPowerResult);
    return;
  }

  const esp_err_t channelResult =
      esp_wifi_set_channel(currentChannel, WIFI_SECOND_CHAN_NONE);
  if (channelResult != ESP_OK) {
    Serial.printf("Falha ao configurar canal Wi-Fi: %d\r\n", channelResult);
    return;
  }

  rxQueue = xQueueCreate(RX_QUEUE_LENGTH, sizeof(ReceivedFrame));
  if (rxQueue == nullptr) {
    Serial.println("Falha ao criar fila de recepcao.");
    return;
  }

  if (esp_now_init() != ESP_OK) {
    Serial.println("Falha ao inicializar ESP-NOW.");
    return;
  }

  esp_now_register_recv_cb(onDataReceived);
  if (IS_INITIATOR && !addPeer(BROADCAST_MAC)) {
    return;
  }

  ready = true;
  Serial.printf("Papel: %s | canal: %u | PING por broadcast\r\n",
                IS_INITIATOR ? "iniciador" : "respondedor", currentChannel);
  Serial.printf("Limite maximo de TX: %d dBm\r\n", currentTxPowerDbm);
  Serial.println("Comandos: p <dBm> (2-20); c <canal> (1-13).");
  Serial.println("Aguardando comunicacao...");
  lastPingMs = millis();
  lastReportMs = millis();
}

void loop() {
  if (!ready) {
    delay(1000);
    return;
  }

  processSerialCommands();
  processReceivedFrames();
  const uint32_t nowMs = millis();

  if (IS_INITIATOR) {
    if (waitingForPong &&
        static_cast<int32_t>(micros() - sentAtUs) >=
            static_cast<int32_t>(PONG_TIMEOUT_MS * 1000UL)) {
      waitingForPong = false;
      ++stats.lost;
      ++totalLost;
    }

    if (!waitingForPong &&
        static_cast<uint32_t>(nowMs - lastPingMs) >= PING_INTERVAL_MS) {
      lastPingMs = nowMs;
      sendPing();
    }
  }

  if (static_cast<uint32_t>(nowMs - lastReportMs) >= REPORT_INTERVAL_MS &&
      (!IS_INITIATOR || !waitingForPong)) {
    lastReportMs = nowMs;
    if (IS_INITIATOR) {
      printInitiatorReport();
    } else {
      printResponderReport();
    }
  }

  delay(1);
}
