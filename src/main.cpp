#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <OneWire.h>

#define PIN_1WIRE 4 // Пін D2 (GPIO4) на ESP8266
#define WAIT_HINT_MS 2000
#define READ_ATTEMPTS 6

OneWire ibutton(PIN_1WIRE);

enum Mode { MODE_READ, MODE_WRITE };
Mode currentMode = MODE_READ;

byte keyID[8];
byte targetID[8];
unsigned long lastWaitHintMs = 0;
uint8_t romFailStreak = 0;

void printModeStatus();
void processReadMode();
void processWriteMode();
bool readRomDirect(byte *buffer);
bool readKeyId(byte *buffer);
bool confirmPresence();
void handleSerialInput();
void printHexFormatted(const byte *arr);
void waitForKeyRemoval();
void printWaitingHint();
void printRomFailure(const byte *buffer);
bool readRomRaw(byte *buffer);
bool idsEqual(const byte *a, const byte *b);
void progWriteBit(bool oneBit);
void progWriteByte(byte value);
void writeKeyProtocol(const byte *new_id, uint8_t enableCmd, bool invert);
int8_t detectRw1990Type();
bool tryWriteAndVerify(const byte *new_id, byte *verify_id);

void setup() {
  // WiFi ламає мікросекундний таймінг 1-Wire на ESP8266
  WiFi.persistent(false);
  WiFi.mode(WIFI_OFF);
  WiFi.forceSleepBegin();
  delay(10);

  // ESP8266: після INPUT пін може лишитись OPEN_DRAIN — скинути в NORMAL
  pinMode(PIN_1WIRE, OUTPUT);
  digitalWrite(PIN_1WIRE, HIGH);

  Serial.begin(115200);
  delay(500);
  Serial.println("\n=============================================");
  Serial.println("   ESP8266 Touch Memory Smart Reader/Writer   ");
  Serial.println("=============================================");
  Serial.println("WiFi: OFF (для стабільного 1-Wire)");
  Serial.println("Команди:");
  Serial.println("  r                 - Увімкнути режим ЗЧИТУВАННЯ");
  Serial.println("  r: <HEX_ID>       - Записати вказаний ID на ключ");
  Serial.println("Приклад команди: r: 01 6C 04 5B 00 00 00 D0");
  Serial.println("=============================================\n");
  printModeStatus();
}

void loop() {
  handleSerialInput();

  if (!confirmPresence()) {
    romFailStreak = 0;
    printWaitingHint();
    delay(100);
    return;
  }

  // Контакт щойно з’явився — дати шині стабілізуватись
  delay(80);

  if (!readKeyId(keyID)) {
    romFailStreak++;
    if (romFailStreak == 1 || (romFailStreak % 5) == 0) {
      printRomFailure(keyID);
    }
    delay(250);
    return;
  }

  romFailStreak = 0;
  Serial.print("\n[+] Ключ розпізнано: ");
  printHexFormatted(keyID);
  Serial.println();

  if (currentMode == MODE_READ) {
    processReadMode();
  } else if (currentMode == MODE_WRITE) {
    processWriteMode();
  }

  waitForKeyRemoval();
  lastWaitHintMs = 0;
  printModeStatus();
}

bool confirmPresence() {
  // Два presence підряд — відсікає хибні спрацьовування на шумі
  if (!ibutton.reset()) return false;
  delayMicroseconds(200);
  return ibutton.reset() != 0;
}

void printWaitingHint() {
  unsigned long now = millis();
  if (now - lastWaitHintMs < WAIT_HINT_MS) return;
  lastWaitHintMs = now;

  if (currentMode == MODE_WRITE) {
    Serial.print("[...] Очікую ключ для ЗАПИСУ (presence немає). Ціль: ");
    printHexFormatted(targetID);
    Serial.println();
  } else {
    Serial.println("[...] Очікую ключ для ЗЧИТУВАННЯ (presence немає).");
  }
}

void printModeStatus() {
  if (currentMode == MODE_READ) {
    Serial.println("\n[РЕЖИМ]: ЗЧИТУВАННЯ. Прикладіть ключ...");
  } else {
    Serial.print("\n[РЕЖИМ]: ЗАПИС. Прикладіть заготовку RW1990. Ціль: ");
    printHexFormatted(targetID);
    Serial.println();
  }
  lastWaitHintMs = 0;
}

