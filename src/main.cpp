#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <OneWire.h>

#define PIN_1WIRE 4 // Пін D2 (GPIO4) на ESP8266
#define WAIT_HINT_MS 2000
#define READ_ATTEMPTS 12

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
bool isAllFf(const byte *buffer);
bool romCrcOk(const byte *buffer);
bool fixSingleBitRom(byte *buffer);
void busRelease();
void progWriteBit(bool oneBit);
void progWriteByte(byte value);
void writeByteSwift(byte data);
void writeKeyProtocol(const byte *new_id, uint8_t enableCmd, bool invert);
void writeKeySwiftGeek(const byte *new_id);
int8_t detectRw1990Type();
bool recoverAndReadRom(byte *verify_id);
bool tryWriteAndVerify(const byte *new_id, byte *verify_id);
bool readRomAllowBadCrc(byte *buffer);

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
  Serial.println("  Touch Memory Copy — TM08 / RW1990.1");
  Serial.println("=============================================");
  Serial.println("WiFi: OFF (для стабільного 1-Wire)");
  Serial.println("Підтяжка: 2.2–4.7кΩ Data→3V3 (читання). Для запису можна →VU,");
  Serial.println("  але тоді бажано ~220Ω послідовно в лінії Data до ESP.");
  Serial.println("Команди:");
  Serial.println("  r                 - Увімкнути режим ЗЧИТУВАННЯ");
  Serial.println("  r: <HEX_ID>       - Записати ID на болванку TM08/RW1990");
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

  // В режимі ЗАПИСУ ігноруємо помилки CRC поточного ключа і одразу шиємо
  if (currentMode == MODE_WRITE) {
    processWriteMode();
    waitForKeyRemoval();
    lastWaitHintMs = 0;
    printModeStatus();
    return;
  }

  // Режим ЗЧИТУВАННЯ — вимагає валідного CRC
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

  processReadMode();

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
    Serial.print("\n[РЕЖИМ]: ЗАПИС. Прикладіть болванку TM08/RW1990. Ціль: ");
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
  Serial.print(crc, HEX);
  Serial.print("  у ключі=0x");
  if (buffer[7] < 16) Serial.print("0");
  Serial.println(buffer[7], HEX);

  bool allFf = true;
  bool allZero = true;
  for (uint8_t i = 0; i < 8; i++) {
    if (buffer[i] != 0xFF) allFf = false;
    if (buffer[i] != 0x00) allZero = false;
  }

  if (allFf) {
    Serial.println("    Діагноз: усі 0xFF — немає відповіді (підтяжка/GND/контакт).");
  } else if (allZero) {
    Serial.println("    Діагноз: усі 0x00 — коротке Data↔GND.");
  } else {
    Serial.println("    Діагноз: 1-бітові помилки читання (шум на шині).");
    Serial.println("    Якщо pull-up на VU(5V) прямо в D2 — перестав на 3V3,");
    Serial.println("    або залиш VU, але додай ~220Ω між D2 і Data зчитувача.");
  }
  Serial.print("    Спроба #");
  Serial.println(romFailStreak);
}

bool romCrcOk(const byte *buffer) {
  return OneWire::crc8(buffer, 7) == buffer[7];
}

