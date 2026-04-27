/*
 * ESP32-S3 RFFE + I2C Protocol Scanner (Clean & Fixed)
 * - RFFE: Scan/Read RF front-end devices (Android no-service troubleshooting)
 * - I2C: Scan/Read/Write I2C devices (Bus Pirate–style)
 * - Web UI + Serial console for both
 *
 * WIRING (ESP32-S3)
 * ----------------
 * RFFE side (use bidirectional level shifter 3.3V <-> 1.8V):
 *   GPIO10 -> SCLK to target
 *   GPIO11 -> SDATA to target
 *   GND    -> GND
 *
 * I2C side (use level shifter if target is not 3.3V):
 *   GPIO8  -> SDA (default for ESP32-S3 Arduino)
 *   GPIO9  -> SCL (default for ESP32-S3 Arduino)
 *   GND    -> GND
 */

#include <Arduino.h>
#include <WiFi.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <Wire.h>

// ===================== PIN DEFINITIONS =====================
#define RFFE_SCLK_PIN   10
#define RFFE_SDATA_PIN  11

#define I2C_SDA_PIN     8
#define I2C_SCL_PIN     9

// ===================== RFFE TIMING (microseconds) =====================
#define RFFE_HALF_PERIOD_US   2
#define RFFE_SETUP_US         1
#define RFFE_HOLD_US          1

// ===================== RFFE COMMAND TYPES =====================
#define RFFE_CMD_EXT_WRITE       0x00
#define RFFE_CMD_EXT_READ        0x20
#define RFFE_CMD_REGISTER0       0x40
#define RFFE_CMD_REGISTER1       0x60

// ===================== WIFI SETTINGS =====================
const char* AP_SSID = "HIFIX_DIAGONSER";
const char* AP_PASS = "HF_12345";

// ===================== WEB SERVER =====================
AsyncWebServer server(80);

// ===================== RFFE DEVICE DATABASE =====================
struct RFFEDevice {
  uint8_t usid;
  const char* manufacturer;
  const char* type;
  const char* common_failure;
};

const RFFEDevice rffeDatabase[] = {
  {0x0, "Skyworks/Qorvo", "Power Amplifier (PA) - Primary Band", "No TX power, check PA supply, thermal damage"},
  {0x1, "Skyworks/Qorvo", "Power Amplifier (PA) - Secondary Band", "Intermittent signal, check matching network"},
  {0x2, "Skyworks/Qorvo", "Power Amplifier (PA) - Tertiary Band", "Low band failure, check DC bias"},
  {0x3, "Murata/Skyworks", "Front-End Module (FEM)", "No RX/TX switching, check antenna switch control"},
  {0x4, "Qorvo/Broadcom", "Antenna Tuner", "VSWR issues, check MEMS switch, calibration"},
  {0x5, "Qorvo/Skyworks", "Low Noise Amplifier (LNA)", "Poor reception, check LNA bias, matching"},
  {0x6, "Broadcom/Qorvo", "Diversity Receiver Module", "No diversity, check supply, crystal"},
  {0x7, "Skyworks", "Envelope Tracker", "PA efficiency issues, check VCC supply"},
  {0x8, "Murata", "RF Filter/Balun", "Insertion loss, check for physical damage"},
  {0x9, "Qorvo", "WiFi/BT Coexistence Module", "Interference issues, check isolation"},
  {0xA, "Various", "Secondary Antenna Switch", "No antenna selection, check control lines"},
  {0xB, "Various", "RF Power Detector", "Incorrect power reading, calibration needed"},
  {0xC, "Various", "Temperature Sensor (PA)", "Overheating shutdown, check thermal pad"},
  {0xD, "Various", "GPIO Expander (RF Control)", "Control signals missing, check supply"},
  {0xE, "Various", "Reserved/Special Function", "Unknown function, compare with known good"},
  {0xF, "Various", "Broadcast/Reserved", "Broadcast address, should not respond individually"}
};
const int rffeDatabaseSize = sizeof(rffeDatabase) / sizeof(rffeDatabase[0]);

// ===================== SCAN RESULTS STORAGE =====================
struct ScanResult {
  uint8_t usid;
  bool present;
  bool error;
  uint8_t reg0Value;
  uint8_t reg1Value;
  String status;
  String recommendation;
};
ScanResult rffeResults[16];
String lastRffeScanTime = "";

struct I2CScanResult {
  uint8_t address;
  bool present;
};
I2CScanResult i2cResults[128];
String lastI2CScanTime = "";

