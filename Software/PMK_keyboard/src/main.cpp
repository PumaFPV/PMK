#include <Arduino.h>

#include "SPI.h"
#include "Wire.h"
#include "WiFi.h"
#include "esp_now.h"
#include "FastLED.h"
#include "EEPROM.h"
#include "CirquePinnacle.h"
#include "spaceMouseHandle.h"
#include "pmk.h"
#include "SimpleCLI.h"

#include "variables.h"

#define FIRMWARE_REV "keyboard-dev-1.1.0dev"

//#include "uartHandle.h"
#include "commandHandle.h"
#include "i2cHandle.h"
#include "espnowHandle.h"
#include "ledHandle.h"
#include "ioHandle.h"
#include "trackpad.h"


void loopCount();



void setup()
{
  //-----Serial
  Serial.begin(115200);
  //while(!Serial){}



  //-----CLI
  cliSetup();

  

  //-----CPU
  setCpuFrequencyMhz(80);



  //-----ADC
  //analogSetAttenuation(ADC_ATTEN_DB_12);


  
  //-----GPIO
  pinMode(BUILDIN_LED, OUTPUT);
  digitalWrite(BUILDIN_LED, 1);



  //-----Shift register
  pinMode(SR_PL, OUTPUT);
  // Initialize SPI for SR
  srSpi = new SPIClass(SR_SPI_BUS);
  #ifdef HW01
    srSpi->begin(SR_CLK, SR_MISO, -1, SR_CE);
  #endif
  #ifdef HW02
    srSpi->begin(SR_CLK, SR_MISO, SPI_MOSI, SR_CE);
  #endif
  pinMode(srSpi->pinSS(), OUTPUT);




  //-----I2C
  #ifdef HW02

    Wire.begin(SDA, SCL, i2cClk);

    checkSideModule();
    
  #endif



  //-----Rotary Encoder
  pinMode(RE_A, INPUT_PULLUP);
  //pinMode(RE_B, INPUT_PULLUP);
  attachInterrupt(RE_A, rotaryEncoderISR, RISING);



  //-----Leds
  FastLED.addLeds<WS2812B, LED_DATA_PIN, GRB>(leds, NUM_LEDS);

  currentPalette = RainbowColors_p;
  currentBlending = LINEARBLEND;



  //-----EEPROM
  EEPROM.begin(EEPROM_SIZE);
  deviceID = EEPROM.read(DEVICEID_ADDRESS);
  keyboardPacket.deviceID = deviceID;
  mousePacket.deviceID = deviceID;
  knobPacket.deviceID = deviceID;
  spaceMousePacket.deviceID = deviceID;
  telemetryPacket.deviceID = deviceID;
  
  Serial.printf("Loading dongle MAC address from EEPROM: ");
  for(uint8_t i = 0; i < MAC_ADDRESS_SIZE; i++)
  {
    dongleAddress[i] = EEPROM.read(DONGLE_MACADDRESS_ADDRESS + i);
    delay(50);
    Serial.print(dongleAddress[i], HEX);
  }
  Serial.printf("\r\n");

  ledSleepDelay = EEPROM.read(LED_SLEEP_DELAY_ADDRESS);


  //-----ESP NOW
  WiFi.mode(WIFI_STA);
  delay(10);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);

  if(esp_now_init() != ESP_OK) {
    Serial.println("Error initializing ESP-NOW");
    return;
  }

  // Once ESPNow is successfully Init, we will register for Send CB to
  // get the status of Trasnmitted packet
  esp_now_register_send_cb(OnDataSent);

  // Register dongles
  registerDongle();

  // Register for a callback function that will be called when data is received
  esp_now_register_recv_cb(OnDataRecv);


  if(trackpadIsPresent)
  {
    trackpadSetup();
  }
  
  if(spacemouseIsPresent)
  {
    spacemouseSetup();
  }
  
}



