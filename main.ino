#include <EEPROM.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>


#define MQ2_PIN 3       // mq-2 A0 pin
#define DALLAS_PIN 4    // Dallas DS18B20 data (one wire) pin
#define R_PIN 7         // rgb red
#define G_PIN 6         // rgb green
#define B_PIN 5         // rgb blue
#define BTN_PIN 9       // onboard BOOT button (input pull-up)
#define BUZZER_PIN 10   // passive buzzer


const bool common_anode = true;       // is rgb command anode or common cathode?


const int default_target = 400;        // default mV at MQ2 pin (in clean air), threshold
const int min_target = 100;
const int max_target = 2000;
const int target_tolerance = 200;      // mq-2`1   error tolerance, +- target value


const int beep_hz = 1000;


const unsigned long debounce_time = 150;       // ms
const unsigned long long_press_time = 2000;   // ms


const int sample_tick_interval = 100;   // 100 * 10ms = 1000ms
const int report_tick_interval = 100;   // 100 * 10ms = 1000ms
const int beep_tick_interval = 20;      // 20 * 10ms = 200ms


const byte EEPROM_MAGIC = 0x1F;
const byte EEPROM_VERSION = 1;
const int EEPROM_SIZE = 16;

const int ADDR_MAGIC = 0;
const int ADDR_VERSION = 1;
const int ADDR_ENABLED = 2;
const int ADDR_TARGET = 3;  // integer uses four bytes on esp32


const char* wifi_ssid = "XXXX"; // 2.4 Ghz network
const char* wifi_password = "xxxx";


enum State { OFF, SAFE, ALARM, SILENCED };
State system_state = OFF;


int sample_ticks = 0;
int report_ticks = 0;
int beep_ticks = 0;
bool beep_on = false;


int target = default_target;
int gas_mv = 0;

float temperature = 0.0;
bool temp_ok = false;
bool dallas_found = false;
DeviceAddress dallas_addr;


bool wifi_ip_printed = false;
bool mdns_started = false;
char* hostname = "gasalarm";

volatile bool timer_flag = false;
volatile bool short_press_flag = false;
volatile bool long_press_flag = false;


volatile bool btn_down = false;
volatile unsigned long btn_press_time = 0;
volatile unsigned long last_btn_interrupt_time = 0;


hw_timer_t *timer = NULL;


// forward declarations
void IRAM_ATTR timer_isr();
void IRAM_ATTR btn_isr();


OneWire one_wire(DALLAS_PIN);
DallasTemperature temp_sensor(&one_wire);

WebServer server(80);


void setup() {
  Serial.begin(115200);

  // wait for usb serial <= 3s to connect so startup messages are not lost
  unsigned long start = millis();
  while (!Serial && millis() - start < 3000) {}

  pinMode(BTN_PIN, INPUT_PULLUP);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(R_PIN, OUTPUT);
  pinMode(G_PIN, OUTPUT);
  pinMode(B_PIN, OUTPUT);
  setRGB(0, 0, 0);

  analogReadResolution(12); // [0 - 4095]

  temp_sensor.begin();
  dallas_found = temp_sensor.getAddress(dallas_addr, 0);
  if (dallas_found) {
    temp_sensor.setResolution(dallas_addr, 12);
    temp_sensor.setWaitForConversion(false); // request returns immediately
    temp_sensor.requestTemperatures();
    Serial.println("DS18B20 found.");
  } else {
    Serial.println("DS18B20 not found.");
  }

  timer = timerBegin(1000000);             // 1 MHz -> 1 timer tick = 1 us
  timerAttachInterrupt(timer, &timer_isr);
  timerAlarm(timer, 10000, true, 0);       // 10000 us = 10 ms, auto-reload, forever

  attachInterrupt(digitalPinToInterrupt(BTN_PIN), btn_isr, CHANGE);

  WiFi.mode(WIFI_STA);                   // station mode, connects to existing wifi
  WiFi.begin(wifi_ssid, wifi_password);  // connects in background, no waiting
  WiFi.setTxPower(WIFI_POWER_8_5dBm);    // super mini antenna works better on lower power

  server.on("/", handle_root);
  server.begin();

  bool systemOn = load_settings();

  if (systemOn) {
    Serial.println("Restored: ON.");
    set_state(SAFE);
  } else {
    Serial.println("Restored: OFF.");
    set_state(OFF);
  }
}