// ===================== HELPERS =====================
// Simple millis-based uptime timer to avoid NTP/TimeLib dependencies
String getUptime() {
  unsigned long t = millis();
  unsigned long s = (t / 1000UL) % 86400UL;
  unsigned h = s / 3600;
  unsigned m = (s / 60) % 60;
  unsigned sec = s % 60;
  char buf[16];
  sprintf(buf, "%02u:%02u:%02u", h, m, sec);
  return String(buf);
}

uint8_t parseHex8(const String& s) {
  if (s.startsWith("0x") || s.startsWith("0X")) return (uint8_t)strtol(s.c_str(), NULL, 16);
  return (uint8_t)strtol(s.c_str(), NULL, 10);
}

// ===================== RFFE LOW-LEVEL FUNCTIONS =====================
uint8_t calcParity(uint32_t data, uint8_t bits) {
  uint8_t p = 0;
  for (uint8_t i = 0; i < bits; i++) p ^= (data >> i) & 1;
  return p;
}

void rffeInit() {
  pinMode(RFFE_SCLK_PIN, OUTPUT);
  pinMode(RFFE_SDATA_PIN, OUTPUT_OPEN_DRAIN);
  digitalWrite(RFFE_SCLK_PIN, HIGH);
  digitalWrite(RFFE_SDATA_PIN, HIGH);
  delayMicroseconds(10);
}

void rffeSSC() {
  digitalWrite(RFFE_SDATA_PIN, LOW);
  delayMicroseconds(RFFE_SETUP_US);
  digitalWrite(RFFE_SCLK_PIN, LOW);
  delayMicroseconds(RFFE_HOLD_US);
}

void rffeSendBit(uint8_t bit) {
  digitalWrite(RFFE_SDATA_PIN, bit ? HIGH : LOW);
  delayMicroseconds(RFFE_SETUP_US);
  digitalWrite(RFFE_SCLK_PIN, HIGH);
  delayMicroseconds(RFFE_HALF_PERIOD_US);
  digitalWrite(RFFE_SCLK_PIN, LOW);
  delayMicroseconds(RFFE_HALF_PERIOD_US);
}

void rffeSendBits(uint32_t data, uint8_t numBits) {
  for (int8_t i = numBits - 1; i >= 0; i--) rffeSendBit((data >> i) & 1);
}

uint8_t rffeReceiveBit() {
  pinMode(RFFE_SDATA_PIN, INPUT);
  delayMicroseconds(RFFE_SETUP_US);
  digitalWrite(RFFE_SCLK_PIN, HIGH);
  delayMicroseconds(RFFE_HALF_PERIOD_US);
  uint8_t bit = digitalRead(RFFE_SDATA_PIN);
  digitalWrite(RFFE_SCLK_PIN, LOW);
  delayMicroseconds(RFFE_HALF_PERIOD_US);
  pinMode(RFFE_SDATA_PIN, OUTPUT_OPEN_DRAIN);
  return bit;
}

uint32_t rffeReceiveBits(uint8_t numBits) {
  uint32_t data = 0;
  for (uint8_t i = 0; i < numBits; i++) data = (data << 1) | rffeReceiveBit();
  return data;
}

void rffeBusPark(uint8_t clocks) {
  pinMode(RFFE_SDATA_PIN, OUTPUT_OPEN_DRAIN);
  digitalWrite(RFFE_SDATA_PIN, HIGH);
  for (uint8_t i = 0; i < clocks; i++) {
    delayMicroseconds(RFFE_SETUP_US);
    digitalWrite(RFFE_SCLK_PIN, HIGH);
    delayMicroseconds(RFFE_HALF_PERIOD_US);
    digitalWrite(RFFE_SCLK_PIN, LOW);
    delayMicroseconds(RFFE_HALF_PERIOD_US);
  }
}

bool rffeCheckACK() {
  pinMode(RFFE_SDATA_PIN, INPUT);
  delayMicroseconds(RFFE_SETUP_US);
  digitalWrite(RFFE_SCLK_PIN, HIGH);
  delayMicroseconds(RFFE_HALF_PERIOD_US);
  uint8_t ack = digitalRead(RFFE_SDATA_PIN);
  digitalWrite(RFFE_SCLK_PIN, LOW);
  delayMicroseconds(RFFE_HALF_PERIOD_US);
  pinMode(RFFE_SDATA_PIN, OUTPUT_OPEN_DRAIN);
  return (ack == LOW);
}

bool rffeSendUSID(uint8_t usid) {
  rffeSSC();
  rffeSendBits((usid << 1) | calcParity(usid, 4), 5);
  return rffeCheckACK();
}

bool rffeReadReg(uint8_t usid, uint8_t cmd, uint8_t* value) {
  if (!rffeSendUSID(usid)) return false;
  rffeSendBits((cmd << 1) | calcParity(cmd, 8), 9);
  rffeBusPark(2);
  uint32_t received = rffeReceiveBits(11);
  *value = (received >> 3) & 0xFF;
  return (calcParity(*value, 8) == (received & 1));
}

