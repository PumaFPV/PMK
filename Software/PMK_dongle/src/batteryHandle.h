#ifndef BATTERYHANDLE_H
#define BATTERYHANDLE_H

#include "Arduino.h"
#include <memory>
#include "Adafruit_TinyUSB.h"
#include "ArduinoJson.h"
#include <Preferences.h>

#include "variables.h"
#include "config.h"
#include "pmk.h"



//--------------------------------------------------Define--------------------------------------------------
//One HID battery per device, report ID = RID_BATTERY_BASE + deviceID (0x10 to 0x17)
#define RID_BATTERY_BASE 0x10

#define HID_USAGE_GENERIC_DEVICE_BATTERY_STRENGTH 0x20

//Usage page + usage + collection + end collection
#define HID_REPORT_DESC_BATTERY_HEADER_SIZE 7
//Report ID + usage page + usage + logical min + logical max + report size + report count + input
#define HID_REPORT_DESC_BATTERY_SIZE 16
#define HID_REPORT_DESC_BATTERY_MAX_SIZE (HID_REPORT_DESC_BATTERY_HEADER_SIZE + HID_REPORT_DESC_BATTERY_SIZE * MAX_NUMBER_OF_DEVICES)

//Ignore ADC noise: only report changes of at least this many %, or reaching 0 / 100
#define BATTERY_DEAD_BAND 2
//Save the level to flash (NVS) when it moved by at least this many % since the last save
#define BATTERY_SAVE_DELTA 5
//Reported before the first telemetry when nothing is stored (never seen device)
#define BATTERY_DEFAULT_LEVEL 50
#define BATTERY_NO_STORED_LEVEL 0xFF



//--------------------------------------------------Variables--------------------------------------------------
//Fixed at boot, changing it needs a USB re-enumeration (restart)
bool hasBattery[MAX_NUMBER_OF_DEVICES] = {0};

//Written from the ESP-NOW callback, read from loop() and the USB task
volatile uint8_t batteryLevel[MAX_NUMBER_OF_DEVICES] = {0};
volatile bool batteryReceived[MAX_NUMBER_OF_DEVICES] = {0};
volatile bool batteryReportPending[MAX_NUMBER_OF_DEVICES] = {0};

//Last level saved in NVS, reported until the first telemetry
//The host must get a value when the battery appears, otherwise UPower ignores it until restarted
Preferences batteryPreferences;
uint8_t batteryStoredLevel[MAX_NUMBER_OF_DEVICES];

//TinyUSB keeps the pointer, must stay global
uint8_t hidReportDescriptor[sizeof(desc_hid_report) + HID_REPORT_DESC_BATTERY_MAX_SIZE];
uint16_t hidReportDescriptorLength = 0;



void readBatteryAttribute(const char* filename)
{
  File32 file = fatfs.open(filename, O_READ);
  if(!file)
  {
    Serial.printf("Failed to open %s for reading\r\n", filename);
    return;
  }

  size_t size = file.size();
  std::unique_ptr<char[]> buf(new char[size]);

  file.readBytes(buf.get(), size);
  file.close();

  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, buf.get(), size);
  if(error)
  {
    Serial.printf("Failed to parse %s\r\n", filename);
    return;
  }

  //Copy the values while doc is still alive
  const char* deviceIDString = doc["deviceID"];
  const char* isBatteryString = doc["isBattery"];

  if(deviceIDString == nullptr)
  {
    Serial.printf("No deviceID in %s\r\n", filename);
    return;
  }

  int deviceID = std::atoi(deviceIDString);
  bool isBattery = (isBatteryString != nullptr) && (strcmp(isBatteryString, "true") == 0);

  if(deviceID < 0 || deviceID >= MAX_NUMBER_OF_DEVICES)
  {
    Serial.printf("Warning: deviceID %d in %s is out of range (0 to %u), battery ignored\r\n", deviceID, filename, MAX_NUMBER_OF_DEVICES - 1);
    return;
  }

  if(isBattery)
  {
    hasBattery[deviceID] = true;
    Serial.printf("Battery enabled for device %d (report ID %u)\r\n", deviceID, RID_BATTERY_BASE + deviceID);
  }
}



