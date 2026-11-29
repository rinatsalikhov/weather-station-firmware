#include <Arduino.h>
#include <GyverSegment.h>
#include <Adafruit_BMP280.h>
#include <Adafruit_AHTX0.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <WebServer.h>

#include "secrets.h"

Adafruit_BMP280 bmp;
Adafruit_AHTX0 aht;

#define SECONDS_BETWEEN_REDRAW 1

#define HOSTNAME "esp32-meteo"
#define HTTP_PORT 80

#define DIO_PIN 4
// blue, LED says "DIN"
#define CLK_PIN 2

#define LAT_PIN 3

Disp7219<2> disp(DIO_PIN, CLK_PIN, LAT_PIN);  // 1 чип - 8 цифр

WebServer server(HTTP_PORT);

const char *ssid = WIFI_SSID;
const char *password = WIFI_PASSWORD;
uint32_t last_ota_time = 0;

bool sensorNotFound = false;
static unsigned long last_redraw_millis = 0;

// последние измерения (для HTTP)
float curTemperature  = 0.0f;   // °C
float curHumidity     = 0.0f;   // %
float curPressure     = 0.0f;   // мм рт. ст.
bool  tempHumValid    = false;  // AHT20 прочитан успешно
bool  pressureValid   = false;  // BMP280 прочитан успешно

