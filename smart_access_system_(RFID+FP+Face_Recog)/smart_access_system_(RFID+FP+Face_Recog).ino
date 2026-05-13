// =============================================================
//     Smart Access System — RFID + Fingerprint + Face
//     RFID/Fingerprint: sequential (RFID first, then FP)
//     Face recognition: parallel / independent unlock path
//     Display: 1602 LCD via I2C (address 0x27)
//     ESP32-CAM: connected via hardware Serial (pins 0/1)
// =============================================================

#include <SPI.h>
#include <MFRC522.h>
#include <Adafruit_Fingerprint.h>
#include <SoftwareSerial.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

// ─────────────────────────────────────────
//              PIN DEFINITIONS
// ─────────────────────────────────────────
#define RST_PIN     9
#define SS_PIN      10
#define RELAY_PIN   7
#define ENROLL_BTN  5
#define AUTH_BTN    6

// ─────────────────────────────────────────
//          HARDWARE INITIALISATION
// ─────────────────────────────────────────
MFRC522 rfid(SS_PIN, RST_PIN);

// Fingerprint sensor on SoftwareSerial (pins 2 & 3)
// Keeps hardware Serial (pins 0/1) free for the ESP32-CAM
SoftwareSerial mySerial(2, 3);
Adafruit_Fingerprint finger = Adafruit_Fingerprint(&mySerial);

// 1602 LCD — I2C address 0x27, 16 columns, 2 rows
// If the display stays blank, try address 0x3F instead.
LiquidCrystal_I2C lcd(0x27, 16, 2);

// ─────────────────────────────────────────
//          RFID CARD STORAGE
// ─────────────────────────────────────────
#define MAX_CARDS 20
byte enrolledUIDs[MAX_CARDS][4];
int enrolledCount = 0;

// ─────────────────────────────────────────
//              SYSTEM STATE
// ─────────────────────────────────────────
// 0 = idle | 1 = enroll | 2 = auth
int currentMode = 0;

// ─────────────────────────────────────────
//        ESP32-CAM FACE RECOGNITION
// ─────────────────────────────────────────
String serialBuffer = "";
bool faceVerified   = false;


// =============================================================
//                       LCD HELPER
//   lcdMsg(top, bottom) — clears and prints two lines at once.
//   Pass "" to leave a line blank.
// =============================================================
void lcdMsg(const char* line1, const char* line2) {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(line1);
  lcd.setCursor(0, 1);
  lcd.print(line2);
}


// =============================================================
//             ESP32-CAM FACE SIGNAL READER
//   Polls hardware Serial every loop cycle.
//   Sets faceVerified = true when "FACE_OK" is received.
//   Non-blocking — returns immediately if nothing is available.
// =============================================================
bool checkFaceSignal() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') {
      serialBuffer.trim();
      if (serialBuffer == "FACE_OK") {
        serialBuffer = "";
        faceVerified = true;
        return true;
      }
      serialBuffer = "";
    } else {
      serialBuffer += c;
    }
  }
  return false;
}


// =============================================================
//                      UNLOCK HELPER
//   Single place that fires the relay and updates the LCD.
//   Called by both the face path and the RFID+FP path.
// =============================================================
void unlockDoor(const char* grantedBy) {
  Serial.print("Access Granted via ");
  Serial.print(grantedBy);
  Serial.println("! Unlocking door for 5 seconds...");
  lcdMsg("** ACCESS OK ** ", "Door unlocked   ");
  digitalWrite(RELAY_PIN, HIGH);
  delay(5000);
  digitalWrite(RELAY_PIN, LOW);
  Serial.println("Door locked.");
  lcdMsg("Door locked.    ", "Scan card/face  ");
  delay(1500);
  if (currentMode == 2) lcdMsg("-- AUTH MODE -- ", "Scan RFID card  ");
  else                  lcdMsg("  Press ENROLL  ", "  or AUTH btn   ");
}


// =============================================================
//                          SETUP
// =============================================================
void setup() {
  // Hardware Serial at 9600 baud — shared with ESP32-CAM RX/TX
  Serial.begin(9600);

  // LCD
  lcd.init();
  lcd.backlight();
  lcdMsg("Smart Access Sys", "Initialising...");

  // RFID
  SPI.begin();
  rfid.PCD_Init();

  // Fingerprint sensor
  finger.begin(57600);
  if (finger.verifyPassword()) {
    Serial.println("Fingerprint sensor (AS608) found.");
  } else {
    Serial.println("ERROR: AS608 NOT found. Check wiring.");
    lcdMsg("AS608 ERROR!    ", "Check wiring    ");
    while (1);
  }

  // Relay & buttons
  pinMode(RELAY_PIN, OUTPUT);
  digitalWrite(RELAY_PIN, LOW);
  pinMode(ENROLL_BTN, INPUT_PULLUP);
  pinMode(AUTH_BTN, INPUT_PULLUP);

  Serial.println("===========================================");
  Serial.println("  Smart Access — RFID + FP + Face");
  Serial.println("===========================================");
  Serial.println("Press ENROLL to register a card + fingerprint.");
  Serial.println("Press AUTH   to switch to authentication mode.");
  Serial.println("Face recognition unlocks independently at all times.");
  printStoredCards();

  lcdMsg("  Press ENROLL  ", "  or AUTH btn   ");
}


