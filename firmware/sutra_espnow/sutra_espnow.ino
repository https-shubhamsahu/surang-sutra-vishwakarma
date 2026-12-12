// SUTRA ESP-NOW relay chain: one sketch, three roles chosen at compile time.
//   -DSUTRA_ROLE=0  scout  (broadcasts a packet every 500 ms, watches ACKs)
//   -DSUTRA_ROLE=1  relay  (rebroadcasts each new packet once; needs -DNODE_ID=n)
//   -DSUTRA_ROLE=2  base   (logs one CSV line per new packet, sends ACKs)
// No Wi-Fi association: every node just broadcasts raw ESP-NOW frames on channel 1.
// Works on ESP32-C3 and classic ESP32, Arduino-ESP32 core 2.x and 3.x.

#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>

#define ROLE_SCOUT 0
#define ROLE_RELAY 1
#define ROLE_BASE  2

#ifndef SUTRA_ROLE
#error "Pass -DSUTRA_ROLE=0 (scout), 1 (relay) or 2 (base). See README.md"
#endif
#ifndef NODE_ID
#define NODE_ID 1                 // relays: give each a different id (1..9)
#endif

// Onboard LED. Default = ESP32-C3 SuperMini (GPIO8, lit when pin is LOW).
// Generic ESP32 devkit: -DLED_PIN=2 -DLED_ACTIVE_LOW=0
#ifndef LED_PIN
#define LED_PIN 8
#endif
#ifndef LED_ACTIVE_LOW
#define LED_ACTIVE_LOW 1
#endif

#define WIFI_CHANNEL   1
#define SEND_PERIOD_MS 500
#define START_TTL      4
#define MAX_PATH       4
#define MAGIC          0x5A
#define VERSION        1
#define TYPE_DATA      0          // scout -> base
#define TYPE_ACK       1          // base -> scout (src = ACK_SRC, seq = acked seq)
#define ACK_SRC        200
#define SCOUT_ID       10

// The over-the-air packet (24 bytes).
struct __attribute__((packed)) Packet {
  uint8_t  magic;
  uint8_t  version;
  uint8_t  type;
  uint8_t  src;                   // originating node id
  uint32_t seq;                   // counts up per scout packet
  uint8_t  hops;                  // +1 at every relay
  uint8_t  ttl;                   // -1 at every relay, relay stops at 0
  uint8_t  pathLen;               // how many ids are valid in path[]
  uint8_t  path[MAX_PATH];        // ids of the relays, in order
  uint32_t ts;                    // scout millis() when it was sent
};

static const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// ---------- LED (non-blocking blink) ----------
static uint32_t ledOffAt = 0;
static bool ledSolid = false;
static void ledWrite(bool on) { digitalWrite(LED_PIN, (on != (bool)LED_ACTIVE_LOW) ? HIGH : LOW); }
static void ledBlink() { ledWrite(true); ledOffAt = millis() + 60; }
static void ledUpdate() {
  if (ledSolid) { ledWrite(true); return; }
  if (ledOffAt && (int32_t)(millis() - ledOffAt) >= 0) { ledWrite(false); ledOffAt = 0; }
}

// ---------- Duplicate filter: ring of the last 32 (type,src,seq) ----------
struct Key { uint8_t type, src; uint32_t seq; };
static Key seen[32];
static uint8_t seenHead = 0;
static bool seenInit = false;
static bool alreadySeen(const Packet &p) {
  if (!seenInit) { for (auto &k : seen) k.src = 255; seenInit = true; }
  for (auto &k : seen)
    if (k.type == p.type && k.src == p.src && k.seq == p.seq) return true;
  seen[seenHead] = {p.type, p.src, p.seq};
  seenHead = (seenHead + 1) % 32;
  return false;
}

// ---------- Receive queue: callback only stores, loop() does the work ----------
struct Rx { Packet p; int8_t rssi; };
static Rx queue[8];
static volatile uint8_t qHead = 0, qTail = 0;

static void pushRx(const uint8_t *data, int len, int rssi) {
  if (len != (int)sizeof(Packet)) return;
  const Packet *p = (const Packet *)data;
  if (p->magic != MAGIC || p->version != VERSION) return;
  uint8_t next = (qHead + 1) % 8;
  if (next == qTail) return;      // queue full, drop
  memcpy(&queue[qHead].p, p, sizeof(Packet));
  queue[qHead].rssi = rssi;
  qHead = next;
}

#if ESP_ARDUINO_VERSION_MAJOR >= 3
// Core 3.x: RSSI of the last hop is in rx_ctrl.
static void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  pushRx(data, len, info->rx_ctrl->rssi);
}
#else
// Core 2.x gives no RSSI in this callback; report 0 (unknown).
static void onRecv(const uint8_t *mac, const uint8_t *data, int len) {
  pushRx(data, len, 0);
}
#endif

static void sendPacket(const Packet &p) {
  esp_now_send(BCAST, (const uint8_t *)&p, sizeof(Packet));
}

// ---------- Relay: forward after a small random delay so relays don't collide ----------
#if SUTRA_ROLE == ROLE_RELAY
static Packet fwd[8];
static uint32_t fwdAt[8];
static bool fwdUsed[8];
static void relayHandle(const Packet &in) {
  if (alreadySeen(in) || in.ttl == 0) return;
  for (int i = 0; i < 8; i++) if (!fwdUsed[i]) {
    fwd[i] = in;
    fwd[i].hops = in.hops + 1;
    fwd[i].ttl = in.ttl - 1;
    if (fwd[i].pathLen < MAX_PATH) fwd[i].path[fwd[i].pathLen++] = NODE_ID;
    fwdAt[i] = millis() + random(3, 15);
    fwdUsed[i] = true;
    return;
  }
}
static void relayTick() {
  for (int i = 0; i < 8; i++)
    if (fwdUsed[i] && (int32_t)(millis() - fwdAt[i]) >= 0) {
      sendPacket(fwd[i]);
      ledBlink();
      fwdUsed[i] = false;
    }
}
#endif

