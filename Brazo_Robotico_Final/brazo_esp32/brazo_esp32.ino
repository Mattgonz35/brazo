/*
  Brazo robótico ESP32 controlado desde la web por MQTT
  Grupo Matías — 5 ejes: base, hombro, codo, muñeca, pinza (garra)

  Bibliotecas (Arduino IDE → Library Manager):
    - ESP32Servo   (Kevin Harrington)
    - PubSubClient (Nick O'Leary)
  Placa: "ESP32 Dev Module" (paquete esp32 de Espressif).

  Tópicos (deben coincidir con el panel web):
    <TOPIC_BASE>/cmd/base     ← web envía un entero (grados)
    <TOPIC_BASE>/cmd/hombro
    <TOPIC_BASE>/cmd/codo
    <TOPIC_BASE>/cmd/muneca
    <TOPIC_BASE>/cmd/pinza
    <TOPIC_BASE>/state/posicion  → ESP32 publica JSON {"base":90,"hombro":90,"codo":90,"muneca":90,"pinza":60}
    <TOPIC_BASE>/state/conexion  → "online" / "offline" (retenido + Last Will)
    <TOPIC_BASE>/state/aviso     → texto cuando se rechaza un comando

  Prueba sin web: abre el Monitor Serie a 115200 y escribe, por ejemplo:
    base 100   hombro 90   codo 80   muneca 90   pinza 50   home
*/

#include <WiFi.h>
#include <PubSubClient.h>
#include <ESP32Servo.h>

// ---------- LÍMITES DE CADA EJE (grados) ----------
// Orden: base, hombro, codo, muñeca, pinza.
// IMPORTANTE: verifica estos valores en TU brazo moviendo un eje a la vez
// desde el Monitor Serie. Si un servo zumba o choca, ese valor está fuera.
// Si los cambias aquí, cámbialos también en app.js (constante JOINTS).
constexpr int SAFE_MIN[6] = { 45,   0,  60,  45, 35,  45};   // hombro en grados del SERVO (0..180)
constexpr int HOME_POS[6] = { 90,  90,  90,  90, 60,  90};
constexpr int SAFE_MAX[6] = {135, 180, 120, 135, 90, 135};

// ---------- WI-FI (solo redes de 2.4 GHz) ----------
const char* WIFI_SSID     = "Estudiantes";
const char* WIFI_PASSWORD = "EstWifi.0224";

// ---------- MQTT ----------
const char* MQTT_HOST = "broker.hivemq.com";
constexpr uint16_t MQTT_PORT = 1883;
// El panel web arma este mismo prefijo: <identificador del grupo> + "/brazo"
const char* TOPIC_BASE = "grupo-matias-2026-a7c9/brazo";

// ---------- HARDWARE ----------
constexpr int N = 6;
constexpr uint8_t SERVO_PIN[N] = {32, 27, 33, 14, 25, 26};   // base G32, hombro G27, codo G33, muñeca G14, pinza G25, rotacion G26
const char* JOINT[N] = {"base", "hombro", "codo", "muneca", "pinza", "rotacion"};

constexpr int SERVO_MIN_US = 500;    // SG90/MG90S típicos
constexpr int SERVO_MAX_US = 2400;
constexpr int MOVE_STEP = 1;                          // grados por paso
constexpr unsigned long MOVE_INTERVAL_MS   = 20;      // 1°/20 ms = 50°/s
constexpr unsigned long STATE_MOVING_MS    = 150;     // publicar mientras se mueve
constexpr unsigned long STATE_HEARTBEAT_MS = 2000;    // latido estando quieto

Servo servo[N];
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

int current[N];
int target[N];
// El hombro (índice 1) NO se activa al encender: espera el primer comando.
constexpr int IDX_HOMBRO = 1;
bool hombroActivo = true;
constexpr int IDX_ROT = 5;
bool rotActiva = false;   // la rotacion espera su primer comando