void loop() {

  server.handleClient();  // non-blocking, answers phone requests

  if (!mdns_started && WiFi.status() == WL_CONNECTED) {
    if (MDNS.begin(hostname)) {
      Serial.print("mDNS configured for: http://");
      Serial.print(hostname);
      Serial.println(".local");

      mdns_started = true;
    }
  }

  if (short_press_flag) {
    short_press_flag = false;

    switch (system_state) {
      case OFF:
        set_state(SAFE);
        save_system_on(true);
        Serial.println("System ON.");
        break;

      case SAFE:
        set_state(OFF);
        save_system_on(false);
        Serial.println("System OFF.");
        break;

      case ALARM:
        set_state(SILENCED);
        Serial.println("Alarm silenced.");
        break;

      case SILENCED:
        set_state(SAFE);
        Serial.println("Alarm unsilenced.");
        break;
    }
  }

  if (long_press_flag) {
    long_press_flag = false;

    if (system_state != OFF) {
      read_mq2();
      target = constrain(gas_mv, min_target, max_target);
      save_target();

      Serial.print("Calibrated target: ");
      Serial.print(target);
      Serial.println(" mV.");
    }
  }

  if (timer_flag) {
    timer_flag = false;

    ++sample_ticks;
    ++report_ticks;

    if (system_state == ALARM) {
      update_beep();
    }

    if (sample_ticks >= sample_tick_interval) {
      sample_ticks = 0;

      if (!wifi_ip_printed && WiFi.status() == WL_CONNECTED) {
        wifi_ip_printed = true;
        Serial.print("Wi-Fi connected, open http://");
        Serial.println(WiFi.localIP());
      }

      if (system_state != OFF) {
        read_sensors();
        update_state();
      }
    }

    if (report_ticks >= report_tick_interval) {
      report_ticks = 0;

      if (system_state != OFF) {
        print_status_to_serial();
      }
    }
  }
}

void IRAM_ATTR timer_isr() {
  timer_flag = true;
}

void IRAM_ATTR btn_isr() {
  unsigned long now = millis();

  if (now - last_btn_interrupt_time < debounce_time) {
    return;
  }
  last_btn_interrupt_time = now;

  if (digitalRead(BTN_PIN) == LOW) {  // pressed
    btn_down = true;
    btn_press_time = now;
  } else if (btn_down) {              // released
    btn_down = false;
    if (now - btn_press_time >= long_press_time) {
      long_press_flag = true;
    } else {
      short_press_flag = true;
    }
  }
}

void read_mq2() {
  long sum = 0;
  for (int i = 0; i < 10; ++i) {
    sum += analogReadMilliVolts(MQ2_PIN);
  }
  gas_mv = sum / 10;
}

void read_ds18b20() {
  if (!dallas_found) {
    temp_ok = false;
    return;
  }

  float t = temp_sensor.getTempC(dallas_addr);  // result of previous request
  temp_sensor.requestTemperatures();            // start next conversion, no waiting

  if (t == DEVICE_DISCONNECTED_C) {             // -127.0 Celsius
    temp_ok = false;
  } else {
    temp_ok = true;
    temperature = t;
  }
}

void read_sensors() {
  read_mq2();
  read_ds18b20();
}

void update_state() {
  if (system_state == OFF) {
    return;
  }

  bool gas_danger = (gas_mv >= target + target_tolerance);

  if (system_state == SAFE && (gas_danger)) {
    set_state(ALARM);
    Serial.println("Switched to ALARM.");
  } else if ((system_state == ALARM || system_state == SILENCED) && !gas_danger) {
    set_state(SAFE);
    Serial.println("Switched to SAFE.");
  }
}

void set_state(State new_state) {
  system_state = new_state;

  switch (new_state) {
    case OFF:
      stop_beep();
      setRGB(0, 0, 0);
      break;

    case SAFE:
      stop_beep();
      setRGB(0, 255, 0);
      break;

    case ALARM:
      beep_ticks = 0;
      beep_on = true;
      tone(BUZZER_PIN, beep_hz);
      setRGB(255, 0, 0);
      break;

    case SILENCED:
      stop_beep();
      setRGB(255, 165, 0);
      break;
  }
}

