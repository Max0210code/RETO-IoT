#include <Wire.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Adafruit_MPU6050.h>
#include <Adafruit_Sensor.h>
#include "MAX30105.h"
#include "spo2_algorithm.h"
#include <OneWire.h>
#include <DallasTemperature.h>

// 1. CONFIGURACION DE RED Y MQTT (Prueba hecha con internet de casa)
const char* WIFI_SSID   = "Totalplay-84B4"; 
const char* WIFI_PASS   = "84B40CD0QX3E9tyH
";

const char* MQTT_SERVER = "broker.hivemq.com";
const int   MQTT_PORT   = 1883;
const char* DEVICE_ID   = "eq08";
const char* MQTT_TOPIC  = "reto2026/eq08/data.";
const char* MQTT_CLIENT = "ESP32-Reto2026-eq08";

WiFiClient espClient;
PubSubClient mqttClient(espClient);

// 2. OBJETOS DE SENSORES Y PINES
Adafruit_MPU6050 mpu;
MAX30105 particleSensor;

#define ONE_WIRE_BUS 4
OneWire oneWire(ONE_WIRE_BUS);
DallasTemperature tempSensor(&oneWire);

// Esta es la configuración para el led RGB de alarma
const int PIN_R = 5;
const int PIN_G = 18;
const int PIN_B = 19;
const bool ES_ANODO_COMUN = false;

// 3. ESTADOS, TIEMPOS Y UMBRALES
const int ESTADO_ESPERA    = 0;
const int ESTADO_MIDIENDO  = 1;
const int ESTADO_RESULTADO = 2;
int estadoActual = ESTADO_ESPERA;

const unsigned long DURACION_MEDICION   = 30000;
const unsigned long DURACION_RESULTADO  = 10000;
const unsigned long TOLERANCIA_SIN_DEDO = 1500;

const int   BPM_MIN        = 60;
const int   BPM_MAX        = 100;
const int   SPO2_MIN       = 95;
const float TEMP_MIN       = 31.0;
const float TEMP_MAX       = 37.5;
const float UMBRAL_CAIDA_G = 2.50;

// 4. VARIABLES DE MEDICION Y CONTROL
uint32_t irBuffer[100];
uint32_t redBuffer[100];
int bufferIndex = 0;

const int MAX_MUESTRAS = 40;
int historialBPM[MAX_MUESTRAS];
int contadorBPM = 0;

int historialSpO2[MAX_MUESTRAS];
int contadorSpO2 = 0;

float sumaTemp = 0.0;
int contadorTemp = 0;

int bpmFinal = 0;
int spo2Final = 0;
float tempFinal = 0.0;
float ultimaFuerzaG = 1.00;

unsigned long tiempoInicioMedicion  = 0;
unsigned long tiempoInicioResultado = 0;
unsigned long tiempoPerdioDedo      = 0;
unsigned long ultimoTiempoTemp      = 0;
unsigned long ultimoTiempoMPU       = 0;
unsigned long ultimoParpadeo        = 0;
unsigned long tiempoInicioCaida     = 0;
unsigned long ultimoIntentoMQTT     = 0;

bool caidaDetectada       = false;
bool ledParpadeoEncendido = false;
bool dedoPresente         = false;

void ponerColor(bool r, bool g, bool b) {
  if (ES_ANODO_COMUN) {
    digitalWrite(PIN_R, r ? LOW : HIGH);
    digitalWrite(PIN_G, g ? LOW : HIGH);
    digitalWrite(PIN_B, b ? LOW : HIGH);
  } else {
    digitalWrite(PIN_R, r ? HIGH : LOW);
    digitalWrite(PIN_G, g ? HIGH : LOW);
    digitalWrite(PIN_B, b ? HIGH : LOW);
  }
}

