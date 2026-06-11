#include <Preferences.h>          //Guarda datos en la memoria flash del ESP32 (no se borran al apagarlo)
#include <WiFi.h>                 // Permite conectar el ESP32 a redes Wi-Fi
#include <WiFiClientSecure.h>     // Permite conexiones seguras (SSL/TLS), necesarias para HiveMQ Cloud
#include <PubSubClient.h>         // Librería para el protocolo de mensajería MQTT
#include <DHT.h>                  // Librería para el sensor de temperatura y humedad ambiental
#include <LiquidCrystal_I2C.h>    // Librería para la pantalla LCD usando solo 2 cables (I2C)

// ── Credenciales Wi-Fi ────────────────────────────────────────────
const char* ssid = "FAMILIA MAMIAN";  // Nombre de la red Wi-Fi
const char* pass = "1061687243";      // Contraseña de la red Wi-Fi

// ── Credenciales del Servidor HiveMQ Cloud ─────────────────────────────
const char* mqtt_server = "55edde591479ead06990a3eac1f3f.s1.eu.";          // Dirección del broker
const int   mqtt_port   = 8883;                                            // Puerto seguro para MQTT
const char* mqtt_user   = "Inver";                                          // Usuario de HiveMQ
const char* mqtt_pass   = "Casaca2";                                          // Contraseña de HiveMQ
const char* client_id   = "ESP32_Invernadero";                                 // Identificador único del dispositivo

// ── Inicialización de la Pantalla LCD I2C ───────────────────────────────────
// Dirección 0x27, pantalla de 16 columnas y 2 filas
LiquidCrystal_I2C lcd(0x27, 16, 2);

// ── Configuración de Sensores ──────────────────────────────────────────
#define DHT_PIN  4                // El sensor DHT22 está conectado al pin GPIO 4
#define DHTTYPE  DHT22            // Definimos que el modelo es un DHT22
DHT dht(DHT_PIN, DHTTYPE);        // Creamos el objeto del sensor DHT
#define SOIL_PIN 34               // El sensor de humedad de suelo (analógico) va al pin GPIO 34

// ── Configuración de Actuadores ────────────────────────
#define BOMBA       26            // Pin para controlar el riego
#define VENTILADOR  27            // Pin para enfriar el invernadero
#define CALEFACCION 25            // Pin para calentar el invernadero

// ── Rangos de Control y Umbrales ─────────────────────────────────
// Temperatura
#define TEMP_MIN          14     // Si baja de 19°C, se activa la calefacción
#define TEMP_MAX          25     // Si sube de 24°C, se activa el ventilador
#define TEMP_HISTERESIS    1     // Margen de error para evitar que los aparatos prendan/apaguen loco

// Humedad del Suelo
#define SOIL_MIN          40     // Si el suelo tiene menos del 50%, enciende la bomba
#define SOIL_HISTERESIS   10     // Apaga la bomba cuando supere el (SOIL_MIN + HISTERESIS), es decir, 60%

// ── Contadores de Activación ────────────────────────────────────────
//unsigned int contadorVentilador  = 0;          // Cuenta cuántas veces prendió el ventilador
//unsigned int contadorCalefaccion = 0;          // Cuenta cuántas veces prendió la calefacción
//unsigned int contadorBomba       = 0;          // Cuenta cuántas veces prendió la bomba

// Variables para detectar el "flanco de subida" (saber exactamente cuándo cambian de OFF a ON)
bool estadoAnteriorVentilador  = false;
bool estadoAnteriorCalefaccion = false;
bool estadoAnteriorBomba       = false;

// Variables de estado actual de los actuadores
bool estadoBomba = false; 
bool estadoVentilador  = false;
bool estadoCalefaccion = false;

// ── Temporizadores (Evitan el uso de 'delay' que traba el código) ──────────────
unsigned long tiempoAnterior = 0;           // Para refrescar la pantalla LCD y el Serial
unsigned long tiempoMQTT     = 0;           // Para los envíos de datos a la nube
const unsigned long intervalo     = 2000;   // 2 segundos
const unsigned long intervaloMQTT = 3000;   // 3 segundos

// ── Clases de Control Interno ──────────────────────────────────────────
Preferences prefs;                     // Objeto para manejar la memoria no volátil
WiFiClientSecure espClient;            // Cliente Wi-Fi con soporte de seguridad SSL
PubSubClient client(espClient);        // Cliente MQTT asociado al cliente Wi-Fi seguro


// TOPICS MQTT (Rutas que se deben colocar en la ppa movil para la lectura de datos)
// ════════════════════════════════════════════════════════
// Canales de publicación (El ESP32 envía datos aquí)
const char* TOPIC_TEMP       = "invernadero/sensores/temperatura";
const char* TOPIC_HUM_AIRE   = "invernadero/sensores/humedad_aire";
const char* TOPIC_HUM_SUELO  = "invernadero/sensores/humedad_suelo";

