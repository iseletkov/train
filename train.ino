

#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoNATS.h>
#include <ESP32Ping.h>

#include "secrets.h"

#define NATS_SERVER "192.168.1.102"
#define NATS_PORT 50900
#define NATS_SUBJECT_STATUS "train/status"
#define NATS_SUBJECT_CONTROL "train/control"

// Пины подключения двигателя через драйвер (например, L298N или мостовой драйвер)
#define PIN_MOTOR_1 0  // Вход 1 драйвера
#define PIN_MOTOR_2 1  // Вход 2 драйвера

// Пин встроенного светодиода на ESP32-C3 Super Mini
#define PIN_LED 8

// Настройки двигателя
#define MIN_SPEED 0    // Минимальная скорость (ШИМ)
#define MAX_SPEED 255  // Максимальная скорость (ШИМ)
#define SPEED_STEP 5   // Шаг изменения скорости
#define CYCLE_DELAY 50 // Задержка между изменениями скорости (мс)
#define DEAD_ZONE_OFFSET 150  // Экспериментально подобранное значение, при котором двигатель в холостую начинает вращаться.

#define PWM_FREQ 25000 // Частота 25 кГц для устранения писка
#define PWM_RESOLUTION 8 // Разрешение 8 бит (значения 0-255)


char ssid[] = WIFI_SSID;
char password[] = WIFI_PASSWORD;

WiFiClient client;
NATS nats(&client, NATS_SERVER, NATS_PORT);

unsigned long lastReconnectAttempt = 0;
const unsigned long RECONNECT_INTERVAL = 5000;
unsigned long lastPublishTime = 0;
const unsigned long PUBLISH_INTERVAL = 1000; // Отправка данных каждую секунду

// Переменные управления двигателем
int currentSpeed = 0;
int direction = 1; // 1 - вперед, -1 - назад



/********************************************************************************************************
 * Настройка режимов работы пинов.                                                                      *
 *******************************************************************************************************/
void setupPins()
{
  // Настройка пинов
  pinMode(PIN_MOTOR_1, OUTPUT);
  pinMode(PIN_MOTOR_2, OUTPUT);
  pinMode(PIN_LED, OUTPUT);

  // Привязка канала ШИМ к GPIO пину
  ledcAttach(PIN_MOTOR_1, PWM_FREQ, PWM_RESOLUTION);
  ledcAttach(PIN_MOTOR_2, PWM_FREQ, PWM_RESOLUTION);

  // Начальное состояние
  digitalWrite(PIN_LED, LOW);
  digitalWrite(PIN_MOTOR_1, LOW);
  digitalWrite(PIN_MOTOR_2, LOW);

  return;
}

/********************************************************************************************************
 * Подключение к WiFi.                                                                                  *
 *******************************************************************************************************/
void setupWiFi() {
  Serial.println("Connecting to WiFi...");
  WiFi.begin(ssid, password);
  
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    Serial.print(".");
    attempts++;
  }
  
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi connected");
    Serial.print("IP address: ");
    Serial.println(WiFi.localIP());
    
    // Проверка доступности сервера
    Serial.println("Pinging 192.168.1.102");
    IPAddress ip(192, 168, 1, 102);
    bool ret = Ping.ping(ip);
    Serial.print("Ping result: ");
    Serial.println(ret);
  } else {
    Serial.println("\nWiFi connection failed!");
  }
}

/********************************************************************************************************
 * Обработчик команд, получаемых через сервер NATS.                                                     *
 *******************************************************************************************************/
void nats_control_handler(NATS::msg msg) {
  
  Serial.print("Control message received: ");
  Serial.println(msg.data);
  
  // Обработка команд управления
  String command = String(msg.data);
  command.trim();
  
  int targetSpeed = 0;

  if (command == "stop") {
    targetSpeed = 0;
  } else if (command == "forward") {
    if (direction!=1)
    {
      direction = 1;
      targetSpeed = 0; // Сброс скорости для плавного перехода
    } 
  } else if (command == "backward") {
    if (direction!=-1)
    {
      direction = -1;
      targetSpeed = 0; // Сброс скорости для плавного перехода
    } 
  } else if (command.startsWith("speed:")) {
    int newSpeed = command.substring(6).toInt();
    targetSpeed = constrain(newSpeed, MIN_SPEED, MAX_SPEED);
  }

  motorControl(targetSpeed, direction);
  return;
}

void nats_on_connect() {
  Serial.println("NATS connected!");
  nats.subscribe(NATS_SUBJECT_CONTROL, nats_control_handler);
}

void nats_on_disconnect() {
  Serial.println("NATS disconnected!");
}
/********************************************************************************************************
 * Подключение к серверу NATS и оформление подписок.                                                    *
 *******************************************************************************************************/
bool connectToNATS() {
  Serial.println("Connecting to NATS...");
  nats.on_connect = nats_on_connect;
  nats.on_disconnect = nats_on_disconnect;
  bool ret = nats.connect();
  
  if (ret) {
    Serial.println("NATS connected successfully");
    // Подписываемся на тему управления
    nats.subscribe("train/control", nats_control_handler);
  } else {
    Serial.println("NATS connection failed!");
  }
  return ret;
}

/********************************************************************************************************
 * Логирование текущего состояния.                                                                      *
 *******************************************************************************************************/
