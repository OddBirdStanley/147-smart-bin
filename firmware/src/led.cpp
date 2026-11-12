#include <Arduino.h>
#include "config.h"
#include "led.h"

void ledInit()
{
    pinMode(SMARTBIN_PIN_LED, OUTPUT);
    ledOff();
}

void ledOn()
{
    digitalWrite(SMARTBIN_PIN_LED, HIGH);
}

void ledOff()
{
    digitalWrite(SMARTBIN_PIN_LED, LOW);
}