// =============================================================
//                        MAIN LOOP
// =============================================================
void loop() {

  // ── Poll ESP32-CAM for face signal (runs every cycle) ──────
  checkFaceSignal();

  // ── Independent face unlock path ───────────────────────────
  if (faceVerified) {
    faceVerified = false;
    unlockDoor("Face");
  }

  // ── ENROLL button ──────────────────────────────────────────
  if (digitalRead(ENROLL_BTN) == LOW) {
    delay(50);
    if (digitalRead(ENROLL_BTN) == LOW) {
      currentMode = 1;
      Serial.println("\n[MODE: ENROLLMENT]");
      while (digitalRead(ENROLL_BTN) == LOW);
      enrollMode();
    }
  }

  // ── AUTH button ────────────────────────────────────────────
  if (digitalRead(AUTH_BTN) == LOW) {
    delay(50);
    if (digitalRead(AUTH_BTN) == LOW) {
      currentMode = 2;
      Serial.println("\n[MODE: AUTHENTICATION]");
      Serial.println("Scan your RFID card to begin...");
      lcdMsg("-- AUTH MODE -- ", "Scan RFID card  ");
      while (digitalRead(AUTH_BTN) == LOW);
    }
  }

  // ── Run RFID+FP authentication ─────────────────────────────
  if (currentMode == 2) {
    authMode();
  }
}


// =============================================================
//                     RFID HELPERS
// =============================================================

bool readCard(byte *uid) {
  if (!rfid.PICC_IsNewCardPresent()) return false;
  if (!rfid.PICC_ReadCardSerial())   return false;

  for (int i = 0; i < 4; i++) uid[i] = rfid.uid.uidByte[i];

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  return true;
}

bool isAlreadyEnrolled(byte *uid) {
  for (int i = 0; i < enrolledCount; i++) {
    bool match = true;
    for (int j = 0; j < 4; j++) {
      if (enrolledUIDs[i][j] != uid[j]) { match = false; break; }
    }
    if (match) return true;
  }
  return false;
}

void printUID(byte *uid) {
  for (int i = 0; i < 4; i++) {
    if (uid[i] < 0x10) Serial.print("0");
    Serial.print(uid[i], HEX);
    if (i < 3) Serial.print(":");
  }
}

void printStoredCards() {
  Serial.print("\nStored RFID cards: ");
  Serial.println(enrolledCount);
  for (int i = 0; i < enrolledCount; i++) {
    Serial.print("  Slot "); Serial.print(i + 1); Serial.print(": ");
    printUID(enrolledUIDs[i]);
    Serial.println();
  }
}


// =============================================================
//                   FINGERPRINT HELPERS
// =============================================================

int getNextAvailableID() {
  for (int id = 1; id <= 127; id++) {
    if (finger.loadModel(id) != FINGERPRINT_OK) return id;
  }
  return -1;
}

uint8_t enrollFingerprint(int id) {
  int p = -1;

  // ── First capture ────────────────────────────────────────
  Serial.println("Place finger on sensor...");
  lcdMsg("Place finger on ", "sensor...       ");

  while (p != FINGERPRINT_OK) {
    if (digitalRead(AUTH_BTN) == LOW) {
      Serial.println("Enrollment cancelled.");
      lcdMsg("  Cancelled!    ", "                ");
      delay(1500);
      currentMode = 0;
      return FINGERPRINT_PACKETRECIEVEERR;
    }
    p = finger.getImage();
    if      (p == FINGERPRINT_OK)       Serial.println("Image captured.");
    else if (p == FINGERPRINT_NOFINGER) Serial.print(".");
    else { Serial.println("Imaging error."); return p; }
  }

  p = finger.image2Tz(1);
  if (p != FINGERPRINT_OK) {
    Serial.println("Conversion error.");
    lcdMsg("Conversion err! ", "Try again       ");
    delay(1500);
    return p;
  }

  // ── Remove and re-place ───────────────────────────────────
  Serial.println("\nRemove finger...");
  lcdMsg("Remove finger   ", "                ");
  delay(2000);
  while (finger.getImage() != FINGERPRINT_NOFINGER);

  Serial.println("Place the same finger again...");
  lcdMsg("Same finger     ", "again...        ");

  p = -1;
  while (p != FINGERPRINT_OK) {
    if (digitalRead(AUTH_BTN) == LOW) {
      Serial.println("Enrollment cancelled.");
      lcdMsg("  Cancelled!    ", "                ");
      delay(1500);
      currentMode = 0;
      return FINGERPRINT_PACKETRECIEVEERR;
    }
    p = finger.getImage();
    if      (p == FINGERPRINT_OK)       Serial.println("Image captured.");
    else if (p == FINGERPRINT_NOFINGER) Serial.print(".");
    else { Serial.println("Imaging error."); return p; }
  }

  p = finger.image2Tz(2);
  if (p != FINGERPRINT_OK) {
    Serial.println("Conversion error.");
    lcdMsg("Conversion err! ", "Try again       ");
    delay(1500);
    return p;
  }

  // ── Create & store model ──────────────────────────────────
  p = finger.createModel();
  if (p == FINGERPRINT_ENROLLMISMATCH) {
    Serial.println("Fingerprints did not match. Try again.");
    lcdMsg("No match!       ", "Try again       ");
    delay(2000);
    return p;
  } else if (p != FINGERPRINT_OK) {
    Serial.println("Model creation error.");
    lcdMsg("Model error!    ", "Try again       ");
    delay(1500);
    return p;
  }

  Serial.println("Fingerprints matched!");
  lcdMsg("Prints matched! ", "Saving...       ");
  return finger.storeModel(id);
}

