# 📡 ESP32-S3 RFFE & I2C Protocol Scanner

A dual-protocol diagnostic tool for hardware hackers and mobile repair technicians. Designed specifically to troubleshoot "No Service" / "No Signal" issues on Android devices by scanning the MIPI RFFE (RF Front-End) bus, while also retaining full I2C scanning capabilities.

Standard tools like Bus Pirate do not support RFFE. This firmware bit-bangs the exact RFFE frame structure (SSC, USID, Parity, Bus Park) to directly communicate with Power Amplifiers (PAs), LNAs, and Antenna Tuners.
# ✨ Features

    RFFE Scanner: Automatically scans all 16 possible USIDs (0x0 to 0xF).
    RFFE Analysis: Reads Reg0 (BCS) and Reg1, automatically checking for Error Flags, Calibration status, and Enable states.
    Repair Priority Engine: Tells you exactly which IC is dead and what to replace first based on the device tree.
    I2C Scanner: Standard 0x01-0x7F bus scan for general troubleshooting.
    I2C Read/Write/Dump: Bus Pirate-style manual register manipulation.
    Dual Interface: Control everything via a sleek Web UI (WiFi Access Point) OR Serial Console.

# 🛠️ Hardware Required

    ESP32-S3 DevKit (Tested on ESP32-S3-WROOM-1-N16R8)
    Bi-directional Logic Level Shifter (e.g., TXS0108E or TXB0108)
        Crucial: Android RFFE/I2C buses run at 1.8V, ESP32 runs at 3.3V.
    Target Android PCB (Powered ON)

# 📌 Wiring Diagram

RFFE Connection (1.8V Bus)

ESP32-S3 (3.3V)       
Level Shifter     
Target Device


# 💻 Software Setup (PlatformIO) 

This project uses PlatformIO for VS Code. It is optimized for the N16R8 (16MB Flash / 8MB PSRAM) variant. 
Step 1: Add Custom Board Definition 

Because standard PlatformIO lacks the exact N16R8 variant, create a custom board file: 

     Windows: C:\Users\<YourUser>\.platformio\boards\esp32-s3-devkitc1-n16r8.json
     Linux/Mac: ~/.platformio/boards/esp32-s3-devkitc1-n16r8.json
     

Paste this JSON into the file: 
```bash
{
  "build": {
    "arduino": { "partitions": "default_16MB.csv", "memory_type": "qio_opi" },
    "core": "esp32",
    "extra_flags": ["-DARDUINO_ESP32S3_DEV","-DARDUINO_RUNNING_CORE=1","-DARDUINO_EVENT_RUNNING_CORE=1","-DBOARD_HAS_PSRAM"],
    "f_cpu": "240000000L", "f_flash": "80000000L", "flash_mode": "qio", "psram_type": "opi",
    "mcu": "esp32s3", "variant": "esp32s3"
  },
  "connectivity": ["wifi", "bluetooth"],
  "debug": { "default_tool": "esp-builtin", "onboard_tools": ["esp-builtin"], "openocd_target": "esp32s3.cfg" },
  "frameworks": ["arduino", "espidf"],
  "platforms": ["espressif32"],
  "name": "ESP32-S3-DevKitC-1-N16R8 (16MB Flash QD, 8MB PSRAM OPI)",
  "upload": { "flash_size": "16MB", "maximum_ram_size": 327680, "maximum_size": 16777216, "require_upload_port": true, "speed": 921600 },
  "url": "https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/hw-reference/esp32s3/user-guide-devkitc-1.html",
  "vendor": "Espressif"
}
```

Step 2: Clone & Build 

    Open the project folder in VS Code. 
    Let PlatformIO install dependencies automatically (defined in platformio.ini). 
    Click the ✔ (Build) button at the bottom. 
    Click the → (Upload) button to flash. 

If you have a dual-USB N16R8 board, use the port labeled "COM" for uploading, not "USB". 

# 🚀 How to Access 
1. Via WiFi (Web Interface) 

Once powered, the ESP32 creates a WiFi Access Point: 

     SSID: RFFE_I2C_Scanner
     Password: 12345678
     URL: Open your browser and go to http://192.168.4.1
     

2. 🔗 Via Serial Console 

Connect via USB (115200 baud, CR+LF line endings).
Tools: VS Code Monitor, PuTTY, TeraTerm, Arduino IDE. 

# 🌐 Web Interface 

     RFFE Tab: Click "Scan RFFE" to populate the device grid. Use the manual read boxes to query specific registers.
     I2C Tab: Click "Scan I2C" to see connected devices. Use the Read/Write/Dump tools for manual interaction.
     

# 💎 Usage
 Type
 ```
 Help
```

# 📜 Note

This project is genrated with help of AI. Use it at your own risk. I am not responsible if you brick your phone or short out your ESP32. Always double-check wiring before powering on.