bool rffeReadExtended(uint8_t usid, uint8_t regAddr, uint8_t* value) {
  return rffeReadReg(usid, RFFE_CMD_EXT_READ | (regAddr & 0x1F), value);
}

// ===================== RFFE ANALYSIS =====================
String analyzeStatus(uint8_t usid, uint8_t reg0, bool acknowledged) {
  if (!acknowledged) {
    String a = "NOT RESPONDING\n- No ACK from device\n- Check power (VDD/VREG) and traces\n- IC may be damaged or missing\n";
    if (usid <= 0x6) a += "- CRITICAL: likely main RF component\n";
    return a;
  }
  String a;
  if ((reg0 >> 3) & 1) a += "ERROR FLAG SET (Reg0.3)\n";
  if (!((reg0 >> 2) & 1)) a += "CALIBRATION INCOMPLETE (Reg0.2)\n";
  if (!((reg0 >> 1) & 1)) a += "DEVICE DISABLED (Reg0.1)\n";
  if (a.length() == 0) a = "OK (no error, calibrated, enabled)";
  return a;
}

String getRecommendation(uint8_t usid, bool acknowledged, uint8_t reg0) {
  if (!acknowledged) {
    if (usid <= 0x3) return "HIGH PRIORITY: Replace this IC first (critical RF path).";
    if (usid <= 0x7) return "MEDIUM: Verify power; if OK, replace IC.";
    return "LOW: Optional feature; check schematic relevance.";
  }
  if ((reg0 >> 3) & 1) return "MEDIUM: Error flag set. Try power cycle; if persists, suspect IC.";
  return "OK: Responding normally.";
}

// ===================== SCANNERS =====================
void performRffeScan() {
  rffeInit();
  for (uint8_t usid = 0; usid < 16; usid++) {
    rffeResults[usid].usid = usid;
    rffeResults[usid].present = false;
    rffeResults[usid].error = false;
    rffeResults[usid].reg0Value = 0;
    rffeResults[usid].reg1Value = 0;

    bool ack = rffeSendUSID(usid);
    rffeBusPark(2);
    rffeResults[usid].present = ack;

    if (ack) {
      bool r0 = rffeReadReg(usid, RFFE_CMD_REGISTER0, &rffeResults[usid].reg0Value);
      bool r1 = rffeReadReg(usid, RFFE_CMD_REGISTER1, &rffeResults[usid].reg1Value);
      rffeResults[usid].error = !r0 || !r1;
    }
    rffeResults[usid].status = analyzeStatus(usid, rffeResults[usid].reg0Value, ack);
    rffeResults[usid].recommendation = getRecommendation(usid, ack, rffeResults[usid].reg0Value);
    delay(1);
  }
  lastRffeScanTime = getUptime();
}

void performI2CScan() {
  for (int i = 0; i < 128; i++) {
    i2cResults[i].address = (uint8_t)i;
    i2cResults[i].present = false;
  }
  for (uint8_t addr = 0x01; addr < 0x7F; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) i2cResults[addr].present = true;
  }
  lastI2CScanTime = getUptime();
}