// ---------- MODO BAILE ----------
// Baile sencillo: UNA articulacion a la vez, de la base a la pinza.
// Cada una va a un lado, al otro y vuelve al centro. Movimientos suaves.
// Cada fila: base, hombro(grados del brazo), codo, muñeca, pinza, rotacion
constexpr int N_PASOS = 18;
const int BAILE[N_PASOS][6] = {
  { 130,   0,  90,  90, 60,  90},   // base: un lado
  {  50,   0,  90,  90, 60,  90},   // base: el otro
  {  90,   0,  90,  90, 60,  90},   // base: centro
  {  90,  10,  90,  90, 60,  90},   // hombro: un lado
  {  90, -10,  90,  90, 60,  90},   // hombro: el otro
  {  90,   0,  90,  90, 60,  90},   // hombro: centro
  {  90,   0, 115,  90, 60,  90},   // codo: un lado
  {  90,   0,  65,  90, 60,  90},   // codo: el otro
  {  90,   0,  90,  90, 60,  90},   // codo: centro
  {  90,   0,  90,  90, 60, 130},   // rotacion: un lado
  {  90,   0,  90,  90, 60,  50},   // rotacion: el otro
  {  90,   0,  90,  90, 60,  90},   // rotacion: centro
  {  90,   0,  90, 130, 60,  90},   // muñeca: un lado
  {  90,   0,  90,  50, 60,  90},   // muñeca: el otro
  {  90,   0,  90,  90, 60,  90},   // muñeca: centro
  {  90,   0,  90,  90, 90,  90},   // pinza: abre completo
  {  90,   0,  90,  90, 35,  90},   // pinza: cierra
  {  90,   0,  90,  90, 60,  90},   // pinza: centro
};
constexpr int PASO_BAILE = 1;                 // misma velocidad suave que el control normal
constexpr unsigned long PAUSA_POSE_MS = 500;  // pausa entre cada movimiento
bool bailando = false;
int pasoActual = 0;
unsigned long llegoEn = 0;
void publishBaile();   // ya centrado: arranca sosteniendo el brazo recto
// HOMBRO en grados "del brazo": 0 = recto hacia arriba, +90 = adelante, -90 = atras.
// Servo real = 90 + HOMBRO_SENTIDO * angulo.  Si "+" lo lleva hacia atras, cambia a -1.
constexpr int HOMBRO_SENTIDO = 1;
constexpr int HOMBRO_MAX = 90;   // -90 (atras) a +90 (frente)
int hombroAServo(int a) { return 90 + HOMBRO_SENTIDO * a; }
int servoAHombro(int s) { return (s - 90) * HOMBRO_SENTIDO; }

unsigned long lastMqttAttempt = 0;
unsigned long lastWifiAttempt = 0;
unsigned long lastMove = 0;
unsigned long lastStatePub = 0;
bool stateDirty = true;
bool wifiWasConnected = false;

String topic(const char* suffix) {
  return String(TOPIC_BASE) + suffix;
}

int jointIndex(const String& name) {
  for (int i = 0; i < N; i++) {
    if (name == JOINT[i]) return i;
  }
  return -1;
}

void publishPosition() {
  if (!mqtt.connected()) return;
  char json[128];
  snprintf(json, sizeof(json),
           "{\"base\":%d,\"hombro\":%d,\"codo\":%d,\"muneca\":%d,\"pinza\":%d,\"rotacion\":%d}",
           current[0], servoAHombro(current[1]), current[2], current[3], current[4], current[5]);
  mqtt.publish(topic("/state/posicion").c_str(), json, false);
  lastStatePub = millis();
  stateDirty = false;
}

void publishBaile() {
  if (mqtt.connected()) mqtt.publish(topic("/state/baile").c_str(), bailando ? "on" : "off", false);
}

void publishWarning(const String& text) {
  Serial.println(text);
  if (mqtt.connected()) {
    mqtt.publish(topic("/state/aviso").c_str(), text.c_str(), false);
  }
}

void activarRotacion() {
  if (rotActiva) return;
  servo[IDX_ROT].attach(SERVO_PIN[IDX_ROT], SERVO_MIN_US, SERVO_MAX_US);
  servo[IDX_ROT].write(current[IDX_ROT]);
  rotActiva = true;
}

void ponerPose(int k) {
  for (int i = 0; i < N; i++) {
    int v = BAILE[k][i];
    if (i == IDX_HOMBRO) v = hombroAServo(v);
    target[i] = constrain(v, SAFE_MIN[i], SAFE_MAX[i]);
  }
}

