#include <WiFi.h>
#include <PubSubClient.h>
#include <SPI.h>
#include <MFRC522.h>
#include <LiquidCrystal_I2C.h>
#include <ESP32Servo.h>
#include <Wire.h>

// --- PIN MAPPING ESP32 ---
#define SDA_LCD 18
#define SCL_LCD 17
#define SS_PIN 26   
#define MOSI_PIN 32
#define SCK_PIN 27  
#define MISO_PIN 33
#define RST_PIN 25
#define SERVO_PIN 13
#define TRIG_1 22
#define ECHO_1 21
#define TRIG_2 16
#define ECHO_2 14
#define LED_RED 4
#define LED_GREEN 2

// --- OBJEK & VARIABEL GLOBAL ---
MFRC522 rfid(SS_PIN, RST_PIN);
LiquidCrystal_I2C lcd(0x27, 16, 2);
Servo gateServo;

// WiFi & MQTT Setup
const char* ssid = "Wokwi-GUEST";
const char* password = "";
const char* mqtt_server = "broker.hivemq.com";

// Definisi Topik (Harus sama persis dengan yang di JavaScript)
const char* topic_slot1 = "uas/tubagus/slot1";
const char* topic_slot2 = "uas/tubagus/slot2";
const char* topic_gate = "uas/tubagus/gate";

WiFiClient espClient;
PubSubClient mqttClient(espClient);

int slotTersedia = 2; 

// Prototipe Fungsi
void TaskGateControl(void *pvParameters);
void TaskParkingSlots(void *pvParameters);
void reconnectMQTT();

void setup() {
  Serial.begin(115200);

  pinMode(TRIG_1, OUTPUT);
  pinMode(ECHO_1, INPUT);
  pinMode(TRIG_2, OUTPUT);
  pinMode(ECHO_2, INPUT);
  pinMode(LED_RED, OUTPUT);
  pinMode(LED_GREEN, OUTPUT);

  Wire.begin(SDA_LCD, SCL_LCD);
  lcd.init();
  lcd.backlight();
  lcd.setCursor(0, 0);
  lcd.print("Sistem Parkir");

  SPI.begin(SCK_PIN, MISO_PIN, MOSI_PIN, SS_PIN);
  rfid.PCD_Init();

  // Koneksi WiFi
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nWiFi Connected!");

  // Setup Server MQTT (Port standar device = 1883)
  mqttClient.setServer(mqtt_server, 1883);

  lcd.clear();

  // Jalankan Task FreeRTOS
  xTaskCreatePinnedToCore(TaskGateControl, "GateTask", 4096, NULL, 2, NULL, 0);
  xTaskCreatePinnedToCore(TaskParkingSlots, "SlotTask", 4096, NULL, 1, NULL, 1);
}

void loop() {
  // Jaga koneksi MQTT tetap hidup di loop utama
  if (!mqttClient.connected()) {
    reconnectMQTT();
  }
  mqttClient.loop();
  vTaskDelay(pdMS_TO_TICKS(50)); 
}

// Fungsi Reconnect MQTT Anti-Gagal
void reconnectMQTT() {
  while (!mqttClient.connected()) {
    Serial.print("Mencoba konek ke MQTT...");
    // Bikin Client ID acak biar gak bentrok di server publik
    String clientId = "ESP32Client-";
    clientId += String(random(0xffff), HEX);
    
    if (mqttClient.connect(clientId.c_str())) {
      Serial.println("Berhasil Terhubung!");
      mqttClient.publish(topic_gate, "Sistem ESP32 Online & Siap!");
    } else {
      Serial.print("Gagal, rc=");
      Serial.print(mqttClient.state());
      Serial.println(" coba lagi 5 detik...");
      vTaskDelay(pdMS_TO_TICKS(5000));
    }
  }
}

// ---- TASK 1: KONTROL GERBANG & RFID ----
void TaskGateControl(void *pvParameters) {
  for (;;) {
    lcd.setCursor(0, 0);
    lcd.print("Sisa Slot: ");
    lcd.print(slotTersedia);
    lcd.print(" "); 

    lcd.setCursor(0, 1);
    if (slotTersedia > 0) {
      lcd.print("Silakan Tap Kartu");
    } else {
      lcd.print("Parkir Penuh!    ");
    }

    if (slotTersedia > 0 && rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial()) {
      Serial.println("Akses Diterima! Buka Gerbang...");
      lcd.setCursor(0, 1);
      lcd.print("Akses Diterima!  ");
      
      // Ambil UID Kartu untuk dikirim ke Web
      String uidStr = "";
      for (byte i = 0; i < rfid.uid.size; i++) {
        uidStr += String(rfid.uid.uidByte[i] < 0x10 ? " 0" : " ");
        uidStr += String(rfid.uid.uidByte[i], HEX);
      }
      uidStr.toUpperCase();
      
      // Kirim Log ke MQTT Dashboard
      String logPesan = "Kendaraan Masuk. UID:" + uidStr;
      mqttClient.publish(topic_gate, logPesan.c_str());
      
      // Buka Gerbang
      gateServo.attach(SERVO_PIN); 
      gateServo.write(90);             
      vTaskDelay(pdMS_TO_TICKS(3000)); 
      gateServo.write(0);              
      vTaskDelay(pdMS_TO_TICKS(500));  
      gateServo.detach();              
      
      rfid.PICC_HaltA(); 
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

// ---- TASK 2: MONITORING SENSOR SLOT ----
void TaskParkingSlots(void *pvParameters) {
  // Variabel penyimpan memori status terakhir (supaya gak spam MQTT)
  bool statusSlot1Terakhir = false; 
  bool statusSlot2Terakhir = false;

  for (;;) {
    auto bacaJarak = [](int trig, int echo) -> float {
      digitalWrite(trig, LOW);
      delayMicroseconds(2);
      digitalWrite(trig, HIGH);
      delayMicroseconds(10);
      digitalWrite(trig, LOW);
      float duration = pulseIn(echo, HIGH, 30000); 
      return (duration * 0.0343) / 2;
    };

    float jarak1 = bacaJarak(TRIG_1, ECHO_1);
    float jarak2 = bacaJarak(TRIG_2, ECHO_2);

    bool slot1Terisi = (jarak1 > 0 && jarak1 < 10);
    bool slot2Terisi = (jarak2 > 0 && jarak2 < 10);

    // --- LOGIKA PUBLISH MQTT JIKA ADA PERUBAHAN ---
    if (slot1Terisi != statusSlot1Terakhir) {
      if (slot1Terisi) {
        mqttClient.publish(topic_slot1, "TERISI");
      } else {
        mqttClient.publish(topic_slot1, "KOSONG");
      }
      statusSlot1Terakhir = slot1Terisi;
    }

    if (slot2Terisi != statusSlot2Terakhir) {
      if (slot2Terisi) {
        mqttClient.publish(topic_slot2, "TERISI");
      } else {
        mqttClient.publish(topic_slot2, "KOSONG");
      }
      statusSlot2Terakhir = slot2Terisi;
    }

    // Hitung sisa slot
    int slotKosong = 2;
    if (slot1Terisi) slotKosong--;
    if (slot2Terisi) slotKosong--;
    slotTersedia = slotKosong;

    // Indikator LED Global
    if (slotTersedia == 0) {
      digitalWrite(LED_RED, HIGH);
      digitalWrite(LED_GREEN, LOW);
    } else {
      digitalWrite(LED_RED, LOW);
      digitalWrite(LED_GREEN, HIGH);
    }

    vTaskDelay(pdMS_TO_TICKS(500)); 
  }
}