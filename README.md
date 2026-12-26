# Robi_server
Desktop Assistant
IT is a multifunctional desktop assistant prototype based on artificial intelligence. It was created as part of my graduation thesis at TalTech Virumaa College.
The main idea of the project is to create a useful and easy-to-use device that helps people, especially older adults, with everyday tasks. It can be controlled using a touchscreen, voice commands or a physical button.

Main features
- Time, date, calendar and weather information
- Timer and stopwatch
- Room temperature, humidity and light monitoring
- Indoor environment alerts
- Estimated heart rate and blood oxygen saturation (SpO₂)
- Medication reminders and notes
- AI voice assistant with text and spoken responses
- Wi-Fi connection settings
  
Hardware
Component	Purpose
ESP32-3248S035	Touchscreen and user interface
ESP32 DevKit	Sensor and audio control
DHT11	Temperature and humidity
BH1750	Light level
MAX30102	Heart rate and SpO₂ estimation
DS3231	Real-time clock
MAX9814	Microphone
MAX98357A and 3 W speaker	Audio output
LED and push button	Notifications and activation
18650 battery and Battery Shield V8	Power supply
  
Software and design
- Arduino IDE and C++ – ESP32 firmware
- Python and FastAPI – server application
- Render – cloud hosting
- OpenAI API – speech recognition, AI responses and speech synthesis
- Autodesk Fusion – 3D enclosure design
  
The OpenAI API key is configured on the server using environment variables and is not included in this README.

Future development
- Design a custom PCB
- Improve battery life and audio quality
- Improve sensor accuracy
- Add more AI and offline functions
- Test the device with its intended users

Robi is a prototype, not a medical device. Some functions require an internet connection and further testing.
Author
Karina Piir
 

Graduation thesis: Prototype of a multifunctional desktop assistant based on artificial intelligence

Supervisor: Sergei Pavlov
