#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <stdlib.h>
#include <string.h>

#ifndef ESP_NOW_TEST_IS_INITIATOR
#define ESP_NOW_TEST_IS_INITIATOR 1
#endif

#ifndef ESP_NOW_TEST_PHY_RATE
#define ESP_NOW_TEST_PHY_RATE WIFI_PHY_RATE_1M_L
#endif

constexpr bool IS_INITIATOR = ESP_NOW_TEST_IS_INITIATOR != 0;
constexpr wifi_phy_rate_t PHY_RATE = ESP_NOW_TEST_PHY_RATE;
constexpr uint8_t CHANNELS[] = {1, 6, 11};
constexpr size_t CHANNEL_COUNT = sizeof(CHANNELS) / sizeof(CHANNELS[0]);
constexpr uint32_t PACKET_MAGIC = 0xC3A11A7E;
constexpr uint32_t CHANNEL_HOP_MS = 250;
constexpr uint32_t DISCOVERY_INTERVAL_MS = 150;
constexpr uint32_t DISCOVERY_STATUS_INTERVAL_MS = 5000;
constexpr uint32_t PING_INTERVAL_MS = 1000;
constexpr uint32_t PONG_TIMEOUT_MS = 700;
constexpr uint32_t REPORT_INTERVAL_MS = 10000;
constexpr uint32_t POWER_LEVEL_INTERVAL_MS = 7000;
constexpr int INITIAL_TX_POWER_DBM = 20;
constexpr int MIN_TX_POWER_DBM = 2;
constexpr int MAX_TX_POWER_DBM = 20;
constexpr int8_t TX_POWER_LEVELS[] = {20, 17, 14, 11, 8, 5, 2};
constexpr size_t TX_POWER_LEVEL_COUNT =
    sizeof(TX_POWER_LEVELS) / sizeof(TX_POWER_LEVELS[0]);
constexpr uint32_t MIN_POWER_LEVEL_SAMPLES = 3;
constexpr double POWER_RSSI_TIE_MARGIN_DB = 1.0;
constexpr UBaseType_t RX_QUEUE_LENGTH = 8;

const uint8_t BROADCAST_MAC[6] = {
  0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};

enum PacketType : uint8_t {
  PACKET_HELLO = 1,
  PACKET_HELLO_ACK = 2,
  PACKET_PING = 3,
  PACKET_PONG = 4,
};

struct __attribute__((packed)) TestPacket {
  uint32_t magic;
  uint8_t type;
  uint32_t sequence;
  uint8_t channel;
  int8_t pingRssi;
  int8_t txPowerDbm;
};

struct ReceivedFrame {
  TestPacket packet;
  uint8_t mac[6];
  int8_t rssi;
};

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

struct PowerSweepResult {
  uint32_t samples = 0;
  int32_t rssiTotal = 0;
};

QueueHandle_t rxQueue;
volatile uint32_t droppedFrames = 0;
volatile uint32_t rxCallbackFrames = 0;
volatile uint32_t malformedFrames = 0;
bool initialized = false;
bool channelLocked = false;
bool sessionStarted = false;
uint8_t selectedChannel = 0;
uint8_t currentChannel = CHANNELS[0];
uint8_t channelIndex = 0;
uint32_t nextSequence = 0;
uint32_t pendingSequence = 0;
uint32_t sentAtUs = 0;
uint32_t lastHelloMs = 0;
uint32_t lastChannelHopMs = 0;
uint32_t lastStatusMs = 0;
uint32_t lastPingMs = 0;
uint32_t lastReportMs = 0;
bool waitingForPong = false;
int requestedTxPowerDbm = INITIAL_TX_POWER_DBM;
bool autoPowerSweepActive = false;
size_t powerLevelIndex = 0;
uint32_t powerLevelStartedMs = 0;
PowerSweepResult powerSweepResults[TX_POWER_LEVEL_COUNT];
char serialCommandBuffer[24];
size_t serialCommandLength = 0;
WindowStats stats;
uint32_t invalidPackets = 0;