int getFingerprintID() {
  uint8_t p = finger.getImage();
  if (p != FINGERPRINT_OK) return -1;

  p = finger.image2Tz();
  if (p != FINGERPRINT_OK) return -1;

  p = finger.fingerFastSearch();
  if (p != FINGERPRINT_OK) {
    Serial.println("Fingerprint not recognised. Try again.");
    lcdMsg("Not recognised! ", "Try again       ");
    delay(1000);
    lcdMsg("Place finger on ", "sensor...       ");
    return -1;
  }
  return finger.fingerID;
}


// =============================================================
//                      ENROLLMENT MODE
//   Enrolls one RFID card AND one fingerprint together.
//   Both must succeed for the pair to be saved.
//   Note: face enrollment is handled entirely on the ESP32-CAM.
// =============================================================
void enrollMode() {
  // ── Step 1: Enroll RFID card ────────────────────────────
  if (enrolledCount >= MAX_CARDS) {
    Serial.println("RFID storage full! Max 20 cards reached.");
    lcdMsg("RFID Full!      ", "Max 20 cards    ");
    delay(2000);
    lcdMsg("  Press ENROLL  ", "  or AUTH btn   ");
    currentMode = 0;
    return;
  }

  Serial.println("\n--- Step 1 of 2: Scan RFID card ---");
  Serial.print("RFID slot "); Serial.print(enrolledCount + 1);
  Serial.println(" is ready. Scan a new card...");

  char slotLine[17];
  snprintf(slotLine, sizeof(slotLine), "Slot %d: scan crd", enrolledCount + 1);
  lcdMsg("-- ENROLL 1/2 --", slotLine);

  byte uid[4];
  unsigned long startTime = millis();

  while (millis() - startTime < 10000) {

    // Keep polling face signal even during enrollment
    checkFaceSignal();
    if (faceVerified) {
      faceVerified = false;
      unlockDoor("Face");
    }

    if (digitalRead(AUTH_BTN) == LOW) {
      delay(50);
      if (digitalRead(AUTH_BTN) == LOW) {
        Serial.println("Enrollment cancelled.");
        lcdMsg("  Cancelled!    ", "                ");
        delay(1500);
        lcdMsg("  Press ENROLL  ", "  or AUTH btn   ");
        currentMode = 0;
        while (digitalRead(AUTH_BTN) == LOW);
        return;
      }
    }

    if (readCard(uid)) {
      if (isAlreadyEnrolled(uid)) {
        Serial.print("Card already enrolled! UID: ");
        printUID(uid); Serial.println();
        Serial.println("Scan a different card.");
        lcdMsg("Already enrolld!", "Scan diff. card ");
        delay(2000);
        lcdMsg("-- ENROLL 1/2 --", slotLine);
        startTime = millis();
        continue;
      }

      // Hold UID pending fingerprint success
      byte pendingUID[4];
      for (int i = 0; i < 4; i++) pendingUID[i] = uid[i];

      Serial.print("Card scanned | UID: ");
      printUID(uid); Serial.println();
      lcdMsg("RFID OK!        ", "Now fingerprint ");
      delay(1200);

      // ── Step 2: Enroll fingerprint ──────────────────────
      Serial.println("\n--- Step 2 of 2: Enroll Fingerprint ---");
      lcdMsg("-- ENROLL 2/2 --", "                ");

      int id = getNextAvailableID();
      if (id == -1) {
        Serial.println("No fingerprint slots available!");
        lcdMsg("FP slots full!  ", "Delete some 1st ");
        delay(2000);
        lcdMsg("  Press ENROLL  ", "  or AUTH btn   ");
        currentMode = 0;
        return;
      }

      Serial.print("Fingerprint slot: ID #"); Serial.println(id);

      uint8_t result = enrollFingerprint(id);

      if (result == FINGERPRINT_OK) {
        for (int i = 0; i < 4; i++) enrolledUIDs[enrolledCount][i] = pendingUID[i];
        enrolledCount++;

        Serial.println("\nEnrollment complete!");
        Serial.print("  RFID slot  : #"); Serial.println(enrolledCount);
        Serial.print("  FP slot    : #"); Serial.println(id);
        Serial.println("Press ENROLL to add another, or AUTH to switch mode.");
        printStoredCards();

        lcdMsg("Enroll Complete!", "RFID+FP saved   ");
        delay(2500);
        lcdMsg("  Press ENROLL  ", "  or AUTH btn   ");
      } else {
        Serial.println("Fingerprint enrollment failed - RFID card NOT saved.");
        lcdMsg("FP failed!      ", "RFID not saved  ");
        delay(2500);
        lcdMsg("  Press ENROLL  ", "  or AUTH btn   ");
      }

      currentMode = 0;
      return;
    }

    // ── Countdown on LCD second line ─────────────────────
    int remaining = 10 - (int)((millis() - startTime) / 1000);
    if (remaining >= 0) {
      char countLine[17];
      snprintf(countLine, sizeof(countLine), "Scan card (%2ds) ", remaining);
      lcd.setCursor(0, 1);
      lcd.print(countLine);
    }
  }

  Serial.println("No card detected. Enrollment timed out.");
  lcdMsg("Timed out!      ", "No card scanned ");
  delay(2000);
  lcdMsg("  Press ENROLL  ", "  or AUTH btn   ");
  currentMode = 0;
}