const char* TOPIC_EST_BOMBA  = "invernadero/actuadores/bomba/estado";
const char* TOPIC_EST_VENT   = "invernadero/actuadores/ventilador/estado";
const char* TOPIC_EST_CALEF  = "invernadero/actuadores/calefaccion/estado";

const char* TOPIC_CONT_BOMBA = "invernadero/contadores/bomba";
const char* TOPIC_CONT_VENT  = "invernadero/contadores/ventilador";
const char* TOPIC_CONT_CALEF = "invernadero/contadores/calefaccion";

// Canales de suscripción (El ESP32 escucha órdenes desde aquí)
const char* TOPIC_SET_BOMBA  = "invernadero/actuadores/bomba/set";
const char* TOPIC_SET_VENT   = "invernadero/actuadores/ventilador/set";
const char* TOPIC_SET_CALEF  = "invernadero/actuadores/calefaccion/set";
// ════════════════════════════════════════════════════════

int getHumedadIdeal(float temp) {
  if (temp < 16) return 75;                  // Si hace frío (<16°C), lo ideal es 75%
  else if (temp < 18) return 70;             // Entre 16°C y 18°C, ideal 70%
  else if (temp < 20) return 65;             // ... y así sucesivamente
  else if (temp < 22) return 60;
  else if (temp < 24) return 55;
  else return 50;                            // Si hace calor (>24°C), lo ideal es 50%
}

void callback(char* topic, byte* payload, unsigned int length) {
  String msg = "";
  // Convierte los bytes recibidos en una cadena de texto (String)
  for (int i = 0; i < length; i++) msg += (char)payload[i];
  msg.trim();     // Elimina espacios vacíos al inicio o final del mensaje

  String t = String(topic);   // Convierte el tópico a String para compararlo fácil

// Si llega una orden para la BOMBA
  if (t == TOPIC_SET_BOMBA) {
    if (msg == "ON")  digitalWrite(BOMBA, HIGH);
    if (msg == "OFF") digitalWrite(BOMBA, LOW);
  }
  // Si llega una orden para el VENTILADOR
  else if (t == TOPIC_SET_VENT) {
    if (msg == "ON")  digitalWrite(VENTILADOR, HIGH);
    if (msg == "OFF") digitalWrite(VENTILADOR, LOW);
  }
  // Si llega una orden para la CALEFACCIÓN
  else if (t == TOPIC_SET_CALEF) {
    if (msg == "ON")  digitalWrite(CALEFACCION, HIGH);
    if (msg == "OFF") digitalWrite(CALEFACCION, LOW);
  }
}

void conectarWiFi() {
  Serial.print("Conectando Wi-Fi");
  WiFi.begin(ssid, pass);                  // Inicia el intento de conexión
  while (WiFi.status() != WL_CONNECTED) {  // Mientras no esté conectado...
    delay(500); Serial.print(".");         // Imprime puntos en el monitor serial como indicador visual
  }

  // Al conectar exitosamente, muestra la IP asignada
  Serial.println("\nWi-Fi OK: " + WiFi.localIP().toString());   
}

void conectarMQTT() {
  while (!client.connected()) {    // Mientras el cliente esté desconectado...
    Serial.print("Conectando MQTT...");
    // Intenta conectar usando el ID de cliente, usuario y contraseña
    if (client.connect(client_id, mqtt_user, mqtt_pass)) {
      Serial.println(" OK");

       // Al conectar con éxito, nos suscribimos a los canales de control
      client.subscribe(TOPIC_SET_BOMBA);
      client.subscribe(TOPIC_SET_VENT);
      client.subscribe(TOPIC_SET_CALEF);
    } else {
      // Si falla, muestra el código de error y espera 3 segundos antes de reintentar
      Serial.print(" Error: "); Serial.println(client.state());
      delay(3000);
    }
  }
}

void publicarMQTT(float temp, float humAire, int suelo,
                  bool bomba, bool vent, bool calef) {
// Publica datos de sensores (convirtiendo los números flotantes/enteros a texto .c_str())
  client.publish(TOPIC_TEMP,      String(temp, 1).c_str());       // Con 1 decimal
  client.publish(TOPIC_HUM_AIRE,  String(humAire, 1).c_str());    // Con 1 decimal
  client.publish(TOPIC_HUM_SUELO, String(suelo).c_str());

// Publica estados binarios transformándolos en "ON" u "OFF" (operador ternario)
  client.publish(TOPIC_EST_BOMBA, bomba  ? "ON" : "OFF");
  client.publish(TOPIC_EST_VENT,  vent   ? "ON" : "OFF");
  client.publish(TOPIC_EST_CALEF, calef  ? "ON" : "OFF");

// Publica el valor actual de los contadores guardados
  client.publish(TOPIC_CONT_BOMBA, String(contadorBomba).c_str());
  client.publish(TOPIC_CONT_VENT,  String(contadorVentilador).c_str());
  client.publish(TOPIC_CONT_CALEF, String(contadorCalefaccion).c_str());
}