const char *phyRateName() {
  switch (PHY_RATE) {
    case WIFI_PHY_RATE_1M_L:
      return "1 Mbps";
    case WIFI_PHY_RATE_2M_L:
      return "2 Mbps";
    case WIFI_PHY_RATE_5M_L:
      return "5.5 Mbps";
    case WIFI_PHY_RATE_11M_L:
      return "11 Mbps";
    default:
      return "desconhecida";
  }
}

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

uint8_t chooseChannel() {
  const int16_t networkCount = WiFi.scanNetworks();
  if (networkCount < 0) {
    Serial.printf("Falha ao escanear Wi-Fi (%d); usando canal 6.\r\n",
                  networkCount);
    return 6;
  }

  uint32_t scores[CHANNEL_COUNT] = {};
  for (int16_t network = 0; network < networkCount; ++network) {
    const int32_t networkChannel = WiFi.channel(network);
    const int32_t rssi = WiFi.RSSI(network);
    const uint32_t signalWeight =
        static_cast<uint32_t>(rssi + 100 > 0 ? rssi + 100 : 1);

    for (size_t candidate = 0; candidate < CHANNEL_COUNT; ++candidate) {
      const int32_t distance =
          abs(networkChannel - static_cast<int32_t>(CHANNELS[candidate]));
      if (distance <= 4) {
        scores[candidate] += signalWeight * (5 - distance);
      }
    }
  }
  WiFi.scanDelete();

  size_t bestIndex = 0;
  for (size_t i = 1; i < CHANNEL_COUNT; ++i) {
    if (scores[i] < scores[bestIndex]) {
      bestIndex = i;
    }
  }

  Serial.printf("Scan Wi-Fi: %d redes | scores ch1=%lu ch6=%lu ch11=%lu\r\n",
                networkCount, static_cast<unsigned long>(scores[0]),
                              static_cast<unsigned long>(scores[1]),
                              static_cast<unsigned long>(scores[2]));
  Serial.printf("Canal escolhido automaticamente: %u\r\n",
                CHANNELS[bestIndex]);
  return CHANNELS[bestIndex];
}

bool setRadioChannel(uint8_t channel) {
  const esp_err_t result =
      esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  if (result != ESP_OK) {
    Serial.printf("Falha ao mudar para canal %u: %d\r\n", channel, result);
    return false;
  }
  currentChannel = channel;
  return true;
}

bool addPeer(const uint8_t *mac, uint8_t channel) {
  esp_now_peer_info_t peer{};
  memcpy(peer.peer_addr, mac, sizeof(peer.peer_addr));
  peer.channel = channel;
  peer.encrypt = false;

  const esp_err_t result = esp_now_add_peer(&peer);
  if (result == ESP_OK || result == ESP_ERR_ESPNOW_EXIST) {
    return true;
  }
  Serial.printf("Falha ao adicionar peer: %d\r\n", result);
  return false;
}

void printTxPower() {
  int8_t power = 0;
  const esp_err_t result = esp_wifi_get_max_tx_power(&power);
  if (result != ESP_OK) {
    Serial.printf("Falha ao consultar potencia TX: %d\r\n", result);
    return;
  }
  Serial.printf("Limite TX efetivo do driver: %.2f dBm\r\n",
                power / 4.0f);
}

bool setTxPowerDbm(int dbm) {
  if (dbm < MIN_TX_POWER_DBM || dbm > MAX_TX_POWER_DBM) {
    Serial.printf("Potencia fora da faixa permitida: %d dBm\r\n", dbm);
    return false;
  }
  if (requestedTxPowerDbm == dbm) {
    return true;
  }

  const esp_err_t result =
      esp_wifi_set_max_tx_power(static_cast<int8_t>(dbm * 4));
  if (result != ESP_OK) {
    Serial.printf("Falha ao ajustar potencia TX para %d dBm: %d\r\n", dbm,
                  result);
    return false;
  }
  requestedTxPowerDbm = dbm;
  printTxPower();
  return true;
}