// ---------------------------------------------------------------------------
//  Веб-страница
// ---------------------------------------------------------------------------
const char PAGE_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Cache-Control" content="no-cache, no-store, must-revalidate">
<title>Метеостанция</title>
<style>
  * { box-sizing: border-box; }
  body { margin:0; padding:24px 16px; font-family:Arial,Helvetica,sans-serif; background:#eef1f6; color:#2c3e50; }
  .wrap { max-width:520px; margin:0 auto; }
  h1 { text-align:center; font-size:1.6rem; font-weight:400; margin:8px 0 28px; }
  .card { background:#fff; border-radius:18px; padding:18px 20px; margin-bottom:14px;
          box-shadow:0 6px 18px rgba(0,0,0,.07); display:flex; justify-content:space-between; align-items:center; }
  .left { display:flex; align-items:center; gap:12px; }
  .ico { font-size:1.8rem; }
  .lbl { color:#7f8c8d; font-size:1rem; }
  .val { font-size:1.8rem; font-weight:700; white-space:nowrap; }
  .right { display:flex; align-items:baseline; gap:8px; }
  .delta { font-size:1rem; font-weight:700; white-space:nowrap; font-variant-numeric:tabular-nums; }
  .delta.up { color:#27ae60; }
  .delta.down { color:#e74c3c; }
  .delta.flat { color:#bdc3c7; }
  .meta { text-align:center; color:#95a5a6; font-size:.85rem; line-height:1.9; margin-top:8px; }
  .wifi { display:flex; align-items:center; justify-content:center; gap:6px; margin-top:2px; color:#95a5a6; font-size:.85rem; }
  .bars { display:inline-flex; align-items:flex-end; gap:2px; height:13px; }
  .bars i { display:block; width:3px; border-radius:1px 1px 0 0; background:#d5dbe1; transition:background .2s; }
  .bars i:nth-child(1) { height:3px; }
  .bars i:nth-child(2) { height:7px; }
  .bars i:nth-child(3) { height:10px; }
  .bars i:nth-child(4) { height:13px; }
  .bars i.on { background:#27ae60; }
  .bars.lvl2 i.on { background:#f39c12; }
  .bars.lvl1 i.on { background:#e67e22; }
  .bars.lvl0 i { background:#f0b7b3; }
</style>
</head>
<body>
<div class="wrap">
  <h1>🌤️ Метеостанция</h1>

  <div class="card">
    <div class="left"><span class="ico">🌡️</span><span class="lbl">Температура</span></div>
    <div class="val" id="temp">—</div>
  </div>

  <div class="card">
    <div class="left"><span class="ico">💧</span><span class="lbl">Влажность</span></div>
    <div class="val" id="hum">—</div>
  </div>

  <div class="card">
    <div class="left"><span class="ico">🎈</span><span class="lbl">Давление</span></div>
    <div class="right"><span class="val" id="pres">—</span><span class="delta" id="dpres"></span></div>
  </div>

  <div class="meta" id="meta">загрузка…</div>
  <div class="wifi">
    <span class="bars" id="bars" title="Уровень сигнала WiFi"><i></i><i></i><i></i><i></i></span>
    <span id="rssi">— dBm</span>
  </div>
</div>
<script>
  var NORMAL_MMHG = 760;              // нормальное атмосферное давление, мм рт. ст.
  function set(id, v) { document.getElementById(id).textContent = v; }
  function renderPressureDelta(p) {
    var el = document.getElementById('dpres');
    if (p === null || p === undefined) { el.textContent = ''; el.className = 'delta'; return; }
    var dv = Math.round((p - NORMAL_MMHG) * 10) / 10;
    el.textContent = (dv > 0 ? '+' : '') + dv.toFixed(1);
    el.className = 'delta ' + (dv > 0 ? 'up' : (dv < 0 ? 'down' : 'flat'));
  }
  function signalLevel(rssi) {
    if (!(rssi < 0)) return 0;          // 0 или нет данных
    if (rssi >= -55) return 4;
    if (rssi >= -65) return 3;
    if (rssi >= -75) return 2;
    if (rssi >= -85) return 1;
    return 0;
  }
  function renderSignal(rssi) {
    var lvl = signalLevel(rssi);
    var bars = document.getElementById('bars');
    bars.className = 'bars lvl' + lvl;
    for (var i = 0; i < bars.children.length; i++) {
      bars.children[i].className = (i < lvl) ? 'on' : '';
    }
    set('rssi', (rssi < 0) ? rssi + ' dBm' : '— dBm');
  }
  function render(d) {
    set('temp', d.temperature_c === null ? 'n/a' : d.temperature_c.toFixed(1) + ' °C');
    set('hum',  d.humidity_pct  === null ? 'n/a' : d.humidity_pct.toFixed(1) + ' %');
    set('pres', d.pressure_mmhg === null ? 'n/a' : d.pressure_mmhg.toFixed(1) + ' мм');
    renderPressureDelta(d.pressure_mmhg);
    set('meta', 'обновлено ' + new Date().toLocaleTimeString() +
                ' · аптайм ' + Math.floor(d.uptime_s / 60) + ' мин ' + (d.uptime_s % 60) + ' сек' +
                ' · IP ' + d.ip);
    renderSignal(d.rssi_dbm);
  }
  function poll() {
    fetch('/data', {cache: 'no-store'})
      .then(r => r.json())
      .then(render)
      .catch(() => { set('meta', 'нет связи с устройством'); renderSignal(NaN); });
  }
  poll();
  setInterval(poll, 5000);
</script>
</body>
</html>
)rawliteral";

// ---------------------------------------------------------------------------
//  HTTP: JSON и Prometheus
// ---------------------------------------------------------------------------

String buildJson() {
  String j;
  j.reserve(320);

  j += "{\"device\":\"";
  j += HOSTNAME;
  j += "\",\"ip\":\"";
  j += WiFi.localIP().toString();
  j += "\",\"uptime_s\":";
  j += (uint32_t)(millis() / 1000);
  j += ",\"rssi_dbm\":";
  j += (int)WiFi.RSSI();

  j += ",\"temperature_c\":";
  j += tempHumValid ? String(curTemperature, 2) : String("null");
  j += ",\"humidity_pct\":";
  j += tempHumValid ? String(curHumidity, 1) : String("null");
  j += ",\"pressure_mmhg\":";
  j += pressureValid ? String(curPressure, 2) : String("null");

  j += "}";

  return j;
}

String buildMetrics() {
  String m;
  m.reserve(640);

  m += "# HELP meteo_temperature_celsius Температура воздуха, градусы Цельсия\n";
  m += "# TYPE meteo_temperature_celsius gauge\n";
  m += "meteo_temperature_celsius ";
  m += tempHumValid ? String(curTemperature, 2) : String("NaN");
  m += "\n";

  m += "# HELP meteo_humidity_percent Относительная влажность, %\n";
  m += "# TYPE meteo_humidity_percent gauge\n";
  m += "meteo_humidity_percent ";
  m += tempHumValid ? String(curHumidity, 1) : String("NaN");
  m += "\n";

  m += "# HELP meteo_pressure_mmhg Атмосферное давление, мм рт. ст.\n";
  m += "# TYPE meteo_pressure_mmhg gauge\n";
  m += "meteo_pressure_mmhg ";
  m += pressureValid ? String(curPressure, 2) : String("NaN");
  m += "\n";

  m += "# HELP meteo_uptime_seconds Время работы с момента запуска, с\n";
  m += "# TYPE meteo_uptime_seconds counter\n";
  m += "meteo_uptime_seconds ";
  m += (uint32_t)(millis() / 1000);
  m += "\n";

  m += "# HELP meteo_wifi_rssi_dbm Уровень сигнала WiFi, dBm\n";
  m += "# TYPE meteo_wifi_rssi_dbm gauge\n";
  m += "meteo_wifi_rssi_dbm ";
  m += (int)WiFi.RSSI();
  m += "\n";

  return m;
}

void handleRoot() {
  server.send_P(200, PSTR("text/html; charset=utf-8"), PAGE_HTML);
}

void handleData() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", buildJson());
}

void handleMetrics() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "text/plain; version=0.0.4; charset=utf-8", buildMetrics());
}

void handleNotFound() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(404, "application/json", "{\"error\":\"not found\"}");
}

// ---------------------------------------------------------------------------

void setup() {
  Serial.begin(115200);

  Serial.println("Starting...");

/* 
  Wire.begin(21, 22);          // Инициализация I2C шины с указанием номеров пинов:
                               // 21 - SDA (линия данных), 22 - SCL (линия тактовых импульсов)
*/

  if (!bmp.begin()) {           // Инициализация BMP280
    Serial.println("BMP280 sensor not found!");
    sensorNotFound = true;
  }
 
  if (!aht.begin()) {           // Инициализация AHT20
    Serial.println("AHT20 sensor not found!");
    sensorNotFound = true;
  }
 
  Serial.println("Sensors initialized.");

  WiFi.setHostname(HOSTNAME);
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  while (WiFi.waitForConnectResult() != WL_CONNECTED)
  {
    Serial.println("Connection Failed! Rebooting...");
    delay(5000);
    ESP.restart();
  }
  
  // --------------------------------- WiFi OTA update part start -----------------------------------
  ArduinoOTA
    .onStart([]() {
      String type;
      if (ArduinoOTA.getCommand() == U_FLASH) {
        type = "sketch";
      } else {  // U_SPIFFS
        type = "filesystem";
      }

      // NOTE: if updating SPIFFS this would be the place to unmount SPIFFS using SPIFFS.end()
      Serial.println("Start updating " + type);
    })
    .onEnd([]() {
      Serial.println("\nEnd");
    })
    .onProgress([](unsigned int progress, unsigned int total) {
      if (millis() - last_ota_time > 500) {
        Serial.printf("Progress: %u%%\n", (progress / (total / 100)));
        last_ota_time = millis();
      }
    })
    .onError([](ota_error_t error) {
      Serial.printf("Error[%u]: ", error);
      if (error == OTA_AUTH_ERROR) {
        Serial.println("Auth Failed");
      } else if (error == OTA_BEGIN_ERROR) {
        Serial.println("Begin Failed");
      } else if (error == OTA_CONNECT_ERROR) {
        Serial.println("Connect Failed");
      } else if (error == OTA_RECEIVE_ERROR) {
        Serial.println("Receive Failed");
      } else if (error == OTA_END_ERROR) {
        Serial.println("End Failed");
      }
    });

  // Port defaults to 3232
  ArduinoOTA.setPort(3232);
  // Hostname defaults to esp3232-[MAC]
  ArduinoOTA.setHostname(HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.begin();

  Serial.println("Ready");
  Serial.print("IP address: ");
  Serial.println(WiFi.localIP());
  // --------------------------------- WiFi OTA update part end -----------------------------------

  // --------------------------------- mDNS + HTTP part start -----------------------------------
  if (MDNS.begin(HOSTNAME)) {
    MDNS.addService("http", "tcp", HTTP_PORT);
    Serial.print("mDNS: http://");
    Serial.print(HOSTNAME);
    Serial.println(".local");
  }

  server.on("/", HTTP_GET, handleRoot);
  server.on("/data", HTTP_GET, handleData);
  server.on("/api/meteo", HTTP_GET, handleData);
  server.on("/metrics", HTTP_GET, handleMetrics);
  server.onNotFound(handleNotFound);
  server.begin();

  Serial.print("HTTP server: http://");
  Serial.println(WiFi.localIP());
  // --------------------------------- mDNS + HTTP part end -----------------------------------
}

float getFixedTemperature(float temp) {
  float coeff[9] = {
    -0.85, // -49..-40 
    -0.85, // -39..-30
    -0.85, // -29..-20
    -0.85, // -19..-10
    -0.85, // 0..0
    -0.85, // +10..+19
    -0.85, // +20..+29 <- actually tested
    -0.85, // +30..+39
    -0.85 // +40..+49
  };
  float amendment = 0;

  int tempDecimated = temp / 10;
  if (tempDecimated >= -4 && tempDecimated <= 4 ) {
    int zeroDegreesOffset = (sizeof(coeff) / sizeof(coeff[0])) / 2;
    amendment = coeff[tempDecimated + zeroDegreesOffset];
  }

  float result = temp + amendment ;
  
  return result;
}

void loop() {
    ArduinoOTA.handle();
    server.handleClient();

    unsigned long curMillis = millis();

    if (curMillis > last_redraw_millis + 1000 * SECONDS_BETWEEN_REDRAW)
    {
      last_redraw_millis = millis();

      String temperature = "err";
      String humidity = "err";
      String pressure = "err";
      float fTemp = 0;
      tempHumValid = false;
      pressureValid = false;

      if (!sensorNotFound) {
          sensors_event_t tempEvent, humidEvent;
          if (aht.getEvent(&humidEvent, &tempEvent)) {
              curTemperature = getFixedTemperature(tempEvent.temperature);
              curHumidity = humidEvent.relative_humidity;
              tempHumValid = true;
          }

          float rawPressure = bmp.readPressure() / 133.3F;
          if (isfinite(rawPressure)) {
              curPressure = rawPressure;
              pressureValid = true;
          }
      }

      if (tempHumValid) {
          fTemp = curTemperature;
          temperature = fTemp > 0 ? String(fTemp, 2) : String(fTemp, 1);
          humidity = String(curHumidity, 1); if (humidity.length() < 5) { humidity = " " + humidity;} 
      }

      if (pressureValid) {
          pressure = String(curPressure, 2);
      }

      // Выводим результаты в сериал-порт
      Serial.print(temperature);
      Serial.print(" °C");
      Serial.print(" | " + humidity);
      Serial.print("%");
      Serial.print(" | " + pressure);
      Serial.println(" mm");
  
      SegAnimation<16> anim(&disp, 0);
    
      anim.setEffect(SegEffect::TwistFill);
      anim.start();

      anim.setCursor(temperature == "err" ? 1 : 5-min((int)(temperature.length()), 5));
      anim.print(temperature);

      anim.setCursor(humidity.length() == 5 ? 4 : 5);
      anim.print(humidity);
      
      anim.setCursor(pressure == "err" ? 13 : 12);
      anim.print(pressure);
      anim.waitEnd();

/*
      disp.setCursor(5-min((int)(temperature.length()), 5));
      disp.print(temperature);

      disp.setCursor(humidity.length() == 5 ? 4 : 5);
      disp.print(humidity);
      
      disp.setCursor(12);
      disp.print(pressure);

      disp.update();
*/
    }

    disp.tick();
}