#include <Arduino.h>
#include <FastLED.h>
#include <WiFi.h>
#include <WebServer.h>

// =====================================================
// КОНФИГУРАЦИЯ
// =====================================================
#define AP_SSID     "RAMS_LED_TEST"
#define AP_PASS     "rams2026"
#define NUM_STRIPS  10
#define MAX_LEDS    150
#define FPS         50
#define NUM_ZONES   16

//  idx:   0    1    2    3    4    5    6    7    8    9
// pin:   21   22   23   15   13   27   32   33    5    2
// desc:  R1   R2   R3   R4   R5   R6   R7   R8  Inner Outer
static const uint8_t  PIN_GPIO[NUM_STRIPS] = { 21, 22, 23, 15, 13, 27, 32, 33,  5,  2 };
static const uint16_t PIN_LEDS[NUM_STRIPS] = { 33, 33, 33, 33, 33, 33, 33, 33, 64, 150 };

// =====================================================
// PIZZA LAYOUT
// =====================================================
// Лучи по часовой: 21→22→23→15→13→27→32→33
// Strip indices:    0   1   2   3   4   5   6   7
static const uint8_t RAY[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };

#define S_INNER  8   // пин 5, внутренний круг 64 LED
#define S_OUTER  9   // пин 2, внешний круг 200 LED

#define RAY_IN_START   0
#define RAY_IN_COUNT  18   // 0-17
#define RAY_OUT_START 18
#define RAY_OUT_COUNT 15   // 18-32

// =====================================================
// МАППИНГ КРУГОВ — РЕДАКТИРУЙ ЗДЕСЬ
// =====================================================
// Внутренний круг (пин 5, 64 LED):  {start, count} для каждой доли
//                                     доля1    доля2   доля3   доля4   доля5   доля6   доля7   доля8
static const uint16_t INNER_START[8] = { 16,     8,      0,     56,     47,     40,     33,     24 };
static const uint16_t INNER_COUNT[8] = {  8,     8,      8,      9,      9,      7,      7,      9 };

// Внешний круг (пин 2, 150 LED):  {start, count} для каждой доли (ОБРАТНЫЙ ПОРЯДОК!)
//                                     доля1    доля2   доля3   доля4   доля5   доля6   доля7   доля8
static const uint16_t OUTER_START[8]   = { 128,   106,     84,     62,     38,     18,      0,      0 };
static const uint16_t OUTER_COUNT[8]   = {  22,    22,     22,     22,     24,     20,     18,      0 };

// =====================================================
// ДАННЫЕ
// =====================================================
static CRGB    leds[NUM_STRIPS][MAX_LEDS];
static uint8_t heat[NUM_STRIPS][MAX_LEDS];
static bool    mask[NUM_STRIPS][MAX_LEDS];

// Зоны
struct Seg { uint8_t strip; uint16_t start, count; };
struct ZoneDef { Seg s[4]; };  // Увеличил до 4 сегментов!
static ZoneDef zones[NUM_ZONES];

static uint16_t zMask = 0;
static uint8_t  gR = 255, gG = 255, gB = 255;
static uint8_t  gBri = 128;
static uint8_t  gFx = 0;
static uint8_t  gSpd = 128;
static bool     dirty = true;

WebServer server(80);

// =====================================================
// ИНИЦИАЛИЗАЦИЯ ЗОН
// =====================================================
static void initZones() {
    for (int i = 0; i < 8; i++) {
        uint8_t L = RAY[i], R = RAY[(i + 1) % 8];

        if (i == 7) {
            // Блок 8 (доля 8): ПОЛНЫЕ лучи (0-32) + внутренний круг, БЕЗ большого круга!
            zones[i * 2]     = {{ {L, 0, 33},  // весь луч L
                                  {R, 0, 33},  // весь луч R
                                  {S_INNER, INNER_START[i], INNER_COUNT[i]},  // + малый круг
                                  {0, 0, 0} }};
            zones[i * 2 + 1] = {{ {L, 0, 33},  // весь луч L
                                  {R, 0, 33},  // весь луч R
                                  {S_INNER, INNER_START[i], INNER_COUNT[i]},  // + малый круг
                                  {0, 0, 0} }};
        } else {
            // Блоки 1-7: разделение на inner/outer + круги
            // OUTER зона: 2 луча (внешняя часть) + большой круг
            zones[i * 2]     = {{ {L, RAY_OUT_START, RAY_OUT_COUNT},
                                  {R, RAY_OUT_START, RAY_OUT_COUNT},
                                  {S_OUTER, OUTER_START[i], OUTER_COUNT[i]},
                                  {0, 0, 0} }};  // пустой 4-й сегмент
            // INNER зона: 2 луча (внутренняя часть) + малый круг + БОЛЬШОЙ КРУГ!
            zones[i * 2 + 1] = {{ {L, RAY_IN_START, RAY_IN_COUNT},
                                  {R, RAY_IN_START, RAY_IN_COUNT},
                                  {S_INNER, INNER_START[i], INNER_COUNT[i]},
                                  {S_OUTER, OUTER_START[i], OUTER_COUNT[i]} }};  // + большой круг!
        }
    }
}

