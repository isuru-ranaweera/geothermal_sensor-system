#include <WiFi.h>
#include <PubSubClient.h>

// ---------- Wi-Fi ----------
const char* ssid     = "raspberry";
const char* password = "raspberry123";

// ---------- MQTT (Pi broker) ----------
const char* mqtt_server = "10.3.141.1";   // pi's ip address
const int   mqtt_port   = 1883;
const char* pub_topic   = "sensors/xiao_s3/state";

// ---------- Pins ----------
const int vibPin    = 3;  // vibration #1 (DFR0052)
const int vibPin2   = 2;  // vibration #2 (DFR0052)
const int curntPin  = 1;  // current #1 (SEN0211 20A)
const int curntPin2 = 4;  // current #2 (SEN0211 20A)

// ---------- ADC / RMS ----------
#define ADC_RES 4095.0
#define VREF    3.3
const uint32_t SAMPLE_US   = 200;   // ~5 kHz
const int      RMS_SAMPLES = 200;   // ~40 ms @ 5 kHz
#define ACTectionRange      20.0    // DFRobot 20A scaling

// Current #1
float    zeroOffsetV1  = 1.5f;  // calibrated at boot
float    current1Rms   = 0.0f;
double   sumSquares1   = 0.0;

// Current #2
float    zeroOffsetV2  = 1.5f;  // calibrated at boot
float    current2Rms   = 0.0f;
double   sumSquares2   = 0.0;

// Sampling scheduler (shared) for current sensors
uint32_t nextSampleAt  = 0;
int      sampCount     = 0;

// vib sensors Fixed-rate sampler @ 1 kHz, aggregate avg+peak over publish window (~1000ms)
const uint32_t VIB_SAMPLE_US = 1000; // 1 kHz
uint32_t nextVibSampleAt = 0;

// vib #1 window stats
uint32_t vib1Sum = 0;
uint32_t vib1Cnt = 0;
uint16_t vib1Peak = 0;

// vib #2 window stats
uint32_t vib2Sum = 0;
uint32_t vib2Cnt = 0;
uint16_t vib2Peak = 0;

// ---------- Globals ----------
WiFiClient espClient;
PubSubClient client(espClient);
unsigned long lastMsgMs = 0;

// ---------- Prototypes ----------
void setup_wifi();
void reconnect();
void calibrateZeros();
void startSampler();
bool updateCurrentSamplers(float& outI1, float& outI2);

// vibration helpers
void startVibrationSampler();
void updateVibrationSampler();

// ======================= SETUP =======================
void setup() {
  Serial.begin(115200);
  delay(200);

  analogReadResolution(12);

  setup_wifi();

  client.setServer(mqtt_server, mqtt_port);

  calibrateZeros();
  startSampler();
  startVibrationSampler();   // <-- start fixed-rate vib sampler
}

// ======================= LOOP =======================
void loop() {
  if (!client.connected()) reconnect();
  client.loop();

  // ---- Fixed-rate vibration sampling (1 kHz) ----
  updateVibrationSampler();

  // ---- Current RMS ----
  bool windowDone = updateCurrentSamplers(current1Rms, current2Rms);

  // ---- Debug print sometimes ----
  static unsigned long lastPrint = 0;
  unsigned long now = millis();
  if ((now - lastPrint >= 200) || windowDone) {
    lastPrint = now;
    float vib1Avg = vib1Cnt ? (float)vib1Sum / vib1Cnt : 0.0f;
    float vib2Avg = vib2Cnt ? (float)vib2Sum / vib2Cnt : 0.0f;

    Serial.print("WiFi=");
    Serial.print((WiFi.status() == WL_CONNECTED) ? "OK" : "DIS");
    Serial.print("  Vib1[peak/avg]="); Serial.print(vib1Peak); Serial.print("/"); Serial.print(vib1Avg, 1);
    Serial.print("  Vib2[peak/avg]="); Serial.print(vib2Peak); Serial.print("/"); Serial.print(vib2Avg, 1);
    Serial.print("  I1_RMS(A)=");  Serial.print(current1Rms, 3);
    Serial.print("  I2_RMS(A)=");  Serial.println(current2Rms, 3);
  }

  // ---- Publish every ~1000ms ----
  if (now - lastMsgMs > 1000 && client.connected()) {
    lastMsgMs = now;

    float vib1Avg = vib1Cnt ? (float)vib1Sum / vib1Cnt : 0.0f;
    float vib2Avg = vib2Cnt ? (float)vib2Sum / vib2Cnt : 0.0f;

    char payload[256];
    // keep original fields (vibration_1/2) as AVG, add *_peak so you won't miss spikes
    snprintf(payload, sizeof(payload),
             "{\"vibration_1\":%u,"
              "\"vibration_2\":%u,"
              "\"current_1\":%.3f,\"current_2\":%.3f}",
             (unsigned)vib1Peak,
             (unsigned)vib2Peak,
             current1Rms, current2Rms);

    client.publish(pub_topic, payload);

    // reset vib aggregation window
    vib1Sum = vib1Cnt = 0; vib1Peak = 0;
    vib2Sum = vib2Cnt = 0; vib2Peak = 0;
  }
}