void printRomFailure(const byte *buffer) {
  Serial.println("\n[!] Presence є, але ROM невалідний.");
  Serial.print("    Сирі байти: ");
  printHexFormatted(buffer);
  Serial.print("  CRC calc=0x");
  byte crc = OneWire::crc8(buffer, 7);
  if (crc < 16) Serial.print("0");
  Serial.println(crc, HEX);

  bool allFf = true;
  bool allZero = true;
  for (uint8_t i = 0; i < 8; i++) {
    if (buffer[i] != 0xFF) allFf = false;
    if (buffer[i] != 0x00) allZero = false;
  }

  if (allFf) {
    Serial.println("    Діагноз: усі 0xFF — немає відповіді з шини (підтяжка/GND/контакт).");
  } else if (allZero) {
    Serial.println("    Діагноз: усі 0x00 — коротке замикання Data↔GND.");
  } else {
    Serial.println("    Діагноз: сміття/битий CRC — шум або слабкий pull-up (спробуй 2.2кΩ до 3.3/5V).");
  }
  Serial.print("    Спроба #");
  Serial.println(romFailStreak);
}

bool readRomRaw(byte *buffer) {
  if (!ibutton.reset()) {
    for (uint8_t i = 0; i < 8; i++) buffer[i] = 0xFF;
    return false;
  }
  ibutton.write(0x33);
  for (uint8_t i = 0; i < 8; i++) {
    buffer[i] = ibutton.read();
  }
  return true;
}

bool readKeyId(byte *buffer) {
  // Один ключ: READ ROM надійніший і коротший за search
  for (uint8_t i = 0; i < READ_ATTEMPTS; i++) {
    if (readRomDirect(buffer)) return true;
    delay(20);
  }

  ibutton.reset_search();
  for (uint8_t i = 0; i < 3; i++) {
    if (ibutton.search(buffer)) {
      if (OneWire::crc8(buffer, 7) == buffer[7]) return true;
    }
    ibutton.reset_search();
    delay(20);
  }

  readRomRaw(buffer); // сирі байти для діагностики
  return false;
}

void processReadMode() {
  Serial.println("---------------------------------------------");
  Serial.print("ROM-код ключа: ");
  printHexFormatted(keyID);
  Serial.println();

  Serial.print("Family Code:   0x");
  if (keyID[0] < 16) Serial.print("0");
  Serial.println(keyID[0], HEX);

  Serial.print("Модель:        ");
  if (keyID[0] == 0x01) Serial.println("DS1990A / RW1990 (Стандартний ключ)");
  else Serial.println("Інший пристрій 1-Wire");

  Serial.println("\n>>> Готова команда для копіювання цього ключа:");
  Serial.print("r: ");
  printHexFormatted(keyID);
  Serial.println();
  Serial.println("---------------------------------------------");
  Serial.println("Зніміть ключ зі зчитувача.");
}

bool readRomDirect(byte *buffer) {
  if (!readRomRaw(buffer)) return false;
  return (OneWire::crc8(buffer, 7) == buffer[7]);
}