static void recomputeMask() {
    memset(mask, 0, sizeof(mask));
    for (int z = 0; z < NUM_ZONES; z++) {
        if (!(zMask & (1 << z))) continue;
        for (int i = 0; i < 4; i++) {  // Теперь 4 сегмента!
            const Seg& sg = zones[z].s[i];
            if (sg.count == 0) continue;  // Пропускаем пустые сегменты
            for (uint16_t j = sg.start; j < sg.start + sg.count && j < PIN_LEDS[sg.strip]; j++)
                mask[sg.strip][j] = true;
        }
    }
    dirty = true;
}

static void applyMask() {
    for (int s = 0; s < NUM_STRIPS; s++)
        for (uint16_t j = 0; j < PIN_LEDS[s]; j++)
            if (!mask[s][j]) leds[s][j] = CRGB::Black;
}

// =====================================================
// ЭФФЕКТЫ
// =====================================================
static void fxSolid() {
    if (!dirty) return;
    dirty = false;
    CRGB c(gR, gG, gB);
    for (int s = 0; s < NUM_STRIPS; s++)
        for (uint16_t j = 0; j < PIN_LEDS[s]; j++)
            leds[s][j] = mask[s][j] ? c : CRGB::Black;
    FastLED.show();
}

static void fxPulse() {
    CRGB c(gR, gG, gB);
    c.nscale8(beatsin8(map(gSpd, 0, 255, 8, 60), 15, 255));
    for (int s = 0; s < NUM_STRIPS; s++)
        for (uint16_t j = 0; j < PIN_LEDS[s]; j++)
            leds[s][j] = mask[s][j] ? c : CRGB::Black;
}

static void fxRainbow() {
    static uint8_t hue = 0;
    hue += map(gSpd, 0, 255, 1, 5);
    for (int s = 0; s < NUM_STRIPS; s++)
        for (uint16_t j = 0; j < PIN_LEDS[s]; j++)
            leds[s][j] = mask[s][j] ? (CRGB)CHSV(hue + j * 3 + s * 25, 255, 255) : CRGB::Black;
}

static void fxChase() {
    static uint16_t pos = 0;
    static uint32_t last = 0;
    uint32_t now = millis();
    if (now - last >= (uint32_t)map(gSpd, 0, 255, 150, 20)) { last = now; pos++; }
    for (int s = 0; s < NUM_STRIPS; s++) {
        uint16_t n = PIN_LEDS[s];
        fill_solid(leds[s], n, CRGB::Black);
        uint16_t p = pos % n;
        leds[s][p] = CRGB(gR, gG, gB);
        for (int t = 1; t <= 6 && t < (int)n; t++) {
            int tp = ((int)p - t + (int)n) % (int)n;
            leds[s][tp].setRGB(gR, gG, gB);
            leds[s][tp].nscale8(255 - t * 40);
        }
    }
    applyMask();
}

static void fxSparkle() {
    uint8_t rate = map(gSpd, 0, 255, 30, 180);
    for (int s = 0; s < NUM_STRIPS; s++) {
        for (uint16_t j = 0; j < PIN_LEDS[s]; j++)
            leds[s][j].nscale8(170);
        if (random8() < rate) {
            uint16_t p = random16() % PIN_LEDS[s];
            if (mask[s][p]) leds[s][p] = CRGB(gR, gG, gB);
        }
    }
    applyMask();
}