// ===================== WEB SERVER HTML =====================
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <title>RFFE + I2C Scanner (ESP32-S3)</title>
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <style>
    *{box-sizing:border-box;margin:0;padding:0}
    body{font-family:system-ui,-apple-system,sans-serif;background:#111;color:#eee;padding:12px}
    h1{text-align:center;color:#0af;margin:4px 0 8px}
    .bar{background:#181818;padding:10px 12px;border-radius:8px;display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin-bottom:8px}
    button{border:none;border-radius:6px;padding:8px 18px;font-weight:600;cursor:pointer}
    .btn{background:#0af;color:#000}
    .btn:disabled{opacity:.4;cursor:default}
    .btn2{background:#222;color:#0af;border:1px solid #0af}
    .btn2:hover{background:#0af;color:#000}
    .tabs{display:flex;gap:0;margin-bottom:8px}
    .tab{padding:6px 14px;border-radius:6px 6px 0 0;background:#222;color:#888;cursor:pointer;border:1px solid #333;border-bottom:none}
    .tab.active{background:#181818;color:#0af;border-color:#0af}
    .pane{background:#181818;border:1px solid #222;border-radius:0 8px 8px 8px;padding:10px;margin-bottom:12px;display:none}
    .pane.show{display:block}
    .g{display:grid;grid-template-columns:repeat(auto-fill,minmax(320px,1fr));gap:8px}
    .card{background:#0d0d0d;border-radius:8px;padding:10px;border-left:3px solid #333}
    .card.ok{border-left-color:#0a0}
    .card.fail{border-left-color:#f44}
    .card.warn{border-left-color:#fa0}
    .badge{font-size:11px;padding:2px 8px;border-radius:10px;font-weight:700}
    .badge.ok{background:#0a03;color:#0a0}
    .badge.fail{background:#300;color:#f44}
    .badge.warn{background:#330;color:#fa0}
    .mono{font-family:monospace;font-size:12px;color:#0d4}
    .small{font-size:12px;color:#999}
    .mt{margin-top:6px}
    .mr{margin-top:8px}
    input,select{background:#0a0a0a;border:1px solid #333;color:#eee;padding:6px 8px;border-radius:6px;font-size:13px}
    .sep{height:1px;background:#222;margin:10px 0}
    #out{white-space:pre-wrap;font-family:monospace;font-size:12px;max-height:260px;overflow:auto;background:#0a0a0a;border-radius:6px;padding:8px}
  </style>
</head>
<body>
<h1>RFFE + I2C Scanner</h1>
<div class="tabs">
  <div class="tab active" onclick="show('rffe')">RFFE</div>
  <div class="tab" onclick="show('i2c')">I2C</div>
</div>
<div id="rffePane" class="pane show">
  <div class="bar">
    <button class="btn" id="rffeScanBtn" onclick="scanRFFE()">Scan RFFE</button>
    <span class="small" id="rffeTime">-</span>
  </div>
  <div class="g" id="rffeGrid"></div>
  <div class="sep"></div>
  <b>Manual RFFE</b>
  <div class="bar">
    <select id="rUsid">
      <option value="0">0</option><option value="1">1</option><option value="2">2</option><option value="3">3</option>
      <option value="4">4</option><option value="5">5</option><option value="6">6</option><option value="7">7</option>
      <option value="8">8</option><option value="9">9</option><option value="10">A</option><option value="11">B</option>
      <option value="12">C</option><option value="13">D</option><option value="14">E</option><option value="15">F</option>
    </select>
    <span>Reg:</span>
    <input type="number" id="rReg" min="0" max="31" value="0" style="width:70px">
    <button class="btn2" onclick="rffeReadOne()">Read</button>
    <button class="btn2" onclick="rffeReadAll()">Read All 32</button>
  </div>
  <div id="rffeManual" class="mono mr"></div>
</div>
<div id="i2cPane" class="pane">
  <div class="bar">
    <button class="btn" id="i2cScanBtn" onclick="scanI2C()">Scan I2C</button>
    <span class="small" id="i2cTime">-</span>
  </div>
  <div id="i2cList" class="mono mr"></div>
  <div class="sep"></div>
  <b>I2C Read/Write</b>
  <div class="bar">
    <span>Addr:</span><input type="text" id="i2cAddr" placeholder="0x68" style="width:80px">
    <span>Reg:</span><input type="text" id="i2cReg" placeholder="0x00" style="width:80px">
    <button class="btn2" onclick="i2cRead()">Read</button>
    <span>Val:</span><input type="text" id="i2cVal" placeholder="0xFF" style="width:80px">
    <button class="btn2" onclick="i2cWrite()">Write</button>
    <button class="btn2" onclick="i2cDump8()">Dump 8 regs</button>
  </div>
  <div id="i2cManual" class="mono mr"></div>
</div>
<script>
function show(id){
  document.querySelectorAll('.pane').forEach(p=>p.classList.remove('show'));
  document.getElementById(id+'Pane').classList.add('show');
  document.querySelectorAll('.tab').forEach((t,i)=>{
    t.classList.toggle('active', (id==='rffe'&&i===0)||(id==='i2c'&&i===1));
  });
}
function scanRFFE(){
  const b=document.getElementById('rffeScanBtn');b.disabled=true;b.textContent='Scanning...';
  fetch('/rffe/scan').then(r=>r.json()).then(d=>{
    document.getElementById('rffeTime').textContent=d.time;
    let h='';
    d.devices.forEach(v=>{
      let c='fail',t='NOT FOUND';
      if(v.present){c=v.error?'warn':'ok';t=v.error?'ERROR':'OK';}
      h+=`<div class="card ${c}"><b>USID 0x${v.usid.toString(16).toUpperCase()}</b> <span class="badge ${c}">${t}</span>
      <div class="small">${v.desc}</div>
      <div class="mono">Reg0: ${v.present?'0x'+v.reg0.toString(16).toUpperCase().padStart(2,'0'):'N/A'} &nbsp; Reg1: ${v.present?'0x'+v.reg1.toString(16).toUpperCase().padStart(2,'0'):'N/A'}</div>
      <div class="small mt">${v.status.replace(/\n/g,'<br>')}</div>
      <div class="small">${v.rec}</div></div>`;
    });
    document.getElementById('rffeGrid').innerHTML=h;
    b.disabled=false;b.textContent='Scan RFFE';
  }).catch(e=>{alert(e);b.disabled=false;b.textContent='Scan RFFE';});
}
function rffeReadOne(){
  const u=document.getElementById('rUsid').value, a=document.getElementById('rReg').value;
  fetch(`/rffe/read?usid=${u}&addr=${a}`).then(r=>r.json()).then(d=>{
    document.getElementById('rffeManual').textContent=
      d.ok?`USID 0x${(+u).toString(16).toUpperCase()} Reg 0x${(+a).toString(16).toUpperCase().padStart(2,'0')}: 0x${d.value.toString(16).toUpperCase().padStart(2,'0')} (${d.value})`:'FAILED (no ACK)';
  });
}
function rffeReadAll(){
  const u=document.getElementById('rUsid').value;
  fetch(`/rffe/readall?usid=${u}`).then(r=>r.json()).then(d=>{
    let s=`USID 0x${(+u).toString(16).toUpperCase()} dump:\n`;
    d.regs.forEach(r=>{s+=`0x${r.addr.toString(16).toUpperCase().padStart(2,'0')}: ${r.ok?'0x'+r.value.toString(16).toUpperCase().padStart(2,'0'):'FAIL'}\n`;});
    document.getElementById('rffeManual').textContent=s;
  });
}
function scanI2C(){
  const b=document.getElementById('i2cScanBtn');b.disabled=true;b.textContent='Scanning...';
  fetch('/i2c/scan').then(r=>r.json()).then(d=>{
    document.getElementById('i2cTime').textContent=d.time;
    let s='I2C devices found: '+d.count+'\n';
    if(d.addrs.length===0) s+='(none)';
    else d.addrs.forEach(a=>{s+='0x'+a.toString(16).toUpperCase().padStart(2,'0')+' ';});
    document.getElementById('i2cList').textContent=s;
    b.disabled=false;b.textContent='Scan I2C';
  }).catch(e=>{alert(e);b.disabled=false;b.textContent='Scan I2C';});
}
function i2cRead(){
  const a=document.getElementById('i2cAddr').value, r=document.getElementById('i2cReg').value;
  fetch(`/i2c/read?addr=${a}&reg=${r}`).then(r=>r.json()).then(d=>{
    document.getElementById('i2cManual').textContent=
      d.ok?'Read @0x'+(+('0x'+a.slice(2)).toString(16).toUpperCase()+' 0x'+(+('0x'+r.slice(2)).toString(16).toUpperCase())+': 0x'+d.value.toString(16).toUpperCase().padStart(2,'0'):'FAILED (NACK)';
  });
}
function i2cWrite(){
  const a=document.getElementById('i2cAddr').value, r=document.getElementById('i2cReg').value, v=document.getElementById('i2cVal').value;
  fetch(`/i2c/write?addr=${a}&reg=${r}&val=${v}`).then(r=>r.json()).then(d=>{
    document.getElementById('i2cManual').textContent=d.ok?'OK (written)':'FAILED (NACK)';
  });
}
function i2cDump8(){
  const a=document.getElementById('i2cAddr').value;
  fetch(`/i2c/dump?addr=${a}&n=8`).then(r=>r.json()).then(d=>{
    let s='Dump @0x'+(+('0x'+a.slice(2)).toString(16).toUpperCase()+':\n';
    d.regs.forEach(r=>{s+='0x'+r.addr.toString(16).toUpperCase().padStart(2,'0')+': '+(r.ok?'0x'+r.value.toString(16).toUpperCase().padStart(2,'0'):'FAIL')+'\n';});
    document.getElementById('i2cManual').textContent=s;
  });
}
window.onload=()=>scanRFFE();
</script>
</body>
</html>
)rawliteral";

// ===================== WEB SERVER ROUTES =====================
void setupWebServer() {
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "text/html", index_html);
  });

  server.on("/rffe/scan", HTTP_GET, [](AsyncWebServerRequest *request) {
    performRffeScan();
    String json = "{\"time\":\"" + lastRffeScanTime + "\",\"devices\":[";
    for (int i = 0; i < 16; i++) {
      if (i) json += ",";
      String desc = "Unknown";
      if (rffeResults[i].usid < rffeDatabaseSize) {
        desc = String(rffeDatabase[rffeResults[i].usid].manufacturer) + " - " +
               String(rffeDatabase[rffeResults[i].usid].type);
      }
      json += "{\"usid\":" + String(rffeResults[i].usid) +
              ",\"present\":" + String(rffeResults[i].present ? "true" : "false") +
              ",\"error\":" + String(rffeResults[i].error ? "true" : "false") +
              ",\"reg0\":" + String(rffeResults[i].reg0Value) +
              ",\"reg1\":" + String(rffeResults[i].reg1Value) +
              ",\"desc\":\"" + desc + "\"" +
              ",\"status\":\"" + rffeResults[i].status + "\"" +
              ",\"rec\":\"" + rffeResults[i].recommendation + "\"}";
    }
    json += "]}";
    request->send(200, "application/json", json);
  });

  server.on("/rffe/read", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!request->hasParam("usid") || !request->hasParam("addr")) {
      request->send(400, "application/json", "{\"ok\":false}"); return;
    }
    uint8_t usid = (uint8_t)request->getParam("usid")->value().toInt();
    uint8_t addr = (uint8_t)request->getParam("addr")->value().toInt();
    uint8_t value = 0;
    bool ok = rffeReadExtended(usid, addr, &value);
    request->send(200, "application/json", "{\"ok\":" + String(ok ? "true" : "false") + ",\"value\":" + String(value) + "}");
  });

  server.on("/rffe/readall", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!request->hasParam("usid")) { request->send(400, "application/json", "{\"regs\":[]}"); return; }
    uint8_t usid = (uint8_t)request->getParam("usid")->value().toInt();
    String json = "{\"regs\":[";
    for (int addr = 0; addr < 32; addr++) {
      if (addr) json += ",";
      uint8_t value = 0;
      bool ok = rffeReadExtended(usid, (uint8_t)addr, &value);
      json += "{\"addr\":" + String(addr) + ",\"ok\":" + String(ok ? "true" : "false") + ",\"value\":" + String(value) + "}";
    }
    json += "]}";
    request->send(200, "application/json", json);
  });

  server.on("/i2c/scan", HTTP_GET, [](AsyncWebServerRequest *request) {
    performI2CScan();
    String addrs = "";
    int count = 0;
    for (int i = 1; i < 128; i++) {
      if (i2cResults[i].present) {
        if (count) addrs += ",";
        addrs += String(i);
        count++;
      }
    }
    request->send(200, "application/json", "{\"time\":\"" + lastI2CScanTime + "\",\"count\":" + String(count) + ",\"addrs\":[" + addrs + "]}");
  });

  server.on("/i2c/read", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!request->hasParam("addr") || !request->hasParam("reg")) {
      request->send(400, "application/json", "{\"ok\":false}"); return;
    }
    uint8_t devAddr = parseHex8(request->getParam("addr")->value());
    uint8_t reg = parseHex8(request->getParam("reg")->value());
    Wire.beginTransmission(devAddr);
    Wire.write(reg);
    Wire.endTransmission(false);
    uint8_t n = Wire.requestFrom(devAddr, (uint8_t)1);
    if (n == 1) {
      uint8_t v = Wire.read();
      request->send(200, "application/json", "{\"ok\":true,\"value\":" + String(v) + "}");
    } else {
      request->send(200, "application/json", "{\"ok\":false}");
    }
  });

  server.on("/i2c/write", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!request->hasParam("addr") || !request->hasParam("reg") || !request->hasParam("val")) {
      request->send(400, "application/json", "{\"ok\":false}"); return;
    }
    uint8_t devAddr = parseHex8(request->getParam("addr")->value());
    uint8_t reg = parseHex8(request->getParam("reg")->value());
    uint8_t val = parseHex8(request->getParam("val")->value());
    Wire.beginTransmission(devAddr);
    Wire.write(reg);
    Wire.write(val);
    uint8_t err = Wire.endTransmission();
    request->send(200, "application/json", "{\"ok\":" + String(err == 0 ? "true" : "false") + "}");
  });

  server.on("/i2c/dump", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!request->hasParam("addr")) { request->send(400, "application/json", "{\"regs\":[]}"); return; }
    uint8_t devAddr = parseHex8(request->getParam("addr")->value());
    int n = 8;
    if (request->hasParam("n")) n = constrain(request->getParam("n")->value().toInt(), 1, 128);
    String json = "{\"regs\":[";
    for (int i = 0; i < n; i++) {
      if (i) json += ",";
      Wire.beginTransmission(devAddr);
      Wire.write((uint8_t)i);
      Wire.endTransmission(false);
      uint8_t rr = Wire.requestFrom(devAddr, (uint8_t)1);
      bool ok = (rr == 1);
      uint8_t v = ok ? Wire.read() : 0;
      json += "{\"addr\":" + String(i) + ",\"ok\":" + String(ok ? "true" : "false") + ",\"value\":" + String(v) + "}";
    }
    json += "]}";
    request->send(200, "application/json", json);
  });

  server.begin();
}

// ===================== SERIAL CONSOLE =====================
void printHelp() {
  Serial.println("\n--- COMMANDS ---");
  Serial.println("RFFE:");
  Serial.println("  rffe.scan        - Scan all RFFE USIDs 0..15");
  Serial.println("  rffe.read u r    - Read RFFE register r at USID u");
  Serial.println("  rffe.readall u   - Read 32 registers at USID u");
  Serial.println("I2C:");
  Serial.println("  i2c.scan         - Scan I2C bus 0x01..0x7F");
  Serial.println("  i2c.read a r     - Read register r at I2C address a");
  Serial.println("  i2c.write a r v  - Write value v to register r at address a");
  Serial.println("  i2c.dump a [n]   - Dump n (default 8) registers at address a");
  Serial.println("Other:");
  Serial.println("  wifi             - Show AP info");
  Serial.println("  help             - This help");
}

void printRffeScanSerial() {
  Serial.println("\n=== RFFE SCAN ===");
  int found = 0, missing = 0, errors = 0;
  for (int i = 0; i < 16; i++) {
    Serial.printf("USID 0x%X: %s%s\n", i,
      rffeResults[i].present ? "PRESENT" : "NOT FOUND",
      (rffeResults[i].present && rffeResults[i].error) ? " (ERROR)" : "");
    if (rffeResults[i].present) {
      found++;
      if (rffeResults[i].error) errors++;
      Serial.printf("  Reg0=0x%02X  Reg1=0x%02X\n", rffeResults[i].reg0Value, rffeResults[i].reg1Value);
    } else {
      missing++;
    }
    Serial.printf("  %s\n", rffeResults[i].status.c_str());
    Serial.printf("  -> %s\n", rffeResults[i].recommendation.c_str());
  }
  Serial.printf("Summary: Found=%d Missing=%d Errors=%d\n", found, missing, errors);
}

void printI2CScanSerial() {
  Serial.println("\n=== I2C SCAN ===");
  int n = 0;
  for (int i = 1; i < 128; i++) {
    if (i2cResults[i].present) {
      Serial.printf("Device at 0x%02X\n", i);
      n++;
    }
  }
  if (n == 0) Serial.println("No I2C devices found.");
  Serial.printf("Total: %d\n", n);
}

void handleSerialCommand(String cmd) {
  cmd.trim();
  if (!cmd.length()) return;

  if (cmd.equalsIgnoreCase("rffe.scan") || cmd.equalsIgnoreCase("rffe.s")) {
    Serial.println("Scanning RFFE...");
    performRffeScan();
    printRffeScanSerial();
  }
  else if (cmd.startsWith("rffe.read ")) {
    int s1 = cmd.indexOf(' '), s2 = cmd.indexOf(' ', s1 + 1);
    if (s2 == -1) { Serial.println("Usage: rffe.read <usid> <reg>"); return; }
    uint8_t usid = (uint8_t)strtol(cmd.substring(s1 + 1, s2).c_str(), NULL, 0);
    uint8_t reg  = (uint8_t)strtol(cmd.substring(s2 + 1).c_str(), NULL, 0);
    if (usid > 15 || reg > 31) { Serial.println("Invalid USID (0-15) or register (0-31)"); return; }
    rffeInit();
    uint8_t val = 0;
    bool ok = rffeReadExtended(usid, reg, &val);
    if (ok) Serial.printf("USID 0x%X Reg 0x%02X = 0x%02X (%d)\n", usid, reg, val, val);
    else Serial.printf("USID 0x%X Reg 0x%02X = FAILED\n", usid, reg);
  }
  else if (cmd.startsWith("rffe.readall ")) {
    int s = cmd.indexOf(' ');
    uint8_t usid = (uint8_t)strtol(cmd.substring(s + 1).c_str(), NULL, 0);
    if (usid > 15) { Serial.println("Invalid USID"); return; }
    rffeInit();
    Serial.printf("USID 0x%X dump:\n", usid);
    for (int reg = 0; reg < 32; reg++) {
      uint8_t val = 0;
      bool ok = rffeReadExtended(usid, (uint8_t)reg, &val);
      Serial.printf("0x%02X: %s\n", reg, ok ? String("0x" + String(val, HEX)).c_str() : "FAIL");
    }
  }
  else if (cmd.equalsIgnoreCase("i2c.scan") || cmd.equalsIgnoreCase("i2c.s")) {
    Serial.println("Scanning I2C...");
    performI2CScan();
    printI2CScanSerial();
  }
  else if (cmd.startsWith("i2c.read ")) {
    int s1 = cmd.indexOf(' '), s2 = cmd.indexOf(' ', s1 + 1);
    if (s2 == -1) { Serial.println("Usage: i2c.read <addr> <reg>"); return; }
    uint8_t devAddr = (uint8_t)strtol(cmd.substring(s1 + 1, s2).c_str(), NULL, 0);
    uint8_t reg     = (uint8_t)strtol(cmd.substring(s2 + 1).c_str(), NULL, 0);
    Wire.beginTransmission(devAddr);
    Wire.write(reg);
    Wire.endTransmission(false);
    uint8_t n = Wire.requestFrom(devAddr, (uint8_t)1);
    if (n == 1) {
      uint8_t v = Wire.read();
      Serial.printf("I2C 0x%02X Reg 0x%02X = 0x%02X (%d)\n", devAddr, reg, v, v);
    } else {
      Serial.printf("I2C 0x%02X Reg 0x%02X = FAILED (NACK)\n", devAddr, reg);
    }
  }
  else if (cmd.startsWith("i2c.write ")) {
    int s1 = cmd.indexOf(' '), s2 = cmd.indexOf(' ', s1 + 1), s3 = cmd.indexOf(' ', s2 + 1);
    if (s3 == -1) { Serial.println("Usage: i2c.write <addr> <reg> <val>"); return; }
    uint8_t devAddr = (uint8_t)strtol(cmd.substring(s1 + 1, s2).c_str(), NULL, 0);
    uint8_t reg     = (uint8_t)strtol(cmd.substring(s2 + 1, s3).c_str(), NULL, 0);
    uint8_t val     = (uint8_t)strtol(cmd.substring(s3 + 1).c_str(), NULL, 0);
    Wire.beginTransmission(devAddr);
    Wire.write(reg);
    Wire.write(val);
    uint8_t err = Wire.endTransmission();
    if (err == 0) Serial.printf("OK: wrote 0x%02X to I2C 0x%02X Reg 0x%02X\n", val, devAddr, reg);
    else Serial.printf("FAIL: I2C 0x%02X NACK (err=%d)\n", devAddr, err);
  }
  else if (cmd.startsWith("i2c.dump ")) {
    int s1 = cmd.indexOf(' '), s2 = cmd.indexOf(' ', s1 + 1);
    int count = 8;
    uint8_t devAddr;
    if (s2 == -1) devAddr = (uint8_t)strtol(cmd.substring(s1 + 1).c_str(), NULL, 0);
    else {
      devAddr = (uint8_t)strtol(cmd.substring(s1 + 1, s2).c_str(), NULL, 0);
      count = (int)strtol(cmd.substring(s2 + 1).c_str(), NULL, 0);
    }
    count = constrain(count, 1, 128);
    Serial.printf("I2C dump @0x%02X (%d regs):\n", devAddr, count);
    for (int i = 0; i < count; i++) {
      Wire.beginTransmission(devAddr);
      Wire.write((uint8_t)i);
      Wire.endTransmission(false);
      uint8_t n = Wire.requestFrom(devAddr, (uint8_t)1);
      if (n == 1) {
        uint8_t v = Wire.read();
        Serial.printf("0x%02X: 0x%02X\n", i, v);
      } else {
        Serial.printf("0x%02X: FAIL\n", i);
      }
    }
  }
  else if (cmd.equalsIgnoreCase("wifi") || cmd.equalsIgnoreCase("w")) {
    Serial.printf("WiFi SSID: %s  Password: %s\n", AP_SSID, AP_PASS);
    Serial.printf("IP: %s  Open: http://%s\n", WiFi.softAPIP().toString().c_str(), WiFi.softAPIP().toString().c_str());
  }
  else if (cmd.equalsIgnoreCase("help") || cmd.equalsIgnoreCase("h") || cmd == "?") {
    printHelp();
  }
  else {
    Serial.println("Unknown command. Type: help");
  }
}

// ===================== SETUP =====================
void setup() {
  Serial.begin(115200);
  delay(1000);

  Serial.println("\nESP32-S3 RFFE + I2C Scanner");

  rffeInit();
  Serial.printf("RFFE: SCLK=GPIO%d  SDATA=GPIO%d\n", RFFE_SCLK_PIN, RFFE_SDATA_PIN);

  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
  Serial.printf("I2C:  SDA=GPIO%d  SCL=GPIO%d\n", I2C_SDA_PIN, I2C_SCL_PIN);

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASS);
  Serial.printf("WiFi AP: %s (IP: %s)\n", AP_SSID, WiFi.softAPIP().toString().c_str());

  setupWebServer();
  printHelp();
  Serial.println("Ready.");
}

// ===================== LOOP =====================
void loop() {
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    handleSerialCommand(cmd);
  }
  delay(10);
}