// =============================================================
//                    AUTHENTICATION MODE
//   Step 1 — Verify RFID card.
//   Step 2 — Only if RFID passes, verify fingerprint.
//   Relay fires only when BOTH checks pass.
//
//   Face recognition runs independently in loop() and can
//   unlock the door at any time, even during this function.
// =============================================================
void authMode() {
  byte uid[4];

  // ── Step 1: Scan RFID ────────────────────────────────────
  if (!readCard(uid)) return; // still waiting — no card tapped yet

  Serial.print("\nCard scanned | UID: ");
  printUID(uid); Serial.println();

  if (!isAlreadyEnrolled(uid)) {
    Serial.println("Access Denied! RFID card not recognised.");
    lcdMsg("** DENIED **    ", "Unknown card    ");
    delay(2000);
    lcdMsg("-- AUTH MODE -- ", "Scan RFID card  ");
    return;
  }

  Serial.println("RFID card recognised. Place finger on sensor...");
  lcdMsg("RFID OK!        ", "Place finger... ");

  // ── Step 2: Verify fingerprint (15-second window) ─────────
  unsigned long startTime = millis();
  bool fingerprintPassed = false;

  while (millis() - startTime < 15000) {

    // Keep polling face signal during the fingerprint wait
    checkFaceSignal();
    if (faceVerified) {
      faceVerified = false;
      unlockDoor("Face");
      return; // exit auth flow — door already unlocked by face
    }

    int fpID = getFingerprintID();
    if (fpID >= 0) {
      fingerprintPassed = true;
      Serial.print("Fingerprint recognised (ID #");
      Serial.print(fpID); Serial.println(")");
      break;
    }

    // AUTH button cancels the fingerprint wait
    if (digitalRead(AUTH_BTN) == LOW) {
      delay(50);
      if (digitalRead(AUTH_BTN) == LOW) {
        Serial.println("Authentication cancelled.");
        lcdMsg("  Cancelled!    ", "                ");
        delay(1500);
        lcdMsg("-- AUTH MODE -- ", "Scan RFID card  ");
        while (digitalRead(AUTH_BTN) == LOW);
        return;
      }
    }

    // Countdown on LCD second line
    int remaining = 15 - (int)((millis() - startTime) / 1000);
    char countLine[17];
    snprintf(countLine, sizeof(countLine), "Finger (%2ds)... ", remaining);
    lcd.setCursor(0, 1);
    lcd.print(countLine);
  }

  // ── Decision ──────────────────────────────────────────────
  if (fingerprintPassed) {
    unlockDoor("RFID+FP");
  } else {
    Serial.println("Access Denied! Fingerprint not recognised or timed out.");
    lcdMsg("** DENIED **    ", "FP timeout/fail ");
    delay(2000);
    lcdMsg("-- AUTH MODE -- ", "Scan RFID card  ");
  }
}