void conectarWiFi() {
  Serial.print("Conectando a Wi-Fi: ");
  Serial.println(WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("");
  Serial.print("Wi-Fi conectado. IP: ");
  Serial.println(WiFi.localIP());
}

void conectarMQTT() {
  Serial.print("Conectando al broker MQTT (");
  Serial.print(MQTT_SERVER);
  Serial.print(")... ");
  if (mqttClient.connect(MQTT_CLIENT)) {
    Serial.println("conectado!");
  } else {
    Serial.print("fallo, rc=");
    Serial.println(mqttClient.state());
  }
}

int calcularMediana(int datos[], int cantidad) {
  if (cantidad == 0) return 0;
  for (int i = 0; i < cantidad - 1; i++) {
    for (int j = 0; j < cantidad - i - 1; j++) {
      if (datos[j] > datos[j + 1]) {
        int temp = datos[j];
        datos[j] = datos[j + 1];
        datos[j + 1] = temp;
      }
    }
  }
  return datos[cantidad / 2];
}

bool evaluarAlarmaYLED() {
  if (caidaDetectada) {
    ponerColor(true, false, false);
    return true;
  }
  if (spo2Final > 0 && spo2Final < SPO2_MIN) {
    ponerColor(false, false, true);
    return true;
  }
  if (bpmFinal > 0 && (bpmFinal < BPM_MIN || bpmFinal > BPM_MAX)) {
    ponerColor(true, false, true);
    return true;
  }
  if (tempFinal > -100.0 && (tempFinal < TEMP_MIN || tempFinal > TEMP_MAX)) {
    ponerColor(true, true, false);
    return true;
  }
  ponerColor(false, true, false);
  return false;
}

void construirYPublicarJSON(float fuerzaG, bool esCaida) {
  bool hayAlarma = evaluarAlarmaYLED();
  float tempRedondeada   = round(tempFinal * 100.0) / 100.0;
  float fuerzaRedondeada = round(fuerzaG * 100.0) / 100.0;

  StaticJsonDocument<256> doc;
  doc["id_dispositivo"] = DEVICE_ID;
  doc["marca_tiempo"]   = (unsigned long)(millis() / 1000);
  doc["spo2"]           = spo2Final;
  doc["frecuencia_bpm"] = bpmFinal;
  doc["temp_c"]         = tempRedondeada;
  doc["fuerza_imp"]     = fuerzaRedondeada;
  doc["caida_conf"]     = esCaida;
  doc["alarma"]         = hayAlarma;

  char payload[256];
  serializeJson(doc, payload);

  Serial.println("Payload JSON generado:");
  Serial.println(payload);

  if (mqttClient.connected()) {
    bool enviado = mqttClient.publish(MQTT_TOPIC, payload);
    if (enviado) {
      Serial.print("Publicado correctamente en: ");
      Serial.println(MQTT_TOPIC);
    } else {
      Serial.println("Error al publicar en MQTT.");
    }
  } else {
    Serial.println("Sin conexion MQTT: el mensaje no se pudo publicar.");
  }
}

void iniciarNuevaMedicion(unsigned long ahora) {
  estadoActual = ESTADO_MIDIENDO;
  tiempoInicioMedicion = ahora;
  tiempoPerdioDedo = 0;
  ultimoTiempoTemp = ahora;
  bufferIndex = 0;
  contadorBPM = 0;
  contadorSpO2 = 0;
  sumaTemp = 0.0;
  contadorTemp = 0;
  tempSensor.requestTemperatures();
  Serial.println("Dedo detectado. Midiendo durante 30 segundos...");
}

void setup() {
  Serial.begin(115200);
  Wire.begin();
  pinMode(PIN_R, OUTPUT);
  pinMode(PIN_G, OUTPUT);
  pinMode(PIN_B, OUTPUT);

  ponerColor(true, false, false); delay(250);
  ponerColor(false, true, false); delay(250);
  ponerColor(false, false, true); delay(250);
  ponerColor(false, false, false);

  conectarWiFi();
  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  mqttClient.setBufferSize(512);
  conectarMQTT();

  if (!mpu.begin()) {
    Serial.println("Error al iniciar MPU6050");
    while (1) yield();
  }
  if (!particleSensor.begin(Wire, I2C_SPEED_FAST)) {
    Serial.println("Error al iniciar MAX30102");
    while (1) yield();
  }

  particleSensor.setup(60, 4, 2, 100, 411, 4096);
  tempSensor.begin();
  tempSensor.setWaitForConversion(false);
  tempSensor.requestTemperatures();
  ultimoTiempoMPU = millis();
  Serial.println("Sistema listo. Coloca tu dedo en el MAX30102 o simula una caida.");
}

void loop() {
  unsigned long ahora = millis();

  if (mqttClient.connected()) {
    mqttClient.loop();
  } else if (ahora - ultimoIntentoMQTT >= 5000) {
    ultimoIntentoMQTT = ahora;
    if (WiFi.status() == WL_CONNECTED) {
      conectarMQTT();
    }
  }

  if (ahora - ultimoTiempoMPU >= 50) {
    sensors_event_t a, g, temp_mpu;
    mpu.getEvent(&a, &g, &temp_mpu);
    float ax = a.acceleration.x;
    float ay = a.acceleration.y;
    float az = a.acceleration.z;
    ultimaFuerzaG = sqrt(ax * ax + ay * ay + az * az) / 9.81;

    if (ultimaFuerzaG > UMBRAL_CAIDA_G && !caidaDetectada) {
      caidaDetectada = true;
      tiempoInicioCaida = ahora;
      Serial.println("ALERTA: Caida detectada!");
      construirYPublicarJSON(ultimaFuerzaG, true);
    }

    if (caidaDetectada && (ahora - tiempoInicioCaida >= 5000)) {
      caidaDetectada = false;
      if (estadoActual == ESTADO_ESPERA) {
        ponerColor(false, false, false);
      } else if (estadoActual == ESTADO_RESULTADO) {
        evaluarAlarmaYLED();
      }
    }
    ultimoTiempoMPU = ahora;
  }

  particleSensor.check();
  while (particleSensor.available()) {
    long irValue  = particleSensor.getFIFOIR();
    long redValue = particleSensor.getFIFORed();
    particleSensor.nextSample();

    dedoPresente = (irValue >= 50000);
    if (estadoActual == ESTADO_ESPERA && dedoPresente) {
      iniciarNuevaMedicion(ahora);
    }

    if (estadoActual == ESTADO_MIDIENDO) {
      if (!dedoPresente) {
        if (tiempoPerdioDedo == 0) {
          tiempoPerdioDedo = ahora;
        } else if (ahora - tiempoPerdioDedo >= TOLERANCIA_SIN_DEDO) {
          estadoActual = ESTADO_ESPERA;
          if (!caidaDetectada) ponerColor(false, false, false);
          Serial.println("Medicion cancelada (dedo retirado).");
          break;
        }
      } else {
        tiempoPerdioDedo = 0;
        redBuffer[bufferIndex] = redValue;
        irBuffer[bufferIndex]  = irValue;
        bufferIndex++;

        if (bufferIndex == 100) {
          int32_t tempHR, tempSPO2;
          int8_t  validHR, validSPO2;
          maxim_heart_rate_and_oxygen_saturation(irBuffer, 100, redBuffer, &tempHR, &validHR, &tempSPO2, &validSPO2);

          if (validHR == 1 && tempHR >= 40 && tempHR <= 170 && contadorBPM < MAX_MUESTRAS) {
            historialBPM[contadorBPM] = tempHR;
            contadorBPM++;
          }
          if (validSPO2 == 1 && tempSPO2 >= 70 && tempSPO2 <= 100 && contadorSpO2 < MAX_MUESTRAS) {
            historialSpO2[contadorSpO2] = tempSPO2;
            contadorSpO2++;
          }
          for (byte i = 25; i < 100; i++) {
            redBuffer[i - 25] = redBuffer[i];
            irBuffer[i - 25]  = irBuffer[i];
          }
          bufferIndex = 75;
        }
      }
    }
  }

  if (estadoActual == ESTADO_MIDIENDO) {
    if (!caidaDetectada && (ahora - ultimoParpadeo >= 500)) {
      ledParpadeoEncendido = !ledParpadeoEncendido;
      ponerColor(false, ledParpadeoEncendido, ledParpadeoEncendido);
      ultimoParpadeo = ahora;
    }
    if (ahora - ultimoTiempoTemp >= 2000) {
      float lecturaTemp = tempSensor.getTempCByIndex(0);
      if (lecturaTemp > -100.0) {
        sumaTemp += lecturaTemp;
        contadorTemp++;
      }
      tempSensor.requestTemperatures();
      ultimoTiempoTemp = ahora;
    }
    if (ahora - tiempoInicioMedicion >= DURACION_MEDICION) {
      bpmFinal  = calcularMediana(historialBPM, contadorBPM);
      spo2Final = calcularMediana(historialSpO2, contadorSpO2);
      tempFinal = (contadorTemp > 0) ? (sumaTemp / contadorTemp) : 0.0;
      estadoActual = ESTADO_RESULTADO;
      tiempoInicioResultado = ahora;
      construirYPublicarJSON(ultimaFuerzaG, false);
    }
  } else if (estadoActual == ESTADO_RESULTADO) {
    if ((ahora - tiempoInicioResultado >= DURACION_RESULTADO) && !dedoPresente) {
      estadoActual = ESTADO_ESPERA;
      if (!caidaDetectada) ponerColor(false, false, false);
      Serial.println("Listo. Sistema en espera.");
    }
  }
}