// ---------- Scout ----------
#if SUTRA_ROLE == ROLE_SCOUT
static uint32_t seqNo = 0, lastSend = 0;
static bool acked[16];            // acked[seq % 16]: did the base ACK this packet?
static void scoutHandle(const Packet &in) {
  if (in.type == TYPE_ACK && in.src == ACK_SRC) acked[in.seq % 16] = true;
}
static void scoutTick() {
  if (millis() - lastSend < SEND_PERIOD_MS) return;
  lastSend = millis();
  Packet p = {MAGIC, VERSION, TYPE_DATA, SCOUT_ID, seqNo, 0, START_TTL, 0, {0}, millis()};
  acked[seqNo % 16] = false;
  sendPacket(p);
  ledBlink();
  // Ack rate over the 10 packets ending 3 packets ago (gives ACKs time to come back).
  if (seqNo >= 13) {
    int got = 0;
    for (uint32_t s = seqNo - 12; s <= seqNo - 3; s++) got += acked[s % 16];
    ledSolid = (got < 5);         // below 50%: LED solid = "drop a relay now"
    Serial.printf("scout seq=%lu ack10=%d/10%s\n", (unsigned long)seqNo, got, ledSolid ? " DROP RELAY" : "");
  }
  seqNo++;
}
#endif

// ---------- Base ----------
#if SUTRA_ROLE == ROLE_BASE
// Ring of first-seen scout packets (time, seq) used for the 30 s delivery stat.
static uint32_t winT[80], winSeq[80];
static uint8_t winN = 0, winHead = 0;
static uint32_t lastSeq = 0, lastStat = 0;
static bool haveSeq = false;

static void baseHandle(const Packet &in, int rssi) {
  if (in.type != TYPE_DATA) return;
  // Scout rebooted (seq jumped far back): forget old state so stats restart.
  if (haveSeq && in.seq + 20 < lastSeq) { winN = 0; seenInit = false; haveSeq = false; }
  if (alreadySeen(in)) return;
  lastSeq = in.seq; haveSeq = true;
  // One CSV line per first-seen packet: base_ms,src,seq,hops,path,rssi_last_hop_dbm
  Serial.printf("%lu,%u,%lu,%u,", (unsigned long)millis(), in.src, (unsigned long)in.seq, in.hops);
  if (in.pathLen == 0) Serial.print("-");
  for (int i = 0; i < in.pathLen; i++) { if (i) Serial.print(">"); Serial.print(in.path[i]); }
  Serial.printf(",%d\n", rssi);
  winT[winHead] = millis(); winSeq[winHead] = in.seq;
  winHead = (winHead + 1) % 80; if (winN < 80) winN++;
  ledBlink();
  // Tell the scout (relays forward this ACK the same way).
  Packet a = {MAGIC, VERSION, TYPE_ACK, ACK_SRC, in.seq, 0, START_TTL, 0, {0}, millis()};
  sendPacket(a);
}
static void baseTick() {
  if (millis() - lastStat < 5000) return;
  lastStat = millis();
  uint32_t lo = 0xFFFFFFFF, hi = 0; int rx = 0;
  for (int i = 0; i < winN; i++)
    if (millis() - winT[i] <= 30000) { rx++; lo = min(lo, winSeq[i]); hi = max(hi, winSeq[i]); }
  // Expected = every seq from the first to the last one heard in the window.
  uint32_t exp = rx ? hi - lo + 1 : 0;
  Serial.printf("#STAT rx=%d exp=%lu delivery=%.0f%%\n", rx, (unsigned long)exp, exp ? 100.0 * rx / exp : 0.0);
}
#endif

void setup() {
  Serial.begin(115200);
#if SUTRA_ROLE != ROLE_BASE && defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);       // battery nodes: never wait for a USB host
#endif
  pinMode(LED_PIN, OUTPUT);
  ledWrite(false);
  WiFi.mode(WIFI_STA);            // radio on, but never connects to any network
  WiFi.disconnect();
  esp_wifi_set_channel(WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) { Serial.println("#ERR esp_now_init failed"); while (true) delay(1000); }
  esp_now_register_recv_cb(onRecv);
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BCAST, 6);
  peer.channel = 0;               // 0 = current channel
  peer.ifidx = WIFI_IF_STA;
  peer.encrypt = false;
  esp_now_add_peer(&peer);
  randomSeed(esp_random());
#if SUTRA_ROLE == ROLE_BASE
  Serial.println("#SUTRA base ready. columns: base_ms,src,seq,hops,path,rssi_last_hop_dbm");
#elif SUTRA_ROLE == ROLE_RELAY
  Serial.printf("#SUTRA relay %d ready\n", NODE_ID);
#else
  Serial.println("#SUTRA scout ready");
#endif
}

void loop() {
  while (qTail != qHead) {        // handle everything the callback queued
    Rx r = queue[qTail];
    qTail = (qTail + 1) % 8;
#if SUTRA_ROLE == ROLE_RELAY
    relayHandle(r.p);
#elif SUTRA_ROLE == ROLE_BASE
    baseHandle(r.p, r.rssi);
#else
    scoutHandle(r.p);
#endif
  }
#if SUTRA_ROLE == ROLE_RELAY
  relayTick();
#elif SUTRA_ROLE == ROLE_BASE
  baseTick();
#else
  scoutTick();
#endif
  ledUpdate();
}