void publishStatus(const char* status) {
  // Создаем JSON сообщение с данными о скорости
  char message[100];
  snprintf(message, sizeof(message), 
           "{\"speed\": %d, \"direction\": %d, \"status\": \"%s\"}",
           currentSpeed, 
           direction, 
           status
  );
  
  Serial.println(message);
  
  if (!nats.connected || WiFi.status() != WL_CONNECTED) {
    Serial.println("NATS not conneted!");
    return;
  }

  nats.publish(NATS_SUBJECT_STATUS, message);
}

/********************************************************************************************************
 * Изменение состояния двигателя.                                                                       *
 *******************************************************************************************************/
void motorControl(int speed, int dir) {

  // Применяем смещение к целевой скорости
  int compensatedSpeed = speed;
  
  if (speed > 0) {
      compensatedSpeed = speed + DEAD_ZONE_OFFSET;
      // Гарантируем, что не выйдем за максимальное значение
      compensatedSpeed = constrain(compensatedSpeed, 0, MAX_SPEED);
  }
  // Если speed == 0, compensatedSpeed тоже 0

  currentSpeed = speed; // Запоминаем исходную целевую скорость для логирования
  int pwmOutput = compensatedSpeed; // Это значение пойдёт на ШИМ

  // Управление светодиодом в зависимости от состояния двигателя
  if (currentSpeed > 0) {
    digitalWrite(PIN_LED, HIGH);
  } else {
    digitalWrite(PIN_LED, LOW);
  }
  
  // Управление направлением и скоростью двигателя
  if (dir > 0) {
    // Движение вперед
    //analogWrite(PIN_MOTOR_1, pwmOutput);
    ledcWrite(PIN_MOTOR_1, pwmOutput);
    digitalWrite(PIN_MOTOR_2, LOW);
  } else if (dir < 0) {
    // Движение назад
    digitalWrite(PIN_MOTOR_1, LOW);
    //analogWrite(PIN_MOTOR_2, pwmOutput);
    ledcWrite(PIN_MOTOR_2, pwmOutput);
  } else {
    // Стоп
    digitalWrite(PIN_MOTOR_1, LOW);
    digitalWrite(PIN_MOTOR_2, LOW);
  }
  return;
}

/********************************************************************************************************
 * Демонстрационная функция плавного изменения скорости.                                                *
 *******************************************************************************************************/
/*void updateMotorSpeed(int targetSpeed) {
  static unsigned long lastUpdate = 0;
  unsigned long now = millis();
  
  if (now - lastUpdate < CYCLE_DELAY) {
    return;
  }
  lastUpdate = now;
  
  // Автоматический цикл изменения скорости (если нет внешнего управления)
  if (motorRunning) {
    if (accelerating) {
      targetSpeed += SPEED_STEP;
      if (targetSpeed >= MAX_SPEED) {
        targetSpeed = MAX_SPEED;
        accelerating = false;
      }
    } else {
      targetSpeed -= SPEED_STEP;
      if (targetSpeed <= MIN_SPEED) {
        targetSpeed = MIN_SPEED;
        accelerating = true;
        direction = -direction; // Смена направления
      }
    }
  }
  
  // Плавное изменение текущей скорости к целевой
  if (currentSpeed < targetSpeed) {
    currentSpeed = min(currentSpeed + SPEED_STEP, targetSpeed);
  } else if (currentSpeed > targetSpeed) {
    currentSpeed = max(currentSpeed - SPEED_STEP, targetSpeed);
  }
  
  // Применяем управление двигателем
  motorControl(currentSpeed, direction);
}*/

/********************************************************************************************************
 * Начальная настройка работы контроллера.                                                              *
 *******************************************************************************************************/
void setup() {
  Serial.begin(115200);
  delay(1000);
  
  Serial.println("ESP32-C3 Train Controller");
  Serial.println("==========================");
  
  setupPins();
  
  // Подключение к WiFi
  setupWiFi();
  
  // Подключение к NATS
  if (WiFi.status() == WL_CONNECTED) {
    connectToNATS();
  }
  
  publishStatus("system_started");
  
  Serial.println("System initialized. Starting motor cycle...");
}

/********************************************************************************************************
 * Основной цикл программы.                                                                             *
 *******************************************************************************************************/
void loop() {
  // Обработка сетевых событий
  if (WiFi.status() == WL_CONNECTED) {
    nats.process();
    
    // Переподключение к NATS при необходимости
    if (!nats.connected && millis() - lastReconnectAttempt > RECONNECT_INTERVAL) {
      lastReconnectAttempt = millis();
      connectToNATS();
    }
    
    // Отправка данных о скорости с интервалом
    if (millis() - lastPublishTime > PUBLISH_INTERVAL) {
      lastPublishTime = millis();
      publishStatus("");
    }
  } else {
    // Попытка переподключения к WiFi
    static unsigned long lastWiFiReconnect = 0;
    if (millis() - lastWiFiReconnect > 10000) {
      lastWiFiReconnect = millis();
      Serial.println("Reconnecting to WiFi...");
      setupWiFi();
    }
  }
  
  // Обновление скорости двигателя
  //updateMotorSpeed();
  
  // Небольшая задержка для стабильности
  delay(10);
}