void loadStoredBatteryLevels()
{
  batteryPreferences.begin("pmkBattery", false);

  for(uint8_t deviceID = 0; deviceID < MAX_NUMBER_OF_DEVICES; deviceID++)
  {
    char key[8];
    snprintf(key, sizeof(key), "level%u", deviceID);
    batteryStoredLevel[deviceID] = batteryPreferences.getUChar(key, BATTERY_NO_STORED_LEVEL);

    if(hasBattery[deviceID])
    {
      if(batteryStoredLevel[deviceID] == BATTERY_NO_STORED_LEVEL)
      {
        Serial.printf("Device %u: no stored battery level, using %u%% until first telemetry\r\n", deviceID, BATTERY_DEFAULT_LEVEL);
      }
      else
      {
        Serial.printf("Device %u: stored battery level %u%%\r\n", deviceID, batteryStoredLevel[deviceID]);
      }
    }
  }
}



//Called from loop(), never from the ESP-NOW callback (flash write)
void saveBatteryLevels()
{
  for(uint8_t deviceID = 0; deviceID < MAX_NUMBER_OF_DEVICES; deviceID++)
  {
    if(!hasBattery[deviceID] || !batteryReceived[deviceID])
    {
      continue;
    }

    uint8_t level = batteryLevel[deviceID];
    uint8_t stored = batteryStoredLevel[deviceID];
    uint8_t difference = level > stored ? level - stored : stored - level;

    if(stored == BATTERY_NO_STORED_LEVEL || difference >= BATTERY_SAVE_DELTA)
    {
      char key[8];
      snprintf(key, sizeof(key), "level%u", deviceID);
      batteryPreferences.putUChar(key, level);
      batteryStoredLevel[deviceID] = level;

      #ifdef DEBUG
      if(debug[4])
      {
        Serial.printf("Battery level saved: dId: %u, level: %u%%\r\n", deviceID, level);
      }
      #endif
    }
  }
}



void scanBatteryDevices()
{
  for(uint8_t deviceID = 0; deviceID < MAX_NUMBER_OF_DEVICES; deviceID++)
  {
    hasBattery[deviceID] = false;
  }

  File32 root = fatfs.open("/");
  File32 directory = root.openNextFile();
  while(directory)
  {
    char directoryName[32]; //At least 26 needed for System Volume Information
    directory.getName(directoryName, sizeof(directoryName));
    if(directory.isDirectory() && strcmp(directoryName, "System Volume Information"))
    {
      char filePath[72];
      snprintf(filePath, sizeof(filePath), "/%s/%s.json", directoryName, directoryName);
      readBatteryAttribute(filePath);
    }
    directory = root.openNextFile();
  }

  loadStoredBatteryLevels();
}



void buildHidReportDescriptor()
{
  memcpy(hidReportDescriptor, desc_hid_report, sizeof(desc_hid_report));
  hidReportDescriptorLength = sizeof(desc_hid_report);

  uint8_t batteryCount = 0;
  for(uint8_t deviceID = 0; deviceID < MAX_NUMBER_OF_DEVICES; deviceID++)
  {
    if(hasBattery[deviceID])
    {
      batteryCount++;
    }
  }

  if(batteryCount > 0)
  {
    uint8_t const header[] = {
      HID_USAGE_PAGE(HID_USAGE_PAGE_DESKTOP),
      HID_USAGE(HID_USAGE_DESKTOP_KEYBOARD),
      HID_COLLECTION(HID_COLLECTION_APPLICATION)
    };
    memcpy(hidReportDescriptor + hidReportDescriptorLength, header, sizeof(header));
    hidReportDescriptorLength += sizeof(header);

    for(uint8_t deviceID = 0; deviceID < MAX_NUMBER_OF_DEVICES; deviceID++)
    {
      if(!hasBattery[deviceID])
      {
        continue;
      }

      uint8_t reportID = RID_BATTERY_BASE + deviceID;
      uint8_t const batteryBlock[] = {
        HID_REPORT_ID(reportID)
        HID_USAGE_PAGE(HID_USAGE_PAGE_GENERIC_DEVICE),
        HID_USAGE(HID_USAGE_GENERIC_DEVICE_BATTERY_STRENGTH),
        HID_LOGICAL_MIN(0),
        HID_LOGICAL_MAX(100),
        HID_REPORT_SIZE(8),
        HID_REPORT_COUNT(1),
        HID_INPUT(HID_DATA | HID_VARIABLE | HID_ABSOLUTE)
      };
      memcpy(hidReportDescriptor + hidReportDescriptorLength, batteryBlock, sizeof(batteryBlock));
      hidReportDescriptorLength += sizeof(batteryBlock);
    }

    uint8_t const footer[] = {
      HID_COLLECTION_END
    };
    memcpy(hidReportDescriptor + hidReportDescriptorLength, footer, sizeof(footer));
    hidReportDescriptorLength += sizeof(footer);
  }

  Serial.printf("HID report descriptor: %u bytes, %u batteries\r\n", hidReportDescriptorLength, batteryCount);
}