// ======================= Wi-Fi =======================
void setup_wifi() {
  delay(10);
  Serial.println();
  Serial.print("Connecting to "); Serial.println(ssid);

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nWiFi connected. IP:");
  Serial.println(WiFi.localIP());
}

// ======================= MQTT =======================
void reconnect() {
  while (!client.connected()) {
    Serial.print("Attempting MQTT connection...");
    String cid = "esp32s3-" + String((uint32_t)ESP.getEfuseMac(), HEX);
    if (client.connect(cid.c_str())) {
      Serial.println("connected");
    } else {
      Serial.print("failed, rc="); Serial.print(client.state());
      Serial.println(" — retrying in 5 seconds");
      delay(5000);
    }
  }
}

// ======================= SENSORS (current) =======================
void calibrateZeros() {
  // Average some samples at no-load to get DC midpoints for BOTH current sensors
  const int N = 800;
  double acc1 = 0.0;
  double acc2 = 0.0;

  for (int i = 0; i < N; i++) {
    int raw1 = analogRead(curntPin);
    int raw2 = analogRead(curntPin2);
    acc1 += (raw1 / ADC_RES) * VREF;
    acc2 += (raw2 / ADC_RES) * VREF;
    delayMicroseconds(50);
  }
  zeroOffsetV1 = acc1 / N; // volts
  zeroOffsetV2 = acc2 / N; // volts

  Serial.print("Zero1(V)="); Serial.print(zeroOffsetV1, 4);
  Serial.print("  Zero2(V)="); Serial.println(zeroOffsetV2, 4);
}

void startSampler() {
  sampCount     = 0;
  sumSquares1   = 0.0;
  sumSquares2   = 0.0;
  nextSampleAt  = micros();
}

// Take one sample for BOTH current sensors at the scheduled times.
// Returns true when a full RMS window finishes (for prints).
bool updateCurrentSamplers(float& outI1, float& outI2) {
  uint32_t now = micros();
  if ((int32_t)(now - nextSampleAt) >= 0) {
    nextSampleAt += SAMPLE_US;

    // Read both current channels each tick
    int raw1 = analogRead(curntPin);
    int raw2 = analogRead(curntPin2);

    float v1 = (raw1 / ADC_RES) * VREF;   // volts at ADC
    float v2 = (raw2 / ADC_RES) * VREF;

    float c1 = v1 - zeroOffsetV1;         // centered volts
    float c2 = v2 - zeroOffsetV2;

    sumSquares1 += (double)c1 * (double)c1;
    sumSquares2 += (double)c2 * (double)c2;
    sampCount++;

    if (sampCount >= RMS_SAMPLES) {
      float Vrms_adc1   = sqrt(sumSquares1 / sampCount);
      float Vrms_adc2   = sqrt(sumSquares2 / sampCount);

      float Vrms_probe1 = Vrms_adc1 / 2.0f; // conditioner ≈ x2 gain
      float Vrms_probe2 = Vrms_adc2 / 2.0f;

      outI1 = Vrms_probe1 * ACTectionRange; // amperes (20A range)
      outI2 = Vrms_probe2 * ACTectionRange; // amperes (20A range)

      sampCount   = 0;
      sumSquares1 = 0.0;
      sumSquares2 = 0.0;
      return true;
    }
  }
  return false;
}

// ======================= SENSORS (vibration) =======================
void startVibrationSampler() {
  vib1Sum = vib1Cnt = 0; vib1Peak = 0;
  vib2Sum = vib2Cnt = 0; vib2Peak = 0;
  nextVibSampleAt = micros();
}

void updateVibrationSampler() {
  uint32_t now = micros();
  if ((int32_t)(now - nextVibSampleAt) >= 0) {
    nextVibSampleAt += VIB_SAMPLE_US;

    // vib #1
    int r1 = analogRead(vibPin);
    uint16_t u1 = (r1 < 0) ? 0 : (r1 > 4095 ? 4095 : (uint16_t)r1);
    vib1Sum += u1; vib1Cnt++;
    if (u1 > vib1Peak) vib1Peak = u1;

    // vib #2
    int r2 = analogRead(vibPin2);
    uint16_t u2 = (r2 < 0) ? 0 : (r2 > 4095 ? 4095 : (uint16_t)r2);
    vib2Sum += u2; vib2Cnt++;
    if (u2 > vib2Peak) vib2Peak = u2;
  }
}