void loop() 
{
  loopCount();



  //------------------------------------------------------
  //------------------------------------------------------ledTask
  //------------------------------------------------------
  if(micros() - ledTask.beginTime >= ledTask.interval)
  {
    ledTask.beginTime = micros();
    ledTask.inBetweenTime = ledTask.beginTime - ledTask.endTime;

      ledLoop();

      // Turn off LEDs after ledSleepDelay
      unsigned long timeSinceLastPacket = millis() - lastSentPacketTime;
      if(timeSinceLastPacket > ledSleepDelay * 60 * SECONDS_TO_MILLIS)
      {
        ledSleepStatus = 1;
      }

    ledTask.endTime = micros();
    ledTask.counter++;
    ledTask.duration = ledTask.endTime - ledTask.beginTime;
  }



  //------------------------------------------------------
  //------------------------------------------------------srTask
  //------------------------------------------------------
  if(micros() - srTask.beginTime >= srTask.interval)
  {
    srTask.beginTime = micros();
    srTask.inBetweenTime = srTask.beginTime - srTask.endTime;

      srLoop();

    srTask.endTime = micros();
    srTask.counter++;
    srTask.duration = srTask.endTime - srTask.beginTime;
  }
  


  //------------------------------------------------------
  //------------------------------------------------------espnowTask
  //------------------------------------------------------
  if(micros() - espnowTask.beginTime >= espnowTask.interval)
  {
    espnowTask.beginTime = micros();
    espnowTask.inBetweenTime = espnowTask.beginTime - espnowTask.endTime;


    /*
    static uint32_t time = 0;
    
    for(uint8_t i = 0; i < 4; i++)
    {
      telemetryPacket.error[i] = (time >> (i*8)) & 0xFF;
      //Serial.printf("%u", telemetryPacket.error[3-i]);
    }
    uint32_t calculatedTime = telemetryPacket.error[0] | telemetryPacket.error[1] << 8 | telemetryPacket.error[2] << 16 | telemetryPacket.error[3] << 24;
    //Serial.printf("time: %u, sent time: %u\r\n", time, calculatedTime);

    esp_now_send(dongleAddress, (uint8_t *) &telemetryPacket, sizeof(telemetryPacket));

    time++;
    */


    espnowTask.endTime = micros();
    espnowTask.counter++;
    espnowTask.duration = espnowTask.endTime - espnowTask.beginTime;

  }



  //------------------------------------------------------
  //------------------------------------------------------Rotary Encoder Task
  //------------------------------------------------------
  if(micros() - reTask.beginTime >= reTask.interval)
  {
    reTask.beginTime = micros();
    reTask.inBetweenTime = reTask.beginTime - reTask.endTime;


      for(int i = 0; i < MAX_NUMBER_OF_DEEJ_KNOBS; i++) 
      {
          if(debug[3])
          {
              Serial.printf("sending knob %i at %i\r\n", i, knobPacket.knob[i]);

          }
      }

      reLoop();

    bool knobContentIsEqual = areArraysEqual(knobPacket.knob, previousKnobPacket.knob, 8);


    if(!knobContentIsEqual)
    {
      esp_now_send(dongleAddress, (uint8_t *) &knobPacket, sizeof(knobPacket));
    }

    for(uint8_t i = 0; i < 8; i++)
    {
      previousKnobPacket.knob[i] = knobPacket.knob[i];
    }

    reTask.endTime = micros();
    reTask.counter++;
    reTask.duration = reTask.endTime - reTask.beginTime;

  }



  //------------------------------------------------------
  //------------------------------------------------------UART Task
  //------------------------------------------------------
  if(micros() - uartTask.beginTime >= uartTask.interval)
  {
    uartTask.beginTime = micros();
    uartTask.inBetweenTime = uartTask.beginTime - uartTask.endTime;

      static char receivedCommand[64];
      static uint8_t i = 0;
      static String command;
      
      uint8_t incominSerial = Serial.read();

      if(incominSerial != 0xFF)
      {
        receivedCommand[i] = incominSerial;
        Serial.printf("%c", incominSerial);
        if(receivedCommand[i] == 0x0D) // 0x0D = \r
        {
          for(uint8_t j = 0; j < i; j++)
          {
            command = command + receivedCommand[j];
          }
          Serial.printf("\r\n");
          cli.parse(command);
          
          i = 0;
          command = "";
        }
        else
        {
          i++;
        }
      }

    uartTask.endTime = micros();
    uartTask.counter++;
    uartTask.duration = uartTask.endTime - uartTask.beginTime;
  }



  //------------------------------------------------------
  //------------------------------------------------------cirque Task
  //------------------------------------------------------
  if(micros() - sideModuleTask.beginTime >= sideModuleTask.interval)
  {
    sideModuleTask.beginTime = micros();
    sideModuleTask.inBetweenTime = sideModuleTask.beginTime - sideModuleTask.endTime;

      if(trackpadIsPresent)
      {
        trackpadLoop();
      }
      
      if(spacemouseIsPresent)
      {
        spacemouseLoop();
      }

    sideModuleTask.endTime = micros();
    sideModuleTask.counter++;
    sideModuleTask.duration = sideModuleTask.endTime - sideModuleTask.beginTime;
  }



  //------------------------------------------------------
  //------------------------------------------------------telemetry Task
  //------------------------------------------------------
  if(micros() - telemetryTask.beginTime >= telemetryTask.interval)
  {
    telemetryTask.beginTime = micros();
    telemetryTask.inBetweenTime = telemetryTask.beginTime - telemetryTask.endTime;


      //uint16_t batteryADC = analogRead(PIN_VBAT);
      uint32_t batteryVolt = analogReadMilliVolts(PIN_VBAT);

      //telemetryPacket.battery = map(batteryADC, 2789, 3550, 0, 100);
      telemetryPacket.battery = constrain(map(batteryVolt, 1750, 2100, 0, 100), 0, 100);  //Below 1750 mV map() goes negative and wraps in uint8_t
      //Serial.printf("%%: %u, mV: %u\r\n", /*batteryADC,*/ telemetryPacket.battery, batteryVolt);

      if(telemetryPacket.battery < LOW_BATTERY_THRESHOLD)
      {
        static bool ledStatus = 0;

        digitalWrite(BUILDIN_LED, ledStatus);
        ledStatus = !ledStatus;
      }

      esp_now_send(dongleAddress, (uint8_t *) &telemetryPacket, sizeof(telemetryPacket));

    telemetryTask.endTime = micros();
    telemetryTask.counter++;
    telemetryTask.duration = telemetryTask.endTime - telemetryTask.beginTime;
  }
}



