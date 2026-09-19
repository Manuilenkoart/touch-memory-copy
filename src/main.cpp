#include <Arduino.h>

#include <OneWire.h>

#define PIN_1WIRE 4 // Пін D2 (GPIO4) на ESP8266

OneWire ibutton(PIN_1WIRE);

enum Mode { MODE_READ, MODE_WRITE };
Mode currentMode = MODE_READ;

byte keyID[8];
byte targetID[8];

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=============================================");
  Serial.println("   ESP8266 Touch Memory Smart Reader/Writer   ");
  Serial.println("=============================================");
  Serial.println("Команди:");
  Serial.println("  r                 - Увімкнути режим ЗЧИТУВАННЯ");
  Serial.println("  r: <HEX_ID>       - Записати вказаний ID на ключ");
  Serial.println("Приклад команди: r: 01 6C 04 5B 00 00 00 D0");
  Serial.println("=============================================\n");
  printModeStatus();
}

void loop() {
  handleSerialInput();

  // Пошук ключа на зчитувачі
  if (!ibutton.search(keyID)) {
    ibutton.reset_search();
    delay(100);
    return;
  }

  // Перевірка CRC зчитаного ключа
  if (OneWire::crc8(keyID, 7) != keyID[7]) {
    Serial.println("\n[!] ПОМИЛКА: Невірна контрольна сума (CRC) ключа! Поганий контакт.");
    ibutton.reset();
    delay(500);
    return;
  }

  if (currentMode == MODE_READ) {
    processReadMode();
  } else if (currentMode == MODE_WRITE) {
    processWriteMode();
  }

  ibutton.reset();
  delay(1000);
}

// Виведення статусу поточного режиму
void printModeStatus() {
  if (currentMode == MODE_READ) {
    Serial.println("\n[РЕЖИМ]: ЗЧИТУВАННЯ. Прикладіть ключ для аналізу...");
  } else {
    Serial.print("\n[РЕЖИМ]: ЗАПИС. Прикладіть заготовку (RW1990) для запису коду: ");
    printHexFormatted(targetID);
    Serial.println();
  }
}

// Логіка роботи в режимі зчитування
void processReadMode() {
  Serial.println("\n---------------------------------------------");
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
}

// Допоміжна функція прямого зчитування ключа без розшуку на шині
bool readRomDirect(byte *buffer) {
  if (!ibutton.reset()) {
    return false; // Ключ не дав імпульс присутності (Presence Pulse)
  }
  ibutton.write(0x33); // Команда READ ROM (пряме зчитування для єдиного пристрою)
  for (int i = 0; i < 8; i++) {
    buffer[i] = ibutton.read();
  }
  return (OneWire::crc8(buffer, 7) == buffer[7]); // Перевірка CRC
}

// Оновлена логіка запису та верифікації
void processWriteMode() {
  Serial.println("\n---------------------------------------------");
  Serial.println("Спроба запису на прикладений ключ...");

  byte initialID[8];
  // Зчитуємо початковий стан ключа напряму
  if (!readRomDirect(initialID)) {
    Serial.println("\n[ПОМИЛКА]: Ключ не відповідає перед початком запису.");
    return;
  }

  // Виконуємо запис
  write_rw1990(targetID);

  // Невелика затримка для стабілізації EEPROM заготовки
  delay(150);

  // Прямо зчитуємо новий ID ключа
  byte verifyID[8];
  if (!readRomDirect(verifyID)) {
    Serial.println("\n[ПОМИЛКА ЗАПИСУ]: Ключ перестало бути видно на шині!");
    Serial.println("  -> Причина: Фізично втрачено контакт або заготовка зависла під час запису.");
    return;
  }

  // Перевіряємо збіг
  bool match = true;
  for (int i = 0; i < 8; i++) {
    if (verifyID[i] != targetID[i]) {
      match = false;
      break;
    }
  }

  if (match) {
    Serial.println("\n[УСПІХ!]: Ключ успішно записано та верифіковано!");
    Serial.print("Новий ID ключа: ");
    printHexFormatted(verifyID);
    Serial.println("\n\nАвтоматичне повернення в режим ЗЧИТУВАННЯ.");
    currentMode = MODE_READ;
    printModeStatus();
  } else {
    Serial.println("\n[ПОМИЛКА ЗАПИСУ]: Верифікація НЕ пройшла!");
    Serial.print("  Очікували: "); printHexFormatted(targetID); Serial.println();
    Serial.print("  Отримали:  "); printHexFormatted(verifyID); Serial.println();

    bool changed = false;
    for (int i = 0; i < 8; i++) {
      if (verifyID[i] != initialID[i]) changed = true;
    }

    if (!changed) {
      Serial.println("\n  --- РОЗШИФРОВКА ПОМИЛКИ ---");
      Serial.println("  1. Код ключа взагалі НЕ змінився.");
      Serial.println("  2. Найімовірніше, цей ключ — ОРИГІНАЛ DS1990A (Read-Only) або болванка іншого типу (TM-01A / UK2007).");
      Serial.println("  3. Також можливо, що підтягуючий резистор занадто великий для 3.3V.");
    } else {
      Serial.println("\n  --- РОЗШИФРОВКА ПОМИЛКИ ---");
      Serial.println("  1. ID змінився частково (записався з помилками).");
      Serial.println("  2. Причина: Просідання напруги під час фіксації бітів.");
    }
  }
}