void startAutoPowerSweep() {
  if (!setTxPowerDbm(TX_POWER_LEVELS[0])) {
    return;
  }
  for (size_t i = 0; i < TX_POWER_LEVEL_COUNT; ++i) {
    powerSweepResults[i] = PowerSweepResult{};
  }
  powerLevelIndex = 0;
  powerLevelStartedMs = millis();
  autoPowerSweepActive = true;
  Serial.println("Busca automatica de potencia iniciada: 20 ate 2 dBm.");
}

void reportPowerLevel(size_t index) {
  const PowerSweepResult &result = powerSweepResults[index];
  if (result.samples == 0) {
    Serial.printf("Potencia %d dBm: sem respostas nesta etapa.\r\n",
                  TX_POWER_LEVELS[index]);
    return;
  }
  Serial.printf("Potencia %d dBm: %lu respostas | RSSI medio bidirecional "
                "%.1f dBm\r\n",
                TX_POWER_LEVELS[index],
                static_cast<unsigned long>(result.samples),
                static_cast<double>(result.rssiTotal) /
                    (2.0 * result.samples));
}

void advanceAutoPowerSweep(uint32_t nowMs) {
  if (!autoPowerSweepActive || waitingForPong ||
      static_cast<uint32_t>(nowMs - powerLevelStartedMs) <
          POWER_LEVEL_INTERVAL_MS) {
    return;
  }

  reportPowerLevel(powerLevelIndex);
  if (powerLevelIndex + 1 < TX_POWER_LEVEL_COUNT) {
    ++powerLevelIndex;
    powerLevelStartedMs = nowMs;
    if (!setTxPowerDbm(TX_POWER_LEVELS[powerLevelIndex])) {
      autoPowerSweepActive = false;
    }
    return;
  }

  size_t bestIndex = 0;
  bool foundMeasurement = false;
  double bestRssi = -1000.0;
  for (size_t i = 0; i < TX_POWER_LEVEL_COUNT; ++i) {
    const PowerSweepResult &result = powerSweepResults[i];
    if (result.samples < MIN_POWER_LEVEL_SAMPLES) {
      continue;
    }
    const double averageRssi =
        static_cast<double>(result.rssiTotal) / (2.0 * result.samples);
    if (!foundMeasurement ||
        averageRssi > bestRssi + POWER_RSSI_TIE_MARGIN_DB ||
        (averageRssi + POWER_RSSI_TIE_MARGIN_DB >= bestRssi &&
         TX_POWER_LEVELS[i] > TX_POWER_LEVELS[bestIndex])) {
      bestIndex = i;
      bestRssi = averageRssi;
      foundMeasurement = true;
    }
  }

  if (!foundMeasurement) {
    bestIndex = 0;
    Serial.println("Amostras insuficientes; mantendo potencia maxima.");
  }
  autoPowerSweepActive = false;
  if (!setTxPowerDbm(TX_POWER_LEVELS[bestIndex])) {
    return;
  }
  if (foundMeasurement) {
    Serial.printf("Busca concluida. Potencia escolhida: %d dBm "
                  "(RSSI medio bidirecional %.1f dBm).\r\n",
                  requestedTxPowerDbm, bestRssi);
  } else {
    Serial.printf("Busca concluida. Potencia escolhida: %d dBm.\r\n",
                  requestedTxPowerDbm);
  }
}