static void fxWave() {
    static uint16_t phase = 0;
    phase += map(gSpd, 0, 255, 50, 600);
    for (int s = 0; s < NUM_STRIPS; s++)
        for (uint16_t j = 0; j < PIN_LEDS[s]; j++) {
            if (!mask[s][j]) { leds[s][j] = CRGB::Black; continue; }
            leds[s][j].setRGB(gR, gG, gB);
            leds[s][j].nscale8(sin8((uint8_t)(j * 255 / PIN_LEDS[s]) + (phase >> 8) + s * 40));
        }
}

static void fxFire() {
    uint8_t cool = map(gSpd, 0, 255, 20, 80);
    uint8_t spark = map(gSpd, 0, 255, 60, 200);
    for (int s = 0; s < NUM_STRIPS; s++) {
        uint16_t n = PIN_LEDS[s];
        for (uint16_t j = 0; j < n; j++)
            heat[s][j] = qsub8(heat[s][j], random8(0, ((cool * 10) / n) + 2));
        for (int j = n - 1; j >= 2; j--)
            heat[s][j] = ((uint16_t)heat[s][j-1] + heat[s][j-2] + heat[s][j-2]) / 3;
        if (random8() < spark) {
            uint8_t y = random8(min((uint16_t)4, n));
            heat[s][y] = qadd8(heat[s][y], random8(160, 255));
        }
        for (uint16_t j = 0; j < n; j++)
            leds[s][j] = HeatColor(heat[s][j]);
    }
    applyMask();
}

static void fxMeteor() {
    static uint16_t pos = 0;
    static uint32_t last = 0;
    uint32_t now = millis();
    if (now - last >= (uint32_t)map(gSpd, 0, 255, 80, 10)) { last = now; pos++; }
    for (int s = 0; s < NUM_STRIPS; s++) {
        uint16_t n = PIN_LEDS[s];
        for (uint16_t j = 0; j < n; j++)
            if (random8() < 100) leds[s][j].nscale8(140);
        uint16_t head = pos % (n * 2);
        if (head < n) {
            leds[s][head] = CRGB(gR, gG, gB);
            if (head > 0) { leds[s][head-1].setRGB(gR, gG, gB); leds[s][head-1].nscale8(180); }
        }
    }
    applyMask();
}