// Відновлення після типової 1-бітової помилки читання (напр. 0x99→0xB9)
bool fixSingleBitRom(byte *buffer) {
  if (romCrcOk(buffer)) return true;

  for (uint8_t bi = 0; bi < 8; bi++) {
    for (uint8_t bit = 0; bit < 8; bit++) {
      buffer[bi] ^= (1 << bit);
      if (romCrcOk(buffer)) return true;
      buffer[bi] ^= (1 << bit);
    }
  }
  return false;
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

bool readRomDirect(byte *buffer) {
  if (!readRomRaw(buffer)) return false;
  if (romCrcOk(buffer)) return true;
  return fixSingleBitRom(buffer);
}

bool readKeyId(byte *buffer) {
  byte prev[8];
  bool hasPrev = false;

  // Потрібні два однакові валідні зчитування підряд
  for (uint8_t i = 0; i < READ_ATTEMPTS; i++) {
    byte tmp[8];
    if (readRomDirect(tmp)) {
      if (hasPrev && idsEqual(prev, tmp)) {
        for (uint8_t j = 0; j < 8; j++) buffer[j] = tmp[j];
        return true;
      }
      for (uint8_t j = 0; j < 8; j++) prev[j] = tmp[j];
      hasPrev = true;
    } else {
      hasPrev = false;
    }
    delay(15);
  }

  ibutton.reset_search();
  hasPrev = false;
  for (uint8_t i = 0; i < 5; i++) {
    byte tmp[8];
    if (ibutton.search(tmp) && (romCrcOk(tmp) || fixSingleBitRom(tmp))) {
      if (hasPrev && idsEqual(prev, tmp)) {
        for (uint8_t j = 0; j < 8; j++) buffer[j] = tmp[j];
        return true;
      }
      for (uint8_t j = 0; j < 8; j++) prev[j] = tmp[j];
      hasPrev = true;
    } else {
      hasPrev = false;
    }
    ibutton.reset_search();
    delay(15);
  }

  readRomRaw(buffer);
  fixSingleBitRom(buffer); // для діагностики / якщо майже ок
  return romCrcOk(buffer);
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

void processWriteMode() {
  Serial.println("---------------------------------------------");
  Serial.println("[1/5] Зчитую поточний ID перед записом...");

  byte initialID[8];
  bool gotInitial = false;
  for (uint8_t i = 0; i < READ_ATTEMPTS; i++) {
    if (readRomAllowBadCrc(initialID)) {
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
  if (!romCrcOk(initialID)) Serial.print(" (бітий CRC — буде виправлено при записі)");
  Serial.println();

  Serial.println("[2/5] Визначаю тип болванки...");
  int8_t keyType = detectRw1990Type();
  busRelease();
  delay(100);

  // Після детекту перевіряємо зв'язок без суворої вимоги до CRC
  if (!readRomAllowBadCrc(initialID)) {
    Serial.println("      Після детекту шина мовчить — зніміть/прикладіть ключ...");
    if (!recoverAndReadRom(initialID)) {
      Serial.println("[ПОМИЛКА]: Не вдалося відновити зв’язок перед записом.");
      return;
    }
  }

  if (keyType == 1) Serial.println("      Детект: TM08 / RW1990.1 (0xD1, invert)");
  else if (keyType == 2) Serial.println("      Детект: RW1990 V2 (0x1D, no invert)");
  else if (keyType == 0) Serial.println("      Детект: невідомий — спробую TM08/V1, потім V2");
  else Serial.println("      Детект: ключ зник під час тесту");

  byte verifyID[8];
  bool success = false;
  const char *usedProto = "";

  Serial.println("[3/5] Запис протоколом SwiftGeek/MagicLegend (gist)...");
  writeKeySwiftGeek(targetID);
  Serial.println("[4/5] Верифікація / відновлення шини...");
  if (tryWriteAndVerify(targetID, verifyID)) {
    success = true;
    usedProto = "SwiftGeek";
  } else {
    Serial.print("      Після SwiftGeek: ");
    printHexFormatted(verifyID);
    Serial.println();

    if (!isAllFf(verifyID)) {
      uint8_t cmds[3];
      bool inverts[3];
      const char *names[3];
      uint8_t nAttempts = 0;

      if (keyType == 2) {
        cmds[nAttempts] = 0x1D; inverts[nAttempts] = false; names[nAttempts++] = "V2";
        cmds[nAttempts] = 0xD1; inverts[nAttempts] = true;  names[nAttempts++] = "TM08/V1";
      } else if (keyType == 1) {
        cmds[nAttempts] = 0xD1; inverts[nAttempts] = true;  names[nAttempts++] = "TM08/V1";
        cmds[nAttempts] = 0x1D; inverts[nAttempts] = false; names[nAttempts++] = "V2";
      } else {
        cmds[nAttempts] = 0xD1; inverts[nAttempts] = true;  names[nAttempts++] = "TM08/V1";
        cmds[nAttempts] = 0x1D; inverts[nAttempts] = false; names[nAttempts++] = "V2";
        cmds[nAttempts] = 0xC1; inverts[nAttempts] = false; names[nAttempts++] = "TM01";
      }

      for (uint8_t a = 0; a < nAttempts; a++) {
        Serial.print("[3/5] Запис протоколом ");
        Serial.print(names[a]);
        Serial.println("...");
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
        Serial.println();
        if (isAllFf(verifyID)) break;
      }
    } else {
      Serial.println("      Шина мовчить після запису — інші протоколи пропущено.");
    }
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
    Serial.println("\n[ПОМИЛКА ЗАПИСУ]");
    Serial.print("  Очікували: "); printHexFormatted(targetID); Serial.println();
    Serial.print("  Отримали:  "); printHexFormatted(verifyID); Serial.println();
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
      Serial.println("  -> Або без розділювачів: r: 016C045B000000D0");
      return;
    }

    // Резервуємо пам'ять під 16 символів, щоб уникнути реалокацій та фрагментації Heap
    String cleanHex = "";
    cleanHex.reserve(16);

    // Ігноруємо поширені розділювачі: пробіли, тире, двокрапки та коми
    for (size_t i = 0; i < payload.length(); i++) {
      char c = payload[i];
      if (c != ' ' && c != '-' && c != ':' && c != ',') {
        cleanHex += c;
      }
    }

    if (cleanHex.length() != 16) {
      Serial.print("\n[ПОМИЛКА ВАЛІДАЦІЇ]: Невірна довжина ID! Очікується 16 HEX символів (8 байт), але отримано: ");
      Serial.println(cleanHex.length());
      Serial.println("  -> Приклад: r: 01:6C:04:5B:00:00:00:D0 або r: 01 6C 04 5B 00 00 00 D0");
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

bool isAllFf(const byte *buffer) {
  for (uint8_t i = 0; i < 8; i++) {
    if (buffer[i] != 0xFF) return false;
  }
  return true;
}

void busRelease() {
  pinMode(PIN_1WIRE, INPUT);
  digitalWrite(PIN_1WIRE, INPUT); // на ESP: підготовка до INPUT_PULLUP за потреби
}

void progWriteBit(bool oneBit) {
  noInterrupts();
  pinMode(PIN_1WIRE, OUTPUT);
  digitalWrite(PIN_1WIRE, LOW);
  if (oneBit) {
    delayMicroseconds(6);
  } else {
    delayMicroseconds(60);
  }
  digitalWrite(PIN_1WIRE, HIGH);
  interrupts();
  delay(10);
  busRelease();
}

void progWriteByte(byte value) {
  for (uint8_t i = 0; i < 8; i++) {
    progWriteBit(value & 0x01);
    value >>= 1;
  }
  delay(5);
}

// Точна копія writeByte з gist MagicLegend / swiftgeek:
// bit1 = long 60us, bit0 = короткий low; байти БЕЗ ~; відпускання в INPUT (open-drain)
void writeByteSwift(byte data) {
  for (uint8_t data_bit = 0; data_bit < 8; data_bit++) {
    if (data & 1) {
      digitalWrite(PIN_1WIRE, LOW);
      pinMode(PIN_1WIRE, OUTPUT);
      delayMicroseconds(60);
      pinMode(PIN_1WIRE, INPUT);
      digitalWrite(PIN_1WIRE, HIGH);
      delay(10);
    } else {
      digitalWrite(PIN_1WIRE, LOW);
      pinMode(PIN_1WIRE, OUTPUT);
      pinMode(PIN_1WIRE, INPUT);
      digitalWrite(PIN_1WIRE, HIGH);
      delay(10);
    }
    data >>= 1;
  }
}

// https://gist.github.com/swiftgeek/0ccfb7f87918b56b2259 (коментар MagicLegend — підтверджено робочим)
void writeKeySwiftGeek(const byte *new_id) {
  // unlock: 0xD1 + «logical 0» як long 60us pulse
  ibutton.skip();
  ibutton.reset();
  ibutton.write(0xD1);
  digitalWrite(PIN_1WIRE, LOW);
  pinMode(PIN_1WIRE, OUTPUT);
  delayMicroseconds(60);
  pinMode(PIN_1WIRE, INPUT);
  digitalWrite(PIN_1WIRE, HIGH);
  delay(10);

  // write ROM
  ibutton.skip();
  ibutton.reset();
  ibutton.write(0xD5);
  for (uint8_t x = 0; x < 8; x++) {
    writeByteSwift(new_id[x]);
  }

  // lock: 0xD1 + short pulse (~logical 1)
  ibutton.reset();
  ibutton.write(0xD1);
  digitalWrite(PIN_1WIRE, LOW);
  pinMode(PIN_1WIRE, OUTPUT);
  delayMicroseconds(10);
  pinMode(PIN_1WIRE, INPUT);
  digitalWrite(PIN_1WIRE, HIGH);
  delay(10);
  busRelease();
}

void flagBit(bool oneBit) {
  ibutton.write_bit(oneBit ? 1 : 0);
  delay(10);
  busRelease();
}

void writeKeyProtocol(const byte *new_id, uint8_t enableCmd, bool invert) {
  busRelease();
  if (!ibutton.reset()) return;
  ibutton.write(enableCmd);
  flagBit(invert ? false : true);

  if (!ibutton.reset()) return;
  ibutton.write(0xD5);
  for (uint8_t i = 0; i < 8; i++) {
    progWriteByte(invert ? (byte)(~new_id[i]) : new_id[i]);
  }

  if (!ibutton.reset()) return;
  ibutton.write(enableCmd);
  flagBit(invert ? true : false);
  busRelease();
}

int8_t detectRw1990Type() {
  busRelease();
  if (!ibutton.reset()) return -1;
  ibutton.write(0xD1);
  flagBit(true);
  if (!ibutton.reset()) return -1;
  ibutton.write(0xB5);
  byte r = ibutton.read();
  busRelease();
  if (r == 0xFE) return 1;

  if (!ibutton.reset()) return -1;
  ibutton.write(0x1D);
  flagBit(true);
  if (!ibutton.reset()) return -1;
  ibutton.write(0x1E);
  r = ibutton.read();
  if (r == 0xFE) {
    if (ibutton.reset()) {
      ibutton.write(0x1D);
      flagBit(false);
    }
    busRelease();
    return 2;
  }
  busRelease();
  return 0;
}

bool recoverAndReadRom(byte *verify_id) {
  busRelease();
  delay(200);

  for (uint8_t i = 0; i < 15; i++) {
    if (readRomDirect(verify_id)) return true;
    delay(40);
  }

  Serial.println("      Немає відповіді. Зніміть ключ зі зчитувача...");
  unsigned long t0 = millis();
  while (ibutton.reset() && (millis() - t0) < 20000UL) {
    handleSerialInput();
    delay(50);
  }
  busRelease();
  delay(200);

  Serial.println("      Прикладіть ТОЙ САМИЙ ключ для перевірки ID...");
  t0 = millis();
  while (!ibutton.reset() && (millis() - t0) < 20000UL) {
    handleSerialInput();
    delay(50);
  }
  delay(120);

  for (uint8_t i = 0; i < 20; i++) {
    if (readRomDirect(verify_id)) return true;
    delay(40);
  }

  for (uint8_t i = 0; i < 8; i++) verify_id[i] = 0xFF;
  return false;
}

bool tryWriteAndVerify(const byte *new_id, byte *verify_id) {
  delay(300);
  busRelease();

  for (uint8_t i = 0; i < READ_ATTEMPTS; i++) {
    if (readRomDirect(verify_id)) {
      return idsEqual(verify_id, new_id);
    }
    delay(40);
  }

  // Ключ часто «відвисає» лише після зняття живлення з 1-Wire
  if (!recoverAndReadRom(verify_id)) return false;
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

// Дозволяє зчитати ключ навіть із пошкодженим CRC для подальшого перезапису
bool readRomAllowBadCrc(byte *buffer) {
  if (readRomDirect(buffer)) return true;
  // Якщо CRC не збігається, але ключ віддав байти (не 0xFF)
  if (readRomRaw(buffer) && !isAllFf(buffer)) {
    return true;
  }
  return false;
}