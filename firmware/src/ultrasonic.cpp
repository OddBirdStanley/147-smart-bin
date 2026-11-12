#include <Arduino.h>
#include "config.h"
#include "ultrasonic.h"

void ultrasonicStart()
{
    pinMode(SMARTBIN_PIN_US_TRIG, OUTPUT);
    pinMode(SMARTBIN_PIN_US_ECHO, INPUT);

    digitalWrite(SMARTBIN_PIN_US_TRIG, LOW);

    Serial.println("ultrasonic: sensor initialized");
}

float ultrasonicReadDistance()
{
    digitalWrite(SMARTBIN_PIN_US_TRIG, LOW);
    delayMicroseconds(2);

    digitalWrite(SMARTBIN_PIN_US_TRIG, HIGH);
    delayMicroseconds(10);

    digitalWrite(SMARTBIN_PIN_US_TRIG, LOW);

    unsigned long duration = pulseIn(
        SMARTBIN_PIN_US_ECHO,
        HIGH,
        30000
    );

    if (duration == 0) {
        return -1.0f;
    }

    return duration * 0.0343f / 2.0f;
}

bool ultrasonicItemDetected()
{
    float distance = ultrasonicReadDistance();

    if (distance < 0) {
        return false;
    }

    return distance <= SMARTBIN_DETECT_DISTANCE_CM;
}