void stop_beep() {
  noTone(BUZZER_PIN);
  beep_on = false;
  beep_ticks = 0;
}

void update_beep() {
  ++beep_ticks;
  if (beep_ticks >= beep_tick_interval) {
    beep_ticks = 0;
    beep_on = !beep_on;
    if (beep_on) {
      tone(BUZZER_PIN, beep_hz);
      setRGB(255, 0, 0);
    } else {
      noTone(BUZZER_PIN);
      setRGB(0, 0, 0);
    }
  }
}

void setRGB(int r, int g, int b) {
  if (common_anode) {
    r = 255 - r;
    g = 255 - g;
    b = 255 - b;
  }
  analogWrite(R_PIN, r);
  analogWrite(G_PIN, g);
  analogWrite(B_PIN, b);
}

const char* get_state_name(State state) {
  switch (state) {
    case OFF: return "OFF";
    case SAFE: return "SAFE";
    case ALARM: return "ALARM";
    case SILENCED: return "SILENCED";
  }
  return "?";
}

void print_status_to_serial() {
  Serial.print("Gas: ");
  Serial.print(gas_mv);
  Serial.print(" mV (target ");
  Serial.print(target);
  Serial.print(") | Temp: ");

  if (temp_ok) {
    Serial.print(temperature, 1);
    Serial.print(" C");
  } else {
    Serial.print("ERROR");
  }

  Serial.print(" | System: ");
  Serial.println(get_state_name(system_state));
}

void handle_root() {
  String html = "<html><head>";
  html += "<meta http-equiv='refresh' content='1'>";
  html += "<meta name='viewport' content='width=device-width, initial-scale=1'>";
  html += "</head><body style='font-family:monospace;font-size:20px'>";

  html += "Gas: ";
  html += String(gas_mv);
  html += " mV (target ";
  html += String(target);
  html += ")<br>";

  html += "Temp: ";
  if (temp_ok) {
    html += String(temperature, 1);
    html += " C";
  } else {
    html += "ERROR";
  }

  html += "<br>";
  html += "System: ";
  html += get_state_name(system_state);

  html += "</body></html>";

  server.send(200, "text/html", html);
}

bool load_settings() {
  EEPROM.begin(EEPROM_SIZE);

  int saved_target;
  EEPROM.get(ADDR_TARGET, saved_target);
  byte saved_enabled = EEPROM.read(ADDR_ENABLED);

  bool valid = (EEPROM.read(ADDR_MAGIC) == EEPROM_MAGIC) && (EEPROM.read(ADDR_VERSION) == EEPROM_VERSION) && (saved_target >= min_target) && (saved_target <= max_target) && (saved_enabled <= 1);

  if (!valid) {
    target = default_target;

    EEPROM.write(ADDR_MAGIC, EEPROM_MAGIC);
    EEPROM.write(ADDR_VERSION, EEPROM_VERSION);
    EEPROM.put(ADDR_TARGET, target);
    EEPROM.write(ADDR_ENABLED, 0);
    EEPROM.commit();

    Serial.println("EEPROM empty or corrupted, defaults saved.");
    return false;
  }

  target = saved_target;

  Serial.print("Loaded target: ");
  Serial.print(target);
  Serial.println(" mV");
  Serial.print("Loaded previous state: ");
  Serial.println(saved_enabled ? "ON" : "OFF");

  return (saved_enabled == 1);
}

void save_system_on(bool systemOn) {
  byte value = systemOn ? 1 : 0;

  if (EEPROM.read(ADDR_ENABLED) != value) {  // write-on-change
    EEPROM.write(ADDR_ENABLED, value);
    EEPROM.commit();
    Serial.print("Saved state to EEPROM: ");
    value ? Serial.println("ON"): Serial.println("OFF");
  }
}

void save_target() {
  int saved_target;
  EEPROM.get(ADDR_TARGET, saved_target);

  if (saved_target != target) {  // write-on-change
    EEPROM.put(ADDR_TARGET, target);
    EEPROM.commit();
    Serial.print("Saved target to EEPROM: ");
    Serial.println(target);
  }
}