void processWriteMode() {
  Serial.println("---------------------------------------------");
  Serial.println("[1/5] Зчитую поточний ID перед записом...");

  byte initialID[8];
  bool gotInitial = false;
  for (uint8_t i = 0; i < READ_ATTEMPTS; i++) {
    if (readRomDirect(initialID)) {
      gotInitial = true;
      break;
    }
    delay(20);
  }
  if (!gotInitial) {
    Serial.println("[ПОМИЛКА]: Ключ не відповідає перед початком запису.");
    return;
  }
  Serial.print("      Було: ");
  printHexFormatted(initialID);
  Serial.println();

  Serial.println("[2/5] Визначаю тип болванки...");
  int8_t keyType = detectRw1990Type();
  if (keyType == 1) Serial.println("      Детект: RW1990 V1 (0xD1, invert)");
  else if (keyType == 2) Serial.println("      Детект: RW1990 V2 (0x1D, no invert)");
  else if (keyType == 0) Serial.println("      Детект: невідомий — спробую V1, потім V2");
  else Serial.println("      Детект: ключ зник під час тесту");

  byte verifyID[8];
  bool success = false;
  const char *usedProto = "";

  // Порядок спроб залежно від детекту
  uint8_t cmds[3];
  bool inverts[3];
  const char *names[3];
  uint8_t nAttempts = 0;

  if (keyType == 2) {
    cmds[nAttempts] = 0x1D; inverts[nAttempts] = false; names[nAttempts++] = "V2";
    cmds[nAttempts] = 0xD1; inverts[nAttempts] = true;  names[nAttempts++] = "V1";
  } else if (keyType == 1) {
    cmds[nAttempts] = 0xD1; inverts[nAttempts] = true;  names[nAttempts++] = "V1";
    cmds[nAttempts] = 0x1D; inverts[nAttempts] = false; names[nAttempts++] = "V2";
  } else {
    cmds[nAttempts] = 0xD1; inverts[nAttempts] = true;  names[nAttempts++] = "V1";
    cmds[nAttempts] = 0x1D; inverts[nAttempts] = false; names[nAttempts++] = "V2";
    cmds[nAttempts] = 0xC1; inverts[nAttempts] = false; names[nAttempts++] = "TM01";
  }

  for (uint8_t a = 0; a < nAttempts; a++) {
    Serial.print("[3/5] Запис протоколом ");
    Serial.print(names[a]);
    Serial.println(" (тримайте ключ ~1 с)...");
    writeKeyProtocol(targetID, cmds[a], inverts[a]);

    Serial.println("[4/5] Верифікація...");
    if (tryWriteAndVerify(targetID, verifyID)) {
      success = true;
      usedProto = names[a];
      break;
    }
    Serial.print("      Після ");
    Serial.print(names[a]);
    Serial.print(": ");
    printHexFormatted(verifyID);
    Serial.println(" — не збіг, наступний протокол...");
  }

  if (success) {
    Serial.println("\n[УСПІХ!]: Ключ записано та верифіковано!");
    Serial.print("Протокол: ");
    Serial.println(usedProto);
    Serial.print("Новий ID: ");
    printHexFormatted(verifyID);
    Serial.println("\nПовернення в режим ЗЧИТУВАННЯ.");
    currentMode = MODE_READ;
  } else {
    Serial.println("\n[ПОМИЛКА ЗАПИСУ]: жоден протокол не змінив ID.");
    Serial.print("  Очікували: "); printHexFormatted(targetID); Serial.println();
    Serial.print("  Отримали:  "); printHexFormatted(verifyID); Serial.println();
    Serial.println("\n  --- РОЗШИФРОВКА ---");
    if (idsEqual(verifyID, initialID)) {
      Serial.println("  ID взагалі не змінився.");
      Serial.println("  1) Переставте pull-up 4.7кΩ з 3V3 на пін 5V (USB).");
      Serial.println("     Читання на 3.3V ок, запис EEPROM часто потребує 5V.");
      Serial.println("  2) Або поставте 2.2кΩ замість 4.7кΩ на 3V3.");
      Serial.println("  3) Якщо й так — болванка read-only / інший чип.");
    } else {
      Serial.println("  ID змінився частково — мало струму (поставте pull-up на 5V).");
    }
  }
  Serial.println("Зніміть ключ зі зчитувача.");
}

void handleSerialInput() {
  if (!Serial.available()) return;

  String input = Serial.readStringUntil('\n');
  input.trim();

  if (input.length() == 0) return;

  if (input.equalsIgnoreCase("r")) {
    currentMode = MODE_READ;
    printModeStatus();
    return;
  }

  if (input.startsWith("r:") || input.startsWith("R:")) {
    String payload = input.substring(2);
    payload.trim();

    if (payload.length() == 0) {
      Serial.println("\n[ПОМИЛКА ВАЛІДАЦІЇ]: Введено 'r:', але ID відсутній!");
      Serial.println("  -> Правильний формат: r: 01 6C 04 5B 00 00 00 D0");
      Serial.println("  -> Або без пробілів:   r: 016C045B000000D0");
      return;
    }

    String cleanHex = "";
    for (size_t i = 0; i < payload.length(); i++) {
      if (payload[i] != ' ' && payload[i] != '-') {
        cleanHex += payload[i];
      }
    }

    if (cleanHex.length() != 16) {
      Serial.print("\n[ПОМИЛКА ВАЛІДАЦІЇ]: Невірна довжина ID! Очікується 16 HEX символів (8 байт), але отримано: ");
      Serial.println(cleanHex.length());
      Serial.println("  -> Приклад: r: 01 6C 04 5B 00 00 00 D0");
      return;
    }

    byte parsedBytes[8];
    for (int i = 0; i < 8; i++) {
      String byteStr = cleanHex.substring(i * 2, i * 2 + 2);
      char *endPtr;
      long val = strtol(byteStr.c_str(), &endPtr, 16);
      if (*endPtr != '\0') {
        Serial.print("\n[ПОМИЛКА ВАЛІДАЦІЇ]: Символ '");
        Serial.print(byteStr);
        Serial.println("' не є коректним HEX значенням (допустимі: 0-9, A-F)!");
        return;
      }
      parsedBytes[i] = (byte)val;
    }

    byte calculatedCRC = OneWire::crc8(parsedBytes, 7);
    if (calculatedCRC != parsedBytes[7]) {
      Serial.println("\n[ПОМИЛКА ВАЛІДАЦІЇ]: Введений ID має некоректну контрольну суму (CRC)!");
      Serial.print("  -> Зчитаний останній байт CRC: 0x");
      if (parsedBytes[7] < 16) Serial.print("0");
      Serial.println(parsedBytes[7], HEX);
      Serial.print("  -> Очікуваний CRC за розрахунком: 0x");
      if (calculatedCRC < 16) Serial.print("0");
      Serial.println(calculatedCRC, HEX);
      Serial.println("  -> Перевірте правильність введеного коду.");
      return;
    }

    for (int i = 0; i < 8; i++) {
      targetID[i] = parsedBytes[i];
    }

    currentMode = MODE_WRITE;
    Serial.println("\n[OK] Команда прийнята, режим ЗАПИСУ активний.");
    printModeStatus();
    return;
  }

  Serial.print("\n[ПОМИЛКА ВАЛІДАЦІЇ]: Невідома команда '");
  Serial.print(input);
  Serial.println("'!");
  Serial.println("  -> Введіть 'r' для зчитування.");
  Serial.println("  -> Введіть 'r: <ID>' для запису коду.");
}