// Парсинг та валідація команд з консолі
void handleSerialInput() {
  if (!Serial.available()) return;

  String input = Serial.readStringUntil('\n');
  input.trim();

  if (input.length() == 0) return;

  // Команда 'r' - увімкнути режим зчитування
  if (input.equalsIgnoreCase("r")) {
    currentMode = MODE_READ;
    printModeStatus();
    return;
  }

  // Команда 'r: ID' - перемикання у режим запису
  if (input.startsWith("r:") || input.startsWith("R:")) {
    String payload = input.substring(2);
    payload.trim();

    // ВАЛІДАЦІЯ 1: Введено r: без ID
    if (payload.length() == 0) {
      Serial.println("\n[ПОМИЛКА ВАЛІДАЦІЇ]: Введено 'r:', але ID відсутній!");
      Serial.println("  -> Правильний формат: r: 01 6C 04 5B 00 00 00 D0");
      Serial.println("  -> Або без пробілів:   r: 016C045B000000D0");
      return;
    }

    // Видаляємо пробіли та тире
    String cleanHex = "";
    for (size_t i = 0; i < payload.length(); i++) {
      if (payload[i] != ' ' && payload[i] != '-') {
        cleanHex += payload[i];
      }
    }

    // ВАЛІДАЦІЯ 2: Перевірка довжини
    if (cleanHex.length() != 16) {
      Serial.print("\n[ПОМИЛКА ВАЛІДАЦІЇ]: Невірна довжина ID! Очікується 16 HEX символів (8 байт), але отримано: ");
      Serial.println(cleanHex.length());
      Serial.println("  -> Приклад: r: 01 6C 04 5B 00 00 00 D0");
      return;
    }

    // ВАЛІДАЦІЯ 3: Перевірка НЕХ-символів та конвертація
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

    // ВАЛІДАЦІЯ 4: Перевірка контрольної суми (CRC)
    byte calculatedCRC = OneWire::crc8(parsedBytes, 7);
    if (calculatedCRC != parsedBytes[7]) {
      Serial.println("\n[ПОМИЛКА ВАЛІДАЦІЇ]: Введений ID має некоректну контрольную суму (CRC)!");
      Serial.print("  -> Зчитаний останній байт CRC: 0x");
      if (parsedBytes[7] < 16) Serial.print("0");
      Serial.println(parsedBytes[7], HEX);
      Serial.print("  -> Очікуваний CRC за розрахунком: 0x");
      if (calculatedCRC < 16) Serial.print("0");
      Serial.println(calculatedCRC, HEX);
      Serial.println("  -> Перевірте правильність введеного коду.");
      return;
    }

    // Якщо всі валідації успішні — зберігаємо ID та перемикаємо режим
    for (int i = 0; i < 8; i++) {
      targetID[i] = parsedBytes[i];
    }

    currentMode = MODE_WRITE;
    printModeStatus();
    return;
  }

  // Обробка невідомих команд
  Serial.print("\n[ПОМИЛКА ВАЛІДАЦІЇ]: Невідома команда '");
  Serial.print(input);
  Serial.println("'!");
  Serial.println("  -> Введіть 'r' для зчитування.");
  Serial.println("  -> Введіть 'r: <ID>' для запису коду.");
}

// Форматоване виведення байтів
void printHexFormatted(byte *arr) {
  for (uint8_t i = 0; i < 8; i++) {
    if (arr[i] < 16) Serial.print("0");
    Serial.print(arr[i], HEX);
    if (i < 7) Serial.print(" ");
  }
}

// Низькорівневий запис на RW1990
void write_rw1990(byte *new_id) {
  ibutton.reset();
  ibutton.skip();
  ibutton.write(0xD1); // Дозвіл запису

  digitalWrite(PIN_1WIRE, LOW);
  pinMode(PIN_1WIRE, OUTPUT);
  delayMicroseconds(60);
  pinMode(PIN_1WIRE, INPUT);
  digitalWrite(PIN_1WIRE, HIGH);
  delay(10);

  ibutton.reset();
  ibutton.skip();
  ibutton.write(0xD5); // Команда запису пам'яті

  for (byte i = 0; i < 8; i++) {
    byte b = new_id[i];
    for (byte bit = 0; bit < 8; bit++) {
      ibutton.write_bit(b & 1);
      delay(10);
      b = b >> 1;
    }
  }

  ibutton.reset();
  ibutton.skip();
  ibutton.write(0xD1);
  ibutton.write_bit(1); // Заборонити запис
}
