#pragma once
#include <Arduino.h>

//Declared in a header so Arduino IDE's generated function
//prototypes can use Medicine before parsing the sketch body
struct Medicine {
  String name;
  uint8_t frequency;  // 0: daily, 1: twice daily, 2: weekly
  uint8_t weekday;    // 0: Monday ... 6: Sunday
  uint8_t hour[2];
  uint8_t minute[2];
};

struct MedEvent {
  uint8_t index;
  uint8_t slot;
};