void printHexFormatted(const byte *arr) {
  for (uint8_t i = 0; i < 8; i++) {
    if (arr[i] < 16) Serial.print("0");
    Serial.print(arr[i], HEX);
    if (i < 7) Serial.print(" ");
  }
}

bool idsEqual(const byte *a, const byte *b) {
  for (uint8_t i = 0; i < 8; i++) {
    if (a[i] != b[i]) return false;
  }
  return true;
}

void progWriteBit(bool oneBit) {
  noInterrupts();
  pinMode(PIN_1WIRE, OUTPUT);
  digitalWrite(PIN_1WIRE, LOW);
  if (oneBit) {
    delayMicroseconds(10);
  } else {
    delayMicroseconds(60);
  }
  digitalWrite(PIN_1WIRE, HIGH);
  interrupts();
  delay(10);
}

void progWriteByte(byte value) {
  for (uint8_t i = 0; i < 8; i++) {
    progWriteBit(value & 0x01);
    value >>= 1;
  }
}

// Без Skip ROM — як iButtonTag (клони часто не розуміють 0xCC)
void writeKeyProtocol(const byte *new_id, uint8_t enableCmd, bool invert) {
  if (!ibutton.reset()) return;
  ibutton.write(enableCmd);
  progWriteBit(invert ? false : true);

  if (!ibutton.reset()) return;
  ibutton.write(0xD5);
  for (uint8_t i = 0; i < 8; i++) {
    progWriteByte(invert ? (byte)(~new_id[i]) : new_id[i]);
  }

  if (!ibutton.reset()) return;
  ibutton.write(enableCmd);
  progWriteBit(invert ? true : false);
}

int8_t detectRw1990Type() {
  if (!ibutton.reset()) return -1;
  ibutton.write(0xD1);
  progWriteBit(true);
  if (!ibutton.reset()) return -1;
  ibutton.write(0xB5);
  if (ibutton.read() == 0xFE) return 1;

  if (!ibutton.reset()) return -1;
  ibutton.write(0x1D);
  progWriteBit(true);
  if (!ibutton.reset()) return -1;
  ibutton.write(0x1E);
  if (ibutton.read() == 0xFE) {
    if (ibutton.reset()) {
      ibutton.write(0x1D);
      progWriteBit(false);
    }
    return 2;
  }
  return 0;
}

bool tryWriteAndVerify(const byte *new_id, byte *verify_id) {
  delay(150);
  bool gotVerify = false;
  for (uint8_t i = 0; i < READ_ATTEMPTS; i++) {
    if (readRomDirect(verify_id)) {
      gotVerify = true;
      break;
    }
    delay(30);
  }
  if (!gotVerify) {
    for (uint8_t i = 0; i < 8; i++) verify_id[i] = 0xFF;
    return false;
  }
  return idsEqual(verify_id, new_id);
}

void waitForKeyRemoval() {
  ibutton.reset_search();
  unsigned long lastMsg = 0;
  bool announced = false;

  while (ibutton.reset()) {
    handleSerialInput();
    unsigned long now = millis();
    if (!announced || now - lastMsg >= WAIT_HINT_MS) {
      Serial.println("[...] Ключ досі на шині — зніміть його, щоб продовжити.");
      lastMsg = now;
      announced = true;
    }
    delay(50);
  }

  if (announced) {
    Serial.println("[OK] Ключ знято.");
  }
  delay(150);
  ibutton.reset_search();
}