void handleSerialCommand(char *command) {
  if (command[0] == 'a' || command[0] == 'A') {
    if (!IS_INITIATOR || !sessionStarted) {
      Serial.println("Inicie/reinicie a busca no iniciador apos conectar.");
      return;
    }
    if (autoPowerSweepActive || waitingForPong) {
      Serial.println("Aguarde a etapa atual terminar antes de repetir a busca.");
      return;
    }
    startAutoPowerSweep();
    return;
  }
  if (command[0] != 'p' && command[0] != 'P') {
    Serial.println("Comandos no iniciador: p <dBm> (2-20) ou a (busca automatica).");
    return;
  }
  if (!IS_INITIATOR || !sessionStarted) {
    Serial.println("Ajuste de potencia coordenado pelo iniciador conectado.");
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

  if (!setTxPowerDbm(static_cast<int>(dbm))) {
    return;
  }
  autoPowerSweepActive = false;
  Serial.println("Busca automatica cancelada; o respondedor seguira os PINGs.");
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

void sendHello() {
  TestPacket packet{
      PACKET_MAGIC,
      PACKET_HELLO,
      ++nextSequence,
      selectedChannel,
      0,
      requestedTxPowerDbm,
  };
  const esp_err_t result =
      esp_now_send(BROADCAST_MAC, reinterpret_cast<const uint8_t *>(&packet),
                   sizeof(packet));
  if (result != ESP_OK) {
    Serial.printf("Falha ao enviar HELLO: %d\r\n", result);
  }
}

void sendHelloAck(const ReceivedFrame &frame) {
  TestPacket packet{
      PACKET_MAGIC,
      PACKET_HELLO_ACK,
      frame.packet.sequence,
      currentChannel,
      0,
      requestedTxPowerDbm,
  };
  const esp_err_t result =
      esp_now_send(frame.mac, reinterpret_cast<const uint8_t *>(&packet),
                   sizeof(packet));
  if (result != ESP_OK) {
    Serial.printf("Falha ao confirmar canal: %d\r\n", result);
  }
}

void sendPing() {
  TestPacket packet{
      PACKET_MAGIC,
      PACKET_PING,
      ++nextSequence,
      currentChannel,
      0,
      requestedTxPowerDbm,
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
}

void sendPong(const ReceivedFrame &frame) {
  TestPacket packet{
      PACKET_MAGIC,
      PACKET_PONG,
      frame.packet.sequence,
      currentChannel,
      frame.rssi,
      requestedTxPowerDbm,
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

    if (IS_INITIATOR) {
      if (frame.packet.type == PACKET_HELLO_ACK &&
          frame.packet.channel == selectedChannel) {
        if (!sessionStarted) {
          sessionStarted = true;
          channelLocked = true;
          lastPingMs = millis() - PING_INTERVAL_MS;
          lastReportMs = millis();
          Serial.printf("Respondedor encontrado: canal %u, RSSI %d dBm\r\n",
                        selectedChannel, frame.rssi);
          startAutoPowerSweep();
        }
      } else if (sessionStarted && waitingForPong &&
                 frame.packet.type == PACKET_PONG &&
                 frame.packet.sequence == pendingSequence) {
        const uint32_t rttUs = micros() - sentAtUs;
        waitingForPong = false;
        ++stats.received;
        stats.rttTotalUs += rttUs;
        if (rttUs < stats.rttMinUs) stats.rttMinUs = rttUs;
        if (rttUs > stats.rttMaxUs) stats.rttMaxUs = rttUs;
        stats.pongRssiTotal += frame.rssi;
        if (frame.rssi < stats.pongRssiMin) stats.pongRssiMin = frame.rssi;
        if (frame.rssi > stats.pongRssiMax) stats.pongRssiMax = frame.rssi;
        ++stats.pingRssiSamples;
        stats.pingRssiTotal += frame.packet.pingRssi;
        if (autoPowerSweepActive) {
          PowerSweepResult &result = powerSweepResults[powerLevelIndex];
          result.rssiTotal += frame.rssi + frame.packet.pingRssi;
          ++result.samples;
        }
        if (frame.packet.pingRssi < stats.pingRssiMin) {
          stats.pingRssiMin = frame.packet.pingRssi;
        }
        if (frame.packet.pingRssi > stats.pingRssiMax) {
          stats.pingRssiMax = frame.packet.pingRssi;
        }
      } else {
        ++invalidPackets;
      }
      continue;
    }

    if (frame.packet.type == PACKET_HELLO &&
        frame.packet.channel == currentChannel) {
      if (!channelLocked) {
        if (!addPeer(frame.mac, currentChannel)) {
          continue;
        }
        channelLocked = true;
        selectedChannel = currentChannel;
        sessionStarted = true;
        lastReportMs = millis();
        Serial.printf("Iniciador encontrado; canal auto: %u, RSSI %d dBm\r\n",
                      currentChannel, frame.rssi);
      }
      sendHelloAck(frame);
    } else if (sessionStarted && frame.packet.type == PACKET_PING) {
      if (frame.packet.txPowerDbm < MIN_TX_POWER_DBM ||
          frame.packet.txPowerDbm > MAX_TX_POWER_DBM ||
          !setTxPowerDbm(frame.packet.txPowerDbm)) {
        ++invalidPackets;
        continue;
      }
      ++stats.received;
      ++stats.pingRssiSamples;
      stats.pingRssiTotal += frame.rssi;
      if (frame.rssi < stats.pingRssiMin) stats.pingRssiMin = frame.rssi;
      if (frame.rssi > stats.pingRssiMax) stats.pingRssiMax = frame.rssi;
      sendPong(frame);
    } else {
      ++invalidPackets;
    }
  }
}

void printReceiveDiagnostics() {
  Serial.printf("RX callback: %lu | quadros malformados: %lu | "
                "fila cheia: %lu | pacotes ignorados: %lu\r\n",
                static_cast<unsigned long>(rxCallbackFrames),
                static_cast<unsigned long>(malformedFrames),
                static_cast<unsigned long>(droppedFrames),
                static_cast<unsigned long>(invalidPackets));
  invalidPackets = 0;
}

void printInitiatorReport() {
  const float lossPercent =
      stats.sent == 0 ? 0.0f : 100.0f * stats.lost / stats.sent;
  Serial.printf("\r\n--- Janela de %lu s (canal %u) ---\r\n",
                REPORT_INTERVAL_MS / 1000, selectedChannel);
  Serial.printf("Enviados: %lu | respostas: %lu | perdidos: %lu (%.1f%%)\r\n",
                static_cast<unsigned long>(stats.sent),
                static_cast<unsigned long>(stats.received),
                static_cast<unsigned long>(stats.lost), lossPercent);

  if (stats.received > 0) {
    Serial.printf("RTT: media %.2f ms | min %.2f ms | max %.2f ms\r\n",
                  static_cast<double>(stats.rttTotalUs) / stats.received /
                      1000.0,
                  stats.rttMinUs / 1000.0, stats.rttMaxUs / 1000.0);
    Serial.printf("RSSI PONG: media %.1f dBm | min %d | max %d\r\n",
                  static_cast<double>(stats.pongRssiTotal) / stats.received,
                  stats.pongRssiMin, stats.pongRssiMax);
    Serial.printf("RSSI PING no respondedor: media %.1f dBm | min %d | max %d\r\n",
                  static_cast<double>(stats.pingRssiTotal) /
                      stats.pingRssiSamples,
                  stats.pingRssiMin, stats.pingRssiMax);
  }
  printReceiveDiagnostics();
  stats = WindowStats{};
}

void printResponderReport() {
  Serial.printf("\r\n--- Janela de %lu s (canal %u) ---\r\n",
                REPORT_INTERVAL_MS / 1000, currentChannel);
  Serial.printf("PINGs recebidos: %lu | RSSI: ",
                static_cast<unsigned long>(stats.received));
  if (stats.pingRssiSamples > 0) {
    Serial.printf("media %.1f dBm | min %d | max %d\r\n",
                  static_cast<double>(stats.pingRssiTotal) /
                      stats.pingRssiSamples,
                  stats.pingRssiMin, stats.pingRssiMax);
  } else {
    Serial.println("sem amostras");
  }
  printReceiveDiagnostics();
  stats = WindowStats{};
}

void setup() {
  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, IS_INITIATOR ? HIGH : LOW);

  Serial.begin(115200);
  delay(500);
  Serial.println("\r\nTeste ESP-NOW com selecao automatica de canal");

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();

  if (IS_INITIATOR) {
    selectedChannel = chooseChannel();
    channelLocked = true;
    currentChannel = selectedChannel;
  } else {
    selectedChannel = 0;
    currentChannel = CHANNELS[0];
  }

  if (!setRadioChannel(currentChannel)) {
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

  const esp_err_t phyRateResult =
      esp_wifi_config_espnow_rate(WIFI_IF_STA, PHY_RATE);
  if (phyRateResult != ESP_OK) {
    Serial.printf("Falha ao configurar taxa PHY: %d\r\n", phyRateResult);
    return;
  }

  const esp_err_t txPowerResult = esp_wifi_set_max_tx_power(
      static_cast<int8_t>(INITIAL_TX_POWER_DBM * 4));
  if (txPowerResult != ESP_OK) {
    Serial.printf("Falha ao configurar potencia TX inicial: %d\r\n",
                  txPowerResult);
    return;
  }
  printTxPower();
  Serial.printf("Taxa PHY ESP-NOW: %s\r\n", phyRateName());

  if (IS_INITIATOR && !addPeer(BROADCAST_MAC, selectedChannel)) {
    return;
  }

  initialized = true;
  if (IS_INITIATOR) {
    Serial.printf("Papel: iniciador; procurando respondedor no canal %u.\r\n",
                  selectedChannel);
    Serial.println("Enviando anuncios de descoberta...");
    lastHelloMs = millis() - DISCOVERY_INTERVAL_MS;
    lastStatusMs = millis();
  } else {
    Serial.println("Papel: respondedor; procurando iniciador nos canais 1, 6, 11.");
    lastChannelHopMs = millis();
    lastStatusMs = millis();
  }
  Serial.println("No iniciador: p <dBm> (2-20) define manualmente; a repete busca automatica.");
  Serial.println("O iniciador inicia busca automatica ao conectar; use 'a' para repetir.");
}

void loop() {
  if (!initialized) {
    delay(1000);
    return;
  }

  processSerialCommands();
  processReceivedFrames();
  const uint32_t nowMs = millis();

  if (!IS_INITIATOR && !channelLocked &&
      static_cast<uint32_t>(nowMs - lastChannelHopMs) >= CHANNEL_HOP_MS) {
    channelIndex = (channelIndex + 1) % CHANNEL_COUNT;
    setRadioChannel(CHANNELS[channelIndex]);
    lastChannelHopMs = nowMs;
  }

  if (!sessionStarted) {
    if (IS_INITIATOR &&
        static_cast<uint32_t>(nowMs - lastHelloMs) >= DISCOVERY_INTERVAL_MS) {
      lastHelloMs = nowMs;
      sendHello();
    }
    if (static_cast<uint32_t>(nowMs - lastStatusMs) >=
        DISCOVERY_STATUS_INTERVAL_MS) {
      lastStatusMs = nowMs;
      if (IS_INITIATOR) {
        Serial.printf("Ainda procurando respondedor no canal %u...\r\n",
                      selectedChannel);
      } else {
        Serial.printf("Ainda procurando; canal de escuta atual: %u\r\n",
                      currentChannel);
      }
    }
    delay(1);
    return;
  }

  if (IS_INITIATOR) {
    advanceAutoPowerSweep(nowMs);
    if (waitingForPong &&
        static_cast<int32_t>(micros() - sentAtUs) >=
            static_cast<int32_t>(PONG_TIMEOUT_MS * 1000UL)) {
      waitingForPong = false;
      ++stats.lost;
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