// ─────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);  // Inicia la comunicación serie a alta velocidad
  lcd.init();            // Arranca la pantalla LCD
  lcd.backlight();       // Enciende la luz de fondo de la LCD
  dht.begin();           // Inicia el sensor de temperatura DHT22

// Abre el espacio de memoria "invernadero" en modo lectura/escritura (false)

  prefs.begin("invernadero", false);
  // Recupera los valores de los contadores guardados previamente. Si no existen, devuelve 0.
  contadorVentilador  = prefs.getUInt("vent",  0);
  contadorCalefaccion = prefs.getUInt("calef", 0);
  contadorBomba       = prefs.getUInt("bomba", 0);

// Configura los pines de los actuadores como SALIDAS digitales
  pinMode(BOMBA,       OUTPUT);
  pinMode(VENTILADOR,  OUTPUT);
  pinMode(CALEFACCION, OUTPUT);

  // Apaga todos los actuadores al arrancar por seguridad (estado LOW)
  digitalWrite(BOMBA,       LOW);
  digitalWrite(VENTILADOR,  LOW);
  digitalWrite(CALEFACCION, LOW);

// Indica al cliente TLS que no verifique el certificado raíz (necesario para conectar rápido a HiveMQ Cloud) para saldar la verificacion de TLS
  espClient.setInsecure();
  conectarWiFi();                            // Conecta a la red local
  client.setServer(mqtt_server, mqtt_port);  // Configura el broker MQTT
  client.setCallback(callback);              // Asigna la función receptora de mensajes
  conectarMQTT();                            // Conecta a la nube MQTT
}