void loopCount()
{
  //ledTask frequency counter
  if(ledTask.counter == 0)
  {
    ledTask.startCounterTime = micros();
  }
  if(micros() - ledTask.startCounterTime > 1000000)
  {
    ledTask.frequency = ledTask.counter;
    //Serial.println(ledTask.counter);
    ledTask.counter = 0;
  }

  //srTask frequency counter
  if(srTask.counter == 0)
  {
    srTask.startCounterTime = micros();
  }
  if(micros() - srTask.startCounterTime > 1000000)
  {
    srTask.frequency = srTask.counter;
    //Serial.println(srTask.counter);
    srTask.counter = 0;
  }

  //Task frequency counter
  if(espnowTask.counter == 0)
  {
    espnowTask.startCounterTime = micros();
  }
  if(micros() - espnowTask.startCounterTime > 1000000)
  {
    espnowTask.frequency = espnowTask.counter;
    //Serial.println(espnowTask.counter);
    espnowTask.counter = 0;
  }

  //reTask frequency counter
  if(reTask.counter == 0)
  {
    reTask.startCounterTime = micros();
  }
  if(micros() - reTask.startCounterTime > 1000000)
  {
    reTask.frequency = reTask.counter;
    //Serial.println(reTask.counter);
    reTask.counter = 0;
  }

  //uartTask frequency counter
  if(uartTask.counter == 0)
  {
    uartTask.startCounterTime = micros();
  }
  if(micros() - uartTask.startCounterTime > 1000000)
  {
    uartTask.frequency = uartTask.counter;
    //Serial.println(uartTask.counter);
    uartTask.counter = 0;
  }

  //cirqueTask frequency counter
  if(sideModuleTask.counter == 0)
  {
    sideModuleTask.startCounterTime = micros();
  }
  if(micros() - sideModuleTask.startCounterTime > 1000000)
  {
    sideModuleTask.frequency = sideModuleTask.counter;
    //Serial.println(sideModuleTask.counter);
    sideModuleTask.counter = 0;
  }
  
  //cirqueTask frequency counter
  if(telemetryTask.counter == 0)
  {
    telemetryTask.startCounterTime = micros();
  }
  if(micros() - telemetryTask.startCounterTime > 1000000)
  {
    telemetryTask.frequency = telemetryTask.counter;
    //Serial.println(telemetryTask.counter);
    telemetryTask.counter = 0;
  }
}

/* Typical task outline

  //------------------------------------------------------Task
  if(micros() - Task.beginTime >= Task.interval)
  {
    Task.beginTime = micros();
    Task.inBetweenTime = Task.beginTime - Task.endTime;

    **functions

    Task.endTime = micros();
    Task.counter++;
    Task.duration = Task.endTime - Task.beginTime;

  }

  //Task frequency counter
  if(Task.counter == 0)
  {
    Task.startCounterTime = micros();
  }
  if(micros() - Task.startCounterTime > 1000000)
  {
    Task.frequency = Task.counter;
    debug.println(Task.counter);
    Task.counter = 0;
  }

*/
