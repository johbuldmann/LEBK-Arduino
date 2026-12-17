#include <Wire.h>
#include <math.h>

static const int SDA_PIN = 21;
static const int SCL_PIN = 22;

static uint8_t mpuAddr = 0x68;
static bool mpuReady = false;

static float gxBias = 0.0f, gyBias = 0.0f, gzBias = 0.0f;
static float roll = 0.0f, pitch = 0.0f, yaw = 0.0f;
static float prevRawGx = 0.0f, prevRawGy = 0.0f, prevRawGz = 0.0f;
static int stillCounter = 0;
static unsigned long lastMicros = 0;
static unsigned long lastSendMs = 0;

static float wrap180(float deg) {
  while (deg > 180.0f) deg -= 360.0f;
  while (deg < -180.0f) deg += 360.0f;
  return deg;
}

bool writeReg(uint8_t addr, uint8_t reg, uint8_t val) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool readRegs(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)addr, (int)len) != (int)len) return false;
  for (size_t i = 0; i < len; i++) buf[i] = Wire.read();
  return true;
}

bool readRaw(int16_t &ax, int16_t &ay, int16_t &az, int16_t &temp, int16_t &gx, int16_t &gy, int16_t &gz) {
  uint8_t b[14];
  if (!readRegs(mpuAddr, 0x3B, b, 14)) return false;
  ax = (int16_t)((b[0] << 8) | b[1]);
  ay = (int16_t)((b[2] << 8) | b[3]);
  az = (int16_t)((b[4] << 8) | b[5]);
  temp = (int16_t)((b[6] << 8) | b[7]);
  gx = (int16_t)((b[8] << 8) | b[9]);
  gy = (int16_t)((b[10] << 8) | b[11]);
  gz = (int16_t)((b[12] << 8) | b[13]);
  return true;
}

void calibrateGyro() {
  double sx = 0.0, sy = 0.0, sz = 0.0;
  int count = 0;
  for (int i = 0; i < 250; i++) {
    int16_t ax, ay, az, temp, gx, gy, gz;
    if (readRaw(ax, ay, az, temp, gx, gy, gz)) {
      sx += gx;
      sy += gy;
      sz += gz;
      count++;
    }
    delay(2);
  }
  if (count > 0) {
    gxBias = (float)(sx / count) / 65.5f;
    gyBias = (float)(sy / count) / 65.5f;
    gzBias = (float)(sz / count) / 65.5f;
  }
  yaw = 0.0f;
  stillCounter = 0;
}

bool initMPU() {
  uint8_t candidates[2] = {0x68, 0x69};
  for (uint8_t addr : candidates) {
    uint8_t who = 0;
    if (readRegs(addr, 0x75, &who, 1) && (who == 0x68 || who == 0x70 || who == 0x71 || who == 0x98)) {
      mpuAddr = addr;
      writeReg(mpuAddr, 0x6B, 0x00); // Wake up
      delay(50);
      writeReg(mpuAddr, 0x1A, 0x04); // DLPF ~21Hz (smoother, less vibration noise)
      writeReg(mpuAddr, 0x1B, 0x08); // Gyro +/- 500 deg/s (65.5 LSB/deg/s)
      writeReg(mpuAddr, 0x1C, 0x08); // Accel +/- 4g (8192 LSB/g)
      delay(30);
      calibrateGyro();

      // Seed initial roll/pitch directly from gravity
      int16_t rax, ray, raz, rtemp, rgx, rgy, rgz;
      if (readRaw(rax, ray, raz, rtemp, rgx, rgy, rgz)) {
        float ax = rax / 8192.0f;
        float ay = ray / 8192.0f;
        float az = raz / 8192.0f;
        roll = atan2f(ay, az) * 57.2957795f;
        pitch = atan2f(-ax, sqrtf(ay * ay + az * az)) * 57.2957795f;
      }
      return true;
    }
  }
  return false;
}