// ─────────────────────────────────────────────────────
void loop() {
  // Verificación constante de conexiones
  if (!client.connected()) conectarMQTT();  // Si se cae el MQTT, lo reconecta
  client.loop();                           // Mantiene viva la conexión y procesa mensajes entrantes de MQTT

// ── Lectura de Sensores ───────────────────────────────────────────
  float temp      = dht.readTemperature(); // Lee la temperatura ambiental
  float humAire   = dht.readHumidity();    // Lee la humedad ambiental
 
//ELIMINA RUIDO DEL SENSOR DE HUMEDAD DE SUELO
long suma = 0;

// Toma 10 muestras seguidas espaciadas por 5 milisegundos para promediar
for (int i = 0; i < 10; i++) {
    suma += analogRead(SOIL_PIN);
    delay(5);
}

int soilRaw = suma / 10;   // Promedio matemático del valor (0 a 4095)

// Convierte el valor crudo analógico (4095 = seco, 0 = agua total) a porcentaje (0% a 100%)
// 'constrain' asegura que el resultado jamás se salga del rango 0-100%

  int soilPercent = constrain(map(soilRaw, 4095, 0, 0, 100), 0, 100);
// Comprueba si el sensor DHT22 está desconectado o dañado (devuelve NaN - Not a Number)
  if (isnan(temp) || isnan(humAire)) {
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("Error sensor DHT");  // Alerta en pantalla
    delay(2000);                // Reinicia el bucle 'loop' de inmediato, saltándose el control para proteger las plantas

    return;
  }
// Obtiene el valor de referencia óptimo para la humedad ambiental según la temperatura
  int humIdeal = getHumedadIdeal(temp);

// ── CONTROL AUTOMÁTICO CON HISTÉRESIS ───────────────────────────
 // ── Control calefacción:
  // Si está apagada y hace mucho frío (<= 14°C), se prende.

if (!estadoCalefaccion && temp <= TEMP_MIN) {
    estadoCalefaccion = true;
}
// Si está prendida, no se apaga exactamente a los en el rango de referencia estipulado si no que sube deacuerdo al histeresis para estabilizar.
else if (estadoCalefaccion &&
         temp >= (TEMP_MIN + TEMP_HISTERESIS)) {
    estadoCalefaccion = false;
}

// ── Control ventilador
// Si está apagado y hace calor mayor al rango estipulado, se prende.

if (!estadoVentilador && temp >= TEMP_MAX) {
    estadoVentilador = true;
}

// Si está prendido, no se apaga al alcanzar el limite deseado si no que baja deacuerdo al histeresis
else if (estadoVentilador &&
         temp <= (TEMP_MAX - TEMP_HISTERESIS)) {
    estadoVentilador = false;
}

// Medida de seguridad física: Nunca permitir calefacción y ventilador encendidos a la vez

if (estadoCalefaccion) {
    estadoVentilador = false;
}

if (estadoVentilador) {
    estadoCalefaccion = false;
}

// Escribe los resultados lógicos directamente en los pines físicos de salida
digitalWrite(CALEFACCION, estadoCalefaccion);
digitalWrite(VENTILADOR, estadoVentilador);

// Variables auxiliares para los textos de la LCD
bool necesitaCalentar = estadoCalefaccion;
bool necesitaEnfriar  = estadoVentilador;


// ── Control de riego (Bomba de agua):
  // Si la bomba está apagada y el suelo se secó (<= 40%), se activa.

if (!estadoBomba && soilPercent <= SOIL_MIN) {
    estadoBomba = true;
}
 // Se apaga únicamente cuando el suelo esté bien húmedo (>= valor estipulado + histerisis asignado = apaga actuador).
else if (estadoBomba &&
         soilPercent >= (SOIL_MIN + SOIL_HISTERESIS)) {
    estadoBomba = false;
}
// Activa o desactiva la bomba físicamente
digitalWrite(BOMBA, estadoBomba ? HIGH : LOW);

bool bombaEncendida = estadoBomba;  // Sincroniza la variable

// ── LEER ESTADOS REALES DESPUÉS DE ACTUAR ──────────────────────
// Hacemos una lectura digital directa del pin para estar 100% seguros de su estado eléctrico
  bool estadoVent  = digitalRead(VENTILADOR);
  bool estadoCalef = digitalRead(CALEFACCION);


  // ── CONTROL DE CONTADORES DE ACTIVACIÓN ─────────────────────────
  // ¿Cómo funciona? Si el estado actual es ON (true) y el anterior era OFF (false), significa
  // que el aparato ACABA DE ENCENDER en este preciso instante.
  
  // Contador ventilador
  if (estadoVent  && !estadoAnteriorVentilador)  { contadorVentilador++;  prefs.putUInt("vent",  contadorVentilador); }// Guarda permanentemente el nuevo valor en la flash
 // Contador calefacción
  if (estadoCalef && !estadoAnteriorCalefaccion) { contadorCalefaccion++; prefs.putUInt("calef", contadorCalefaccion); } // Guarda permanentemente
  // Contador bomba de agua
  if (bombaEncendida && !estadoAnteriorBomba)    { contadorBomba++;       prefs.putUInt("bomba", contadorBomba); }  // Guarda permanentemente

 // Actualiza los estados anteriores para el próximo ciclo del bucle loop
  estadoAnteriorVentilador  = estadoVent;
  estadoAnteriorCalefaccion = estadoCalef;
  estadoAnteriorBomba       = bombaEncendida;

 // ── PUBLICACIÓN MQTT NO BLOQUEANTE (Cada 3 segundos) 

  if (millis() - tiempoMQTT >= intervaloMQTT) {
    tiempoMQTT = millis(); // Resetea el cronómetro del MQTT
    publicarMQTT(temp, humAire, soilPercent,
                 bombaEncendida, estadoVent, estadoCalef);
  }

// ACTUALIZACIÓN DE PANTALLA LCD Y MONITOR SERIAL (Cada 2 segundos) 

  if (millis() - tiempoAnterior >= intervalo) {
    tiempoAnterior = millis(); // Resetea el cronómetro de la LCD


// Imprimir en Pantalla LCD
        lcd.clear();   // Borra el contenido viejo de la pantalla

// Fila 1: Muestra Temperatura y Humedad del aire vs la Humedad Ideal calculada
    lcd.setCursor(0, 0);   // Columna 0, Fila 0
    lcd.print("T:"); lcd.print((int)temp);
    lcd.print("C H:"); lcd.print((int)humAire);
   // lcd.print("/"); lcd.print(humIdeal);

// Fila 2: Muestra Humedad de Suelo y el estado de Climatización actual
    lcd.setCursor(0, 1);         // Columna 0, Fila 1
    lcd.print("S:"); lcd.print(soilPercent); lcd.print("% ");
    if (necesitaCalentar)     lcd.print("HEAT");  // Invernadero calentando
    else if (necesitaEnfriar) lcd.print("COOL");  // Invernadero enfriando
    else                      lcd.print("OK  ");  // Temperatura perfecta

// ── Imprimir en el Monitor Serial de la Computadora (Depuración)
    Serial.print("Temp:"); Serial.print(temp);
    Serial.print(",Suelo:"); Serial.print(soilPercent);
    Serial.print(",Hum:"); Serial.print(humAire);
    Serial.print(",Bomba:"); Serial.print(bombaEncendida ? "ON" : "OFF");
    Serial.print(",Vent:");  Serial.print(estadoVent     ? "ON" : "OFF");
    Serial.print(",Calef:"); Serial.print(estadoCalef    ? "ON" : "OFF");
    Serial.println();
  }
}