void iniciarBaile() {
  activarRotacion();
  bailando = true;
  pasoActual = 0;
  llegoEn = 0;
  ponerPose(0);
  Serial.println("Baile: ON");
  publishBaile();
}

void detenerBaile() {
  if (!bailando) return;
  bailando = false;
  Serial.println("Baile: OFF");
  publishBaile();
}

void avanzarBaile() {
  if (!bailando) return;
  for (int i = 0; i < N; i++) if (current[i] != target[i]) { llegoEn = 0; return; }
  if (llegoEn == 0) { llegoEn = millis(); return; }
  if (millis() - llegoEn < PAUSA_POSE_MS) return;
  pasoActual = (pasoActual + 1) % N_PASOS;
  llegoEn = 0;
  ponerPose(pasoActual);
}

// Valida y aplica un comando (llega por MQTT o por el Monitor Serie).
void applyCommand(int i, const String& rawValue) {
  detenerBaile();
  String v = rawValue;
  v.trim();
  if (v.length() == 0 || v.length() > 4) {
    publishWarning("Rechazado " + String(JOINT[i]) + ": valor vacío o inválido");
    return;
  }
  for (unsigned int k = 0; k < v.length(); k++) {
    if (k == 0 && v[k] == '-' && i == IDX_HOMBRO && v.length() > 1) continue;  // solo el hombro admite negativos
    if (!isDigit(v[k])) {
      publishWarning("Rechazado " + String(JOINT[i]) + ": '" + v + "' no es un entero");
      return;
    }
  }
  int value = v.toInt();

  if (i == IDX_HOMBRO) {
    if (value < -HOMBRO_MAX || value > HOMBRO_MAX) {
      publishWarning("Rechazado hombro: " + String(value) + "° fuera de -" + String(HOMBRO_MAX) + " a " + String(HOMBRO_MAX) + "°");
      return;
    }
    value = hombroAServo(value);
  }

  if (value < SAFE_MIN[i] || value > SAFE_MAX[i]) {
    publishWarning("Rechazado " + String(JOINT[i]) + ": " + value +
                   "° fuera de " + SAFE_MIN[i] + "-" + SAFE_MAX[i] + "°");
    return;
  }

  if (i == IDX_ROT && !rotActiva) {
    servo[i].attach(SERVO_PIN[i], SERVO_MIN_US, SERVO_MAX_US);
    current[i] = value;
    servo[i].write(value);
    rotActiva = true;
  }
  if (i == IDX_HOMBRO && !hombroActivo) {
    // Primer comando: se conecta y va directo a ese ángulo
    servo[i].attach(SERVO_PIN[i], SERVO_MIN_US, SERVO_MAX_US);
    current[i] = value;
    servo[i].write(value);
    hombroActivo = true;
  }
  target[i] = value;
  if (i == IDX_HOMBRO) Serial.printf("Comando aceptado hombro: %d grados\n", servoAHombro(value));
  else Serial.printf("Comando aceptado %s: %d grados\n", JOINT[i], value);
}

void goHome() {
  detenerBaile();
  for (int i = 0; i < N; i++) {
    if (i == IDX_HOMBRO && !hombroActivo) continue;
    if (i == IDX_ROT && !rotActiva) continue;
    target[i] = HOME_POS[i];
  }
  Serial.println("Volviendo a HOME");
}

void onMqttMessage(char* rawTopic, byte* payload, unsigned int length) {
  String prefix = topic("/cmd/");
  String received(rawTopic);
  if (!received.startsWith(prefix)) return;

  String name = received.substring(prefix.length());

  String value;
  value.reserve(length);
  for (unsigned int k = 0; k < length && k < 8; k++) value += (char)payload[k];

  if (name == "home") { goHome(); return; }
  if (name == "baile") { if (value == "1") iniciarBaile(); else detenerBaile(); return; }

  int i = jointIndex(name);
  if (i < 0) return;
  applyCommand(i, value);
}