//Called from the ESP-NOW callback: no USB work here, only store and flag
void handleBattery()
{
  uint8_t deviceID = telemetryPacket.deviceID;

  if(deviceID >= MAX_NUMBER_OF_DEVICES || !hasBattery[deviceID])
  {
    return;
  }

  uint8_t level = telemetryPacket.battery;
  if(level > 100)
  {
    level = 100;
  }

  uint8_t previous = batteryLevel[deviceID];
  uint8_t difference = level > previous ? level - previous : previous - level;
  bool reachedLimit = (level == 0 || level == 100) && level != previous;

  if(!batteryReceived[deviceID] || difference >= BATTERY_DEAD_BAND || reachedLimit)
  {
    batteryLevel[deviceID] = level;
    batteryReceived[deviceID] = true;  //Set after the level so GET_REPORT never reads a stale value
    batteryReportPending[deviceID] = true;
  }
}



//Called from telemetryTask in loop()
void sendBatteryReports()
{
  saveBatteryLevels();

  for(uint8_t deviceID = 0; deviceID < MAX_NUMBER_OF_DEVICES; deviceID++)
  {
    if(!batteryReportPending[deviceID])
    {
      continue;
    }

    if(!usb_hid.ready())
    {
      return; //Retry on next telemetryTask
    }

    uint8_t level = batteryLevel[deviceID];
    if(usb_hid.sendReport(RID_BATTERY_BASE + deviceID, &level, 1))
    {
      batteryReportPending[deviceID] = false;

      #ifdef DEBUG
      if(debug[4])
      {
        Serial.printf("Battery HID report: dId: %u, rID: %u, level: %u%%\r\n", deviceID, RID_BATTERY_BASE + deviceID, level);
      }
      #endif
    }
    else
    {
      #ifdef DEBUG
      if(debug[4])
      {
        Serial.printf("Battery HID report failed: dId: %u\r\n", deviceID);
      }
      #endif
    }
  }
}



//GET_REPORT from the host (kernel polls the battery with it)
//TinyUSB already wrote the report ID, only write the payload
uint16_t hid_get_report_callback(uint8_t report_id, hid_report_type_t report_type, uint8_t* buffer, uint16_t reqlen)
{
  if(report_type != HID_REPORT_TYPE_INPUT || report_id < RID_BATTERY_BASE || report_id >= RID_BATTERY_BASE + MAX_NUMBER_OF_DEVICES || reqlen < 1)
  {
    return 0;
  }

  uint8_t deviceID = report_id - RID_BATTERY_BASE;

  if(!hasBattery[deviceID])
  {
    return 0;
  }

  //Always answer with a value: without one at enumeration, UPower never picks the battery up
  if(batteryReceived[deviceID])
  {
    buffer[0] = batteryLevel[deviceID];
  }
  else if(batteryStoredLevel[deviceID] != BATTERY_NO_STORED_LEVEL)
  {
    buffer[0] = batteryStoredLevel[deviceID];
  }
  else
  {
    buffer[0] = BATTERY_DEFAULT_LEVEL;
  }
  return 1;
}



#endif