void printI2CError() {
  Serial.print("{\"err\":\"MPU6050 not found\",\"i2c\":[");
  bool first = true;
  for (uint8_t a = 1; a < 127; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      if (!first) Serial.print(",");
      Serial.print(a);
      first = false;
    }
  }
  Serial.println("]}");
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Wire.begin(SDA_PIN, SCL_PIN, 400000);
  mpuReady = initMPU();
  lastMicros = micros();
}

void loop() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == 'c' || c == 'C') {
      if (mpuReady) calibrateGyro();
    } else if (c == 'r' || c == 'R') {
      yaw = 0.0f;
    }
  }

  unsigned long nowMs = millis();
  if (!mpuReady) {
    if (nowMs - lastSendMs >= 1000) {
      lastSendMs = nowMs;
      mpuReady = initMPU();
      if (!mpuReady) printI2CError();
    }
    return;
  }

  unsigned long nowUs = micros();
  float dt = (nowUs - lastMicros) * 1e-6f;
  if (dt <= 0.0f || dt > 0.2f) dt = 0.01f;
  lastMicros = nowUs;

  int16_t rax, ray, raz, rtemp, rgx, rgy, rgz;
  if (!readRaw(rax, ray, raz, rtemp, rgx, rgy, rgz)) {
    mpuReady = false;
    return;
  }

  float ax = rax / 8192.0f;
  float ay = ray / 8192.0f;
  float az = raz / 8192.0f;
  float rawGx = rgx / 65.5f;
  float rawGy = rgy / 65.5f;
  float rawGz = rgz / 65.5f;
  float tempC = (rtemp / 340.0f) + 36.53f;
  float gTotal = sqrtf(ax * ax + ay * ay + az * az);

  // Automatic Zero-Rate Update (ZRU): if sensor is still, continuously cancel gyro bias
  float dGx = fabsf(rawGx - prevRawGx);
  float dGy = fabsf(rawGy - prevRawGy);
  float dGz = fabsf(rawGz - prevRawGz);
  prevRawGx = rawGx;
  prevRawGy = rawGy;
  prevRawGz = rawGz;

  if (dGx < 1.2f && dGy < 1.2f && dGz < 1.2f && fabsf(gTotal - 1.0f) < 0.15f) {
    stillCounter++;
    if (stillCounter > 25) {
      gxBias += (rawGx - gxBias) * 0.08f;
      gyBias += (rawGy - gyBias) * 0.08f;
      gzBias += (rawGz - gzBias) * 0.08f;
    }
  } else {
    stillCounter = 0;
  }

  float gx = rawGx - gxBias;
  float gy = rawGy - gyBias;
  float gz = rawGz - gzBias;

  float accRoll = atan2f(ay, az) * 57.2957795f;
  float accPitch = atan2f(-ax, sqrtf(ay * ay + az * az)) * 57.2957795f;

  // Shortest-angle complementary filter (no +/-180 wrap glitches)
  float predRoll = wrap180(roll + gx * dt);
  float predPitch = wrap180(pitch + gy * dt);
  roll = wrap180(predRoll + 0.05f * wrap180(accRoll - predRoll));
  pitch = wrap180(predPitch + 0.05f * wrap180(accPitch - predPitch));

  // Integrate yaw only above noise deadband
  if (fabsf(gz) > 1.8f && stillCounter < 25) {
    yaw = wrap180(yaw + gz * dt);
  }

  if (nowMs - lastSendMs >= 20) { // ~50 Hz
    lastSendMs = nowMs;
    Serial.printf(
      "{\"r\":%.2f,\"p\":%.2f,\"y\":%.2f,\"ax\":%.3f,\"ay\":%.3f,\"az\":%.3f,\"gx\":%.1f,\"gy\":%.1f,\"gz\":%.1f,\"g\":%.3f,\"t\":%.1f}\n",
      roll, pitch, yaw, ax, ay, az, gx, gy, gz, gTotal, tempC
    );
  }
  delay(2);
}