// =====================================================
// HTML
// =====================================================
static const char HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html><html lang="ru"><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>RAMS LED Control</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{font-family:system-ui,sans-serif;background:#0f0f1a;color:#ddd;padding:10px;max-width:600px;margin:0 auto}
h1{text-align:center;color:#0ef;font-size:1.3em;margin:6px 0 10px}
.sec{background:#1a1a2e;border-radius:12px;padding:10px;margin-bottom:8px}
.row{display:flex;flex-wrap:wrap;gap:6px;align-items:center;justify-content:center}
.g{display:flex;align-items:center;gap:4px}
label{font-size:.78em;color:#999}
input[type=color]{width:40px;height:30px;border:2px solid #333;border-radius:6px;cursor:pointer;background:none;padding:0}
input[type=range]{accent-color:#0ef;width:100px}
.v{color:#0ef;font-size:.8em;min-width:24px}
.btn{padding:5px 10px;border:none;border-radius:7px;cursor:pointer;font-weight:600;font-size:.75em}
.btn:active{transform:scale(.93)}
.bon{background:#0a7;color:#fff}.boff{background:#a33;color:#fff}
.bout{background:#07a;color:#fff}.bin{background:#70a;color:#fff}
.fx{display:flex;flex-wrap:wrap;gap:3px;justify-content:center}
.fb{padding:4px 8px;border:2px solid #333;border-radius:16px;background:transparent;color:#777;cursor:pointer;font-size:.73em;transition:all .15s}
.fb.act{border-color:#0ef;color:#0ef;background:rgba(0,238,255,.08)}
.zg{display:grid;grid-template-columns:28px repeat(8,1fr);gap:3px;margin-top:4px}
.zl{font-size:.65em;color:#999;display:flex;align-items:center;cursor:pointer}
.zl:hover{color:#0ef}
.zh{text-align:center;font-size:.58em;color:#666;line-height:1.2;cursor:pointer}
.zh:hover{color:#0ef}
.zh b{color:#888;font-size:1.15em}
.zb{padding:8px 2px;border:2px solid #333;border-radius:8px;background:transparent;color:#555;
    cursor:pointer;font-size:.7em;text-align:center;transition:all .12s}
.zb.act{border-color:#0ef;color:#0ef;background:rgba(0,238,255,.1);box-shadow:0 0 6px rgba(0,238,255,.15)}
.zb:hover{border-color:rgba(0,238,255,.4)}
.ft{text-align:center;color:#444;font-size:.6em;margin-top:6px}
</style></head><body>
<h1>RAMS LED Control</h1>
<div class="sec">
 <div class="row">
  <div class="g"><label>Color</label><input type="color" id="clr" value="#ffffff"></div>
  <div class="g"><label>Bright</label><input type="range" id="bri" min="0" max="255" value="128"><span class="v" id="bv">128</span></div>
  <div class="g"><label>Speed</label><input type="range" id="spd" min="0" max="255" value="128"><span class="v" id="sv">128</span></div>
 </div>
 <div class="row" style="margin-top:6px">
  <button class="btn bon" onclick="za(0xFFFF)">ALL ON</button>
  <button class="btn boff" onclick="za(0)">ALL OFF</button>
  <button class="btn bout" onclick="za(0x5555)">OUTER</button>
  <button class="btn bin" onclick="za(0xAAAA)">INNER</button>
 </div>
</div>
<div class="sec"><div class="fx" id="fxb"></div></div>
<div class="sec"><div class="zg" id="zg"></div></div>
<div class="ft">8 rays x 2 zones = 16 | Rays 33 LED | Outer 150 LED | Inner 64 LED</div>
<script>
const FX=['Статика','Пульс','Радуга','Бегущий','Искры','Волна','Огонь','Метеор'];
const RY=[21,22,23,15,13,27,32,33];
let zM=0,D={};
function init(){
  const fb=document.getElementById('fxb');
  FX.forEach((n,i)=>{const b=document.createElement('button');
    b.className='fb';b.textContent=n;b.onclick=()=>sf(i);fb.appendChild(b)});
  let h='<div></div>';
  for(let i=0;i<8;i++) h+='<div class="zh" onclick="ts('+i+')"><b>'+(i+1)+'</b><br>'+RY[i]+'-'+RY[(i+1)%8]+'</div>';
  h+='<div class="zl" onclick="za(0x5555)">OUT</div>';
  for(let i=0;i<8;i++) h+='<div class="zb" id="z'+(i*2)+'" onclick="tz('+(i*2)+')">'+(i+1)+'</div>';
  h+='<div class="zl" onclick="za(0xAAAA)">IN</div>';
  for(let i=0;i<8;i++) h+='<div class="zb" id="z'+(i*2+1)+'" onclick="tz('+(i*2+1)+')">'+(i+1)+'</div>';
  document.getElementById('zg').innerHTML=h;
  fetch('/api/state').then(r=>r.json()).then(s=>{
    zM=s.zm;uZ();
    document.getElementById('bri').value=s.bri;document.getElementById('bv').textContent=s.bri;
    document.getElementById('spd').value=s.spd;document.getElementById('sv').textContent=s.spd;
    document.getElementById('clr').value='#'+('000000'+((s.r<<16)|(s.g<<8)|s.b).toString(16)).slice(-6);
    document.querySelectorAll('.fb').forEach((b,i)=>b.classList.toggle('act',i==s.fx));
  }).catch(()=>{});
}
function uZ(){for(let i=0;i<16;i++){const e=document.getElementById('z'+i);if(e)e.classList.toggle('act',(zM>>i)&1)}}
function sZ(){clearTimeout(D.z);D.z=setTimeout(()=>fetch('/api/zones?m='+zM,{method:'POST'}),30)}
function tz(z){zM^=(1<<z);uZ();sZ()}
function ts(i){zM^=(3<<(i*2));uZ();sZ()}
function za(m){zM=m;uZ();sZ()}
function sf(id){document.querySelectorAll('.fb').forEach((b,i)=>b.classList.toggle('act',i==id));fetch('/api/fx?id='+id,{method:'POST'})}
document.getElementById('clr').addEventListener('input',function(){
  const h=this.value,r=parseInt(h.substr(1,2),16),g=parseInt(h.substr(3,2),16),b=parseInt(h.substr(5,2),16);
  fetch('/api/color?r='+r+'&g='+g+'&b='+b,{method:'POST'});
});
document.getElementById('bri').addEventListener('input',function(){
  document.getElementById('bv').textContent=this.value;
  clearTimeout(D.b);D.b=setTimeout(()=>fetch('/api/bri?v='+this.value,{method:'POST'}),40);
});
document.getElementById('spd').addEventListener('input',function(){
  document.getElementById('sv').textContent=this.value;
  clearTimeout(D.s);D.s=setTimeout(()=>fetch('/api/spd?v='+this.value,{method:'POST'}),40);
});
init();
</script></body></html>
)rawliteral";

// =====================================================
// API
// =====================================================
static void hRoot()  { server.send_P(200, "text/html", HTML); }
static void hState() {
    String j = "{\"bri\":"; j += gBri;
    j += ",\"spd\":"; j += gSpd;
    j += ",\"fx\":";  j += gFx;
    j += ",\"r\":";   j += gR;
    j += ",\"g\":";   j += gG;
    j += ",\"b\":";   j += gB;
    j += ",\"zm\":";  j += zMask;
    j += "}";
    server.send(200, "application/json", j);
}
static void hZones() { zMask = (uint16_t)server.arg("m").toInt(); recomputeMask(); server.send(200,"text/plain","ok"); }
static void hColor() { gR=constrain(server.arg("r").toInt(),0,255); gG=constrain(server.arg("g").toInt(),0,255); gB=constrain(server.arg("b").toInt(),0,255); dirty=true; server.send(200,"text/plain","ok"); }
static void hBri()   { gBri=constrain(server.arg("v").toInt(),0,255); FastLED.setBrightness(gBri); dirty=true; server.send(200,"text/plain","ok"); }
static void hSpd()   { gSpd=constrain(server.arg("v").toInt(),0,255); server.send(200,"text/plain","ok"); }
static void hFx()    { gFx=constrain(server.arg("id").toInt(),0,7); dirty=true; memset(heat,0,sizeof(heat)); server.send(200,"text/plain","ok"); }

// =====================================================
// SETUP
// =====================================================
void setup() {
    Serial.begin(115200); delay(500);
    Serial.println(F("\n=== RAMS LED Control ==="));
    initZones();

    FastLED.addLeds<WS2812B, 21, GRB>(leds[0], PIN_LEDS[0]);  // Ray 1
    FastLED.addLeds<WS2812B, 22, GRB>(leds[1], PIN_LEDS[1]);  // Ray 2
    FastLED.addLeds<WS2812B, 23, GRB>(leds[2], PIN_LEDS[2]);  // Ray 3
    FastLED.addLeds<WS2812B, 15, GRB>(leds[3], PIN_LEDS[3]);  // Ray 4
    FastLED.addLeds<WS2812B, 13, GRB>(leds[4], PIN_LEDS[4]);  // Ray 5
    FastLED.addLeds<WS2812B, 27, GRB>(leds[5], PIN_LEDS[5]);  // Ray 6
    FastLED.addLeds<WS2812B, 32, GRB>(leds[6], PIN_LEDS[6]);  // Ray 7
    FastLED.addLeds<WS2812B, 33, GRB>(leds[7], PIN_LEDS[7]);  // Ray 8
    FastLED.addLeds<WS2812B,  5, GRB>(leds[8], PIN_LEDS[8]);  // Inner circle
    FastLED.addLeds<WS2812B,  2, GRB>(leds[9], PIN_LEDS[9]);  // Outer circle

    FastLED.setBrightness(gBri);
    FastLED.clear(true);

    WiFi.softAP(AP_SSID, AP_PASS);
    Serial.print("IP: "); Serial.println(WiFi.softAPIP());

    server.on("/",          HTTP_GET,  hRoot);
    server.on("/api/state", HTTP_GET,  hState);
    server.on("/api/zones", HTTP_POST, hZones);
    server.on("/api/color", HTTP_POST, hColor);
    server.on("/api/bri",   HTTP_POST, hBri);
    server.on("/api/spd",   HTTP_POST, hSpd);
    server.on("/api/fx",    HTTP_POST, hFx);
    server.begin();
    Serial.println(F("http://192.168.4.1"));
}

// =====================================================
// LOOP
// =====================================================
void loop() {
    server.handleClient();
    if (gFx == 0) {
        fxSolid();
    } else {
        static uint32_t lastFrame = 0;
        uint32_t now = millis();
        if (now - lastFrame >= (1000 / FPS)) {
            lastFrame = now;
            switch (gFx) {
                case 1: fxPulse();   break;
                case 2: fxRainbow(); break;
                case 3: fxChase();   break;
                case 4: fxSparkle(); break;
                case 5: fxWave();    break;
                case 6: fxFire();    break;
                case 7: fxMeteor();  break;
            }
            FastLED.show();
        }
    }
    delay(1);
}