void connectMqtt() {
  if (mqtt.connected()) return;
  if (millis() - lastMqttAttempt < 4000) return;
  lastMqttAttempt = millis();

  // ID único por placa (los 6 bytes de la MAC).
  uint64_t mac = ESP.getEfuseMac();
  char clientId[32];
  snprintf(clientId, sizeof(clientId), "brazo-%04X%08X",
           (uint16_t)(mac >> 32), (uint32_t)mac);

  Serial.print("Conectando a MQTT... ");

  // Last Will: si la placa se apaga o pierde red, el broker publica "offline".
  String willTopic = topic("/state/conexion");
  if (mqtt.connect(clientId, willTopic.c_str(), 1, true, "offline")) {
    Serial.println("conectado");
    mqtt.subscribe(topic("/cmd/#").c_str());
    mqtt.publish(willTopic.c_str(), "online", true);
    publishPosition();
  } else {
    // -2 = no hay conexión TCP (la red puede bloquear el puerto 1883)
    Serial.printf("falló, estado MQTT: %d\n", mqtt.state());
  }
}

void handleWifi() {
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiWasConnected) {
      wifiWasConnected = true;
      Serial.print("Wi-Fi conectado. IP: ");
      Serial.println(WiFi.localIP());
    }
    return;
  }
  wifiWasConnected = false;
  if (millis() - lastWifiAttempt >= 10000) {
    lastWifiAttempt = millis();
    Serial.println("Reconectando a Wi-Fi...");
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
}

// Comandos por Monitor Serie: "base 100", "pinza 50", "home"
void handleSerial() {
  static String line;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      line.trim();
      if (line.length()) {
        line.toLowerCase();
        if (line == "baile") {
          iniciarBaile();
        } else if (line == "stop") {
          detenerBaile();
        } else if (line == "home") {
          goHome();
        } else {
          int sp = line.indexOf(' ');
          int i = sp > 0 ? jointIndex(line.substring(0, sp)) : -1;
          if (i < 0) Serial.println("Usa: base|hombro|codo|muneca|pinza|rotacion <grados>  o  home");
          else applyCommand(i, line.substring(sp + 1));
        }
      }
      line = "";
    } else if (line.length() < 32) {
      line += c;
    }
  }
}

void moveServos() {
  if (millis() - lastMove < MOVE_INTERVAL_MS) return;
  lastMove = millis();

  for (int i = 0; i < N; i++) {
    if (i == IDX_HOMBRO && !hombroActivo) continue;
    if (i == IDX_ROT && !rotActiva) continue;
    if (current[i] < target[i]) {
      current[i] = min(current[i] + (bailando ? PASO_BAILE : MOVE_STEP), target[i]);
    } else if (current[i] > target[i]) {
      current[i] = max(current[i] - (bailando ? PASO_BAILE : MOVE_STEP), target[i]);
    } else {
      continue;
    }
    servo[i].write(current[i]);
    stateDirty = true;
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);

  ESP32PWM::allocateTimer(0);
  ESP32PWM::allocateTimer(1);
  ESP32PWM::allocateTimer(2);
  ESP32PWM::allocateTimer(3);

  for (int i = 0; i < N; i++) {
    current[i] = HOME_POS[i];
    target[i]  = HOME_POS[i];
    servo[i].setPeriodHertz(50);
    if (i == IDX_ROT) continue;   // la rotacion no se mueve al encender
    servo[i].attach(SERVO_PIN[i], SERVO_MIN_US, SERVO_MAX_US);
    servo[i].write(current[i]);
    delay(150);   // arrancar los servos de a uno reduce el pico de corriente
  }

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lastWifiAttempt = millis();

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMqttMessage);
  mqtt.setBufferSize(256);
  mqtt.setKeepAlive(30);

  Serial.println("Brazo iniciado en pose HOME.");
  Serial.printf("Prefijo MQTT: %s\n", TOPIC_BASE);
  Serial.println("Comandos serie: base|hombro|codo|muneca|pinza|rotacion <grados>  o  home");
  Serial.println("Hombro: 0 = recto arriba, +90 = adelante, -90 = atras.  Baile: escribe baile / stop");
}

void loop() {
  // Los servos y el Monitor Serie funcionan aunque no haya Wi-Fi.
  handleSerial();
  moveServos();
  avanzarBaile();

  handleWifi();
  if (WiFi.status() != WL_CONNECTED) return;

  connectMqtt();
  if (!mqtt.connected()) return;
  mqtt.loop();

  unsigned long since = millis() - lastStatePub;
  if ((stateDirty && since >= STATE_MOVING_MS) || since >= STATE_HEARTBEAT_MS) {
    publishPosition();
  }
}
