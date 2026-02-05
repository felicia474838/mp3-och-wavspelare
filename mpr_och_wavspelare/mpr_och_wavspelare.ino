/*
* Name: wav- och mp3-spelare
* Author: Felicia Gunnarsson
* Date: 2026-01-27 
* Description: Detta är en wav- och mp3-spelare, som spelar ljud via bluetoth. den har flera olika funktioner, bland annat shuffle och spellistor. i modulen jag använder finns bland annat en touch display och sd-korts läsare inbyggda. Jag satte även på ett lipo-batteri. 
*/



//libs
#include "BluetoothA2DPSource.h"
#include "MP3DecoderHelix.h"
#include "esp_sleep.h"
#include <SD.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <Wire.h>

using namespace libhelix;


//definar pins
#define SD_CS 5
#define BAT_PIN 39
#define TOUCH_SDA 33
#define TOUCH_SCL 32
#define CST816S_ADDR 0x15
#define VOLUME_BOOST_WAV 3
#define VOLUME_BOOST_MP3 3 


BluetoothA2DPSource a2dp_source;
TFT_eSPI tft = TFT_eSPI();

File audioFile;

bool isPlaying = false;
bool isPaused = false;
bool isMP3 = false;
bool hasPlayedBefore = false;
bool shuffle_btn = false;
bool inMenu = true;
bool requestNext = false;
bool requestPrev = false;

int volume = 30;

String tracks[50];
int trackCount = 0;
int currentTrack = 0;


String folders[20];

int folderCount = 0;

String currentFolder = "/";

int menuScroll = 0;

int cachedBatteryPercent = 0;

unsigned long lastBatteryUpdate = 0;



#define PCM_BUFFER_SIZE 16384
int16_t pcmBuffer[PCM_BUFFER_SIZE];
volatile int pcmWriteIdx = 0;
volatile int pcmReadIdx = 0;
volatile int pcmAvailable = 0;

MP3DecoderHelix mp3;

uint8_t fileBuffer[1024];

TaskHandle_t decoderTaskHandle = NULL;
SemaphoreHandle_t fileMutex;

//boostar volymen, då den var ganska låg innan
int16_t amplifySample(int16_t sample, int boost) {
    int32_t amplified = (int32_t)sample * boost;
    if (amplified > 32767) amplified = 32767;
    if (amplified < -32768) amplified = -32768;
    return (int16_t)amplified;
}


//denna funktionen tar mp3 buffern, och sparar den
void mp3DataCallback(MP3FrameInfo &info, int16_t *pwm_buffer, size_t len, void *ref) {
    for (size_t i = 0; i < len && pcmAvailable < PCM_BUFFER_SIZE - 2; i++) {
        pcmBuffer[pcmWriteIdx] = pwm_buffer[i];
        pcmWriteIdx = (pcmWriteIdx + 1) % PCM_BUFFER_SIZE;
        pcmAvailable++;
    }
}


//decodar mp3
void decoderTask(void *param) {
    uint8_t localBuffer[512];
    
    while (true) {
        if (isPlaying && !isPaused && isMP3) {
            if (pcmAvailable < PCM_BUFFER_SIZE - 4096) {
                if (xSemaphoreTake(fileMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
                    if (audioFile && audioFile.available()) {
                        int bytesRead = audioFile.read(localBuffer, 512);
                        xSemaphoreGive(fileMutex);
                        if (bytesRead > 0) {
                            mp3.write(localBuffer, bytesRead);
                        }
                    } else {
                        xSemaphoreGive(fileMutex);
                    }
                }
            }
        }
        vTaskDelay(1);
    }
}


//räknar ut batterinivå
int getBatteryPercent() {
    int raw = analogRead(BAT_PIN);
    float multiplier = 1.7;
    float voltage = (raw / 4095.0) * 3.3 * multiplier;
    int percent = (voltage - 3.0) / (4.2 - 3.0) * 100;
    if (percent > 100) percent = 100;
    if (percent < 0) percent = 0;
    return percent;
}


//printar batterinivån på displayen
void updateBatteryDisplay() {
    cachedBatteryPercent = getBatteryPercent();
    
    tft.fillRect(170, 270, 70, 25, TFT_BLACK);
    tft.setTextSize(2);
    tft.setCursor(170, 272);
    
    if (cachedBatteryPercent > 50) {
        tft.setTextColor(TFT_GREEN);
    } else if (cachedBatteryPercent > 20) {
        tft.setTextColor(TFT_YELLOW);
    } else {
        tft.setTextColor(TFT_RED);
    }
    
    tft.print(cachedBatteryPercent);
    tft.println("%");
}


//ger data frames til bluetooth channel 1 och 2 står för vänster och höger hörlur. 
int32_t get_data_frames(Frame *frame, int32_t frame_count) {
    if (!isPlaying || isPaused) {
        for (int i = 0; i < frame_count; i++) {
            frame[i].channel1 = 0;
            frame[i].channel2 = 0;
        }
        delay(1);
        return frame_count;
    }



    //kollar om det är mp3 eller wav, och skickar det när bluetooth  frågar om det. den kollar också om låten är slut
    if (isMP3) {
        for (int i = 0; i < frame_count; i++) {
            if (pcmAvailable >= 2) {
                frame[i].channel1 = amplifySample(pcmBuffer[pcmReadIdx], VOLUME_BOOST_MP3);
                pcmReadIdx = (pcmReadIdx + 1) % PCM_BUFFER_SIZE;
                frame[i].channel2 = amplifySample(pcmBuffer[pcmReadIdx], VOLUME_BOOST_MP3);
                pcmReadIdx = (pcmReadIdx + 1) % PCM_BUFFER_SIZE;
                pcmAvailable -= 2;
            } else {
                frame[i].channel1 = 0;
                frame[i].channel2 = 0;
            }
        }
        
        if (!audioFile.available() && pcmAvailable < 4) {
            requestNext = true;
        }
    } else {
        if (!audioFile.available()) {
            for (int i = 0; i < frame_count; i++) {
                frame[i].channel1 = 0;
                frame[i].channel2 = 0;
            }
            requestNext = true;
            delay(1);
            return frame_count;
        }
        
        int bytesToRead = frame_count * sizeof(Frame);
        int bytesRead = audioFile.read((uint8_t*)frame, bytesToRead);
        int framesRead = bytesRead / sizeof(Frame);
        
        for (int i = 0; i < framesRead; i++) {
            frame[i].channel1 = amplifySample(frame[i].channel1, VOLUME_BOOST_WAV);
            frame[i].channel2 = amplifySample(frame[i].channel2, VOLUME_BOOST_WAV);
        }
        
        for (int i = framesRead; i < frame_count; i++) {
            frame[i].channel1 = 0;
            frame[i].channel2 = 0;
        }
    }
    
    delay(1);
    return frame_count;
}


//öppnar foldern på sd kortet, och sparar det som spellistor
void loadFolderList() {
    File root = SD.open("/");
    folderCount = 0;
    
    folders[folderCount] = "/";
    folderCount++;
    
    while (true) {
        File entry = root.openNextFile();
        if (!entry) break;
        
        if (entry.isDirectory()) {
            String name = entry.name();
            if (!name.startsWith(".")) {
                folders[folderCount] = "/" + name;
                folderCount++;
                if (folderCount >= 20) break;
            }
        }
        entry.close();
    }
    root.close();
}


//kollar låtarna på mapparna/spellistorna
void loadTrackList(String folder) {
    currentFolder = folder;
    File dir = SD.open(folder);
    trackCount = 0;
    
    while (true) {
        File entry = dir.openNextFile();
        if (!entry) break;
        
        String name = entry.name();
        if (name.endsWith(".wav") || name.endsWith(".WAV") ||
            name.endsWith(".mp3") || name.endsWith(".MP3")) {
            if (folder == "/") {
                tracks[trackCount] = "/" + name;
            } else {
                tracks[trackCount] = folder + "/" + name;
            }
            trackCount++;
            if (trackCount >= 50) break;
        }
        entry.close();
    }
    dir.close();
}

//Gör att man kan stänga av den. Reset gör att den "vaknar" igen, då den resetar den till orginella tillståndet innan shutdown
void shutDown() {
    isPlaying = false;
    isPaused = true;
    
    if (audioFile) {
        audioFile.close();
    }
    
    tft.fillScreen(TFT_BLACK);
    tft.setTextColor(TFT_WHITE);
    tft.setTextSize(2);
    tft.setCursor(50, 100);
    tft.println("Shutting down...");
    tft.setTextSize(1);
    tft.setCursor(40, 140);
    tft.println("Press RESET to wake up");
    
    delay(2000);
    
    digitalWrite(27, LOW);
    
    esp_deep_sleep_start();
}


//kollar touchen, den returnar true om man rör skärmen, och vilka koordinater man rörde den på. 
bool readTouch(uint16_t *x, uint16_t *y) {
    Wire.beginTransmission(CST816S_ADDR);
    Wire.write(0x01);
    Wire.endTransmission(false);
    
    Wire.requestFrom(CST816S_ADDR, 6);
    if (Wire.available() >= 6) {
        uint8_t gesture = Wire.read();
        uint8_t points = Wire.read();
        uint8_t xHigh = Wire.read();
        uint8_t xLow = Wire.read();
        uint8_t yHigh = Wire.read();
        uint8_t yLow = Wire.read();
        
        if (points > 0) {
            *x = ((xHigh & 0x0F) << 8) | xLow;
            *y = ((yHigh & 0x0F) << 8) | yLow;
            return true;
        }
    }
    return false;
}

//printar menyn på skärmen. Detta är där man kan välja spellista och stänga av den. 
void showMenu() {
    tft.fillScreen(TFT_BLACK);
    
    tft.setTextColor(TFT_CYAN);
    tft.setTextSize(2);
    tft.setCursor(30, 10);
    tft.println("SELECT PLAYLIST");
    
    tft.drawLine(0, 35, 240, 35, TFT_WHITE);
    
    tft.setTextSize(2);
    int yPos = 45;
    int maxVisible = 6;
    
    for (int i = menuScroll; i < folderCount && i < menuScroll + maxVisible; i++) {
        if (i % 2 == 0) {
            tft.fillRect(0, yPos, 240, 35, 0x1082);
        }
        
        tft.setTextColor(TFT_WHITE);
        tft.setCursor(10, yPos + 8);
        
        String displayName;
        if (folders[i] == "/") {
            displayName = "No Playlist";
            tft.setTextColor(TFT_WHITE);
        } else {
            displayName = folders[i];
            displayName.replace("/", "");
        }
        
        if (displayName.length() > 18) {
            displayName = displayName.substring(0, 15) + "...";
        }
        
        tft.println(displayName);
        yPos += 35;
    }
    
    if (menuScroll > 0) {
        tft.setTextColor(TFT_WHITE);
        tft.setCursor(220, 45);
        tft.print("^");
    }
    if (menuScroll + maxVisible < folderCount) {
        tft.setTextColor(TFT_GREEN);
        tft.setCursor(220, 250);
        tft.print("v");
    }
    
    tft.drawLine(0, 280, 240, 280, TFT_WHITE);
    tft.setTextSize(1);
    tft.setTextColor(TFT_GREEN);
    tft.setCursor(10, 290);
    tft.printf("%d playlists found", folderCount);
    
    tft.setTextColor(TFT_WHITE);
    tft.setCursor(10, 305);
    tft.println("Use WAV or MP3!");
    
    if (hasPlayedBefore) {
        tft.fillRect(130, 290, 50, 25, TFT_DARKGREY);
        tft.setTextColor(TFT_WHITE);
        tft.setTextSize(1);
        tft.setCursor(138, 298);
        tft.print("BACK");
    }
    
    tft.fillRect(190, 290, 45, 25, TFT_DARKGREY);
    tft.setTextColor(TFT_WHITE);
    tft.setTextSize(1);
    tft.setCursor(200, 298);
    tft.print("OFF");
}


//kollar hur lång låten är, det behövs för progress baren
int TrackDuration() {
    if (!audioFile) return 0;
    
    if (isMP3) {
        return audioFile.size() / 16000;
    } else {
        long dataSize = audioFile.size() - 44;
        return dataSize / 176400;
    }
}


//behövs också för progressbaren, denna funktionen kollar hur långt man har lyssnat i låten. 
int CurrentTime() {
    if (!audioFile) return 0;
    
    if (isMP3) {
        return audioFile.position() / 16000;
    } else {
        long currentPos = audioFile.position() - 44;
        return currentPos / 176400;
    }
}


//Denna funktionen uppdaterar progress baren på displayen
void updateProgressBar() {
    tft.fillRect(10, 200, 220, 5, TFT_DARKGREY);
    int BarWidth = map(CurrentTime(), 0, TrackDuration(), 0, 220);
    tft.fillRect(10, 200, BarWidth, 5, TFT_GREEN);
}

//uppdatterar volymen på displayen
void updateVolumeDisplay() {
    tft.fillRect(60, 10, 120, 35, TFT_BLACK);
    tft.drawRect(60, 15, 120, 20, TFT_WHITE);
    
    int barWidth = (volume * 116) / 100;
    uint16_t color = TFT_GREEN;
    if (volume > 80) color = TFT_RED;
    
    tft.fillRect(62, 17, barWidth, 16, color);
    
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.setTextSize(1);
    tft.setCursor(100, 40);
    tft.printf("%3d%%", volume);
}

//Denna funktionen printar "main screenen" på displayen, det är den som visas när man lyssnar. 
void updatePlayerDisplay() {
    tft.fillScreen(TFT_BLACK);
    
    tft.fillRect(10, 10, 40, 35, TFT_DARKGREY);
    tft.setTextColor(TFT_WHITE);
    tft.setTextSize(2);
    tft.setCursor(22, 18);
    tft.print("-");
    
    tft.fillRect(190, 10, 40, 35, TFT_DARKGREY);
    tft.setCursor(202, 18);
    tft.print("+");
    
    updateVolumeDisplay();
    
    tft.setTextSize(1);
    tft.setCursor(10, 55);
    if (isMP3) {
        tft.setTextColor(TFT_GREEN);
        tft.print("[MP3]");
    } else {
        tft.setTextColor(TFT_CYAN);
        tft.print("[WAV]");
    }
    
    tft.setTextColor(TFT_GREEN);
    tft.setCursor(50, 55);
    String folderDisplay = currentFolder;
    if (folderDisplay == "/") folderDisplay = "All Songs";
    folderDisplay.replace("/", "");
    tft.printf("Playlist: %s", folderDisplay.c_str());
    
    tft.setTextColor(TFT_WHITE);
    tft.setCursor(10, 70);
    tft.println("Now Playing:");
    
    tft.setTextColor(TFT_CYAN);
    tft.setCursor(10, 85);
    
    String name = tracks[currentTrack];
    int lastSlash = name.lastIndexOf('/');
    if (lastSlash >= 0) name = name.substring(lastSlash + 1);
    name.replace(".wav", "");
    name.replace(".WAV", "");
    name.replace(".mp3", "");
    name.replace(".MP3", "");
    if (name.length() > 28) {
        name = name.substring(0, 25) + "...";
    }
    tft.println(name);
    
    tft.setTextColor(TFT_WHITE);
    tft.setCursor(10, 100);
    tft.printf("Track %d of %d", currentTrack + 1, trackCount);
    
    tft.setTextSize(3);
    tft.setCursor(50, 130);
    if (isPaused) {
        tft.setTextColor(TFT_RED);
        tft.println("PAUSED");
    } else {
        tft.setTextColor(TFT_GREEN);
        tft.println("PLAYING");
    }
    
    tft.fillRect(85, 170, 70, 25, TFT_GREEN);
    tft.setTextColor(TFT_BLACK);
    tft.setTextSize(1);
    tft.setCursor(105, 177);
    tft.print("MENU");
    
    tft.setTextSize(2);
    
    tft.fillRect(10, 215, 60, 40, TFT_DARKGREY);
    tft.setTextColor(TFT_WHITE);
    tft.setCursor(22, 227);
    tft.print("<<");
    
    tft.fillRect(90, 215, 60, 40, TFT_DARKGREY);
    tft.setCursor(102, 227);
    tft.print(isPaused ? "|>" : "||");
    
    tft.fillRect(170, 215, 60, 40, TFT_DARKGREY);
    tft.setTextColor(TFT_WHITE);
    tft.setCursor(182, 227);
    tft.print(">>");
    
    tft.setTextSize(2);
    tft.setCursor(10, 270);
    if (shuffle_btn) {
        tft.setTextColor(TFT_GREEN);
    } else {
        tft.setTextColor(TFT_RED);
    }
    tft.println("SHUFFLE");
    
    updateBatteryDisplay();
}

//Denna funktionen öppnar låtarna, kollar om det är mp3 eller wav, förbereder låtarna(till exempel startar den decodern om det är mp3), och gör att första låten spelas efter första
void openTrack(int index) {
    isPaused = true;   
    delay(50);         
    
    xSemaphoreTake(fileMutex, portMAX_DELAY);
    
    if (audioFile) {
        audioFile.close();
    }
    
    pcmWriteIdx = 0;
    pcmReadIdx = 0;
    pcmAvailable = 0;
    
    if (trackCount == 0) {
        isPlaying = false;
        xSemaphoreGive(fileMutex);
        return;
    }
    
    if (index < 0) index = trackCount - 1;
    if (index >= trackCount) index = 0;
    
    currentTrack = index;
    audioFile = SD.open(tracks[currentTrack]);
    
    if (audioFile) {
        String name = tracks[currentTrack];
        
        if (name.endsWith(".mp3") || name.endsWith(".MP3")) {
            isMP3 = true;
            mp3.begin();
            xSemaphoreGive(fileMutex);
            delay(100);
        } else {
            isMP3 = false;
            audioFile.seek(44);
            xSemaphoreGive(fileMutex);
        }
        
        isPlaying = true;
        isPaused = false;
        hasPlayedBefore = true;
        updatePlayerDisplay();
    } else {
        isPlaying = false;
        xSemaphoreGive(fileMutex);
    }
}

//detta är knappen för paus
void togglePause() {
    isPaused = !isPaused;
    updatePlayerDisplay();
}

//Denna funktionen gör att volymen byts, det printas på displayen i en funktion ovan. 
void setVolume(int newVol) {
    if (newVol < 0) newVol = 0;
    if (newVol > 100) newVol = 100;
    volume = newVol;
    a2dp_source.set_volume(volume);
    updateVolumeDisplay();
}

//denna funktionen tar emot touch på menyn, och bestämmer vad som ska göras. 
void handleMenuTouch() {
    static bool wasTouched = false;
    static unsigned long lastTouch = 0;
    
    uint16_t x, y;
    bool touched = readTouch(&x, &y);
    
    if (touched && !wasTouched && (millis() - lastTouch > 300)) {
        lastTouch = millis();
        
        if (y >= 290) {
            if (hasPlayedBefore && x >= 130 && x <= 180) {
                inMenu = false;
                updatePlayerDisplay();
                return;
            }
            
            if (x >= 190) {
                shutDown();
                return;
            }
        }
        
        if (y < 50 && x > 200 && menuScroll > 0) {
            menuScroll--;
            showMenu();
            return;
        }
        
        if (y > 250 && y < 280 && x > 200 && menuScroll + 6 < folderCount) {
            menuScroll++;
            showMenu();
            return;
        }
        
        if (y >= 45 && y <= 255) {
            int index = menuScroll + (y - 45) / 35;
            if (index < folderCount) {
                loadTrackList(folders[index]);
                
                if (trackCount > 0) {
                    inMenu = false;
                    openTrack(0);
                } else {
                    tft.fillRect(10, 290, 120, 20, TFT_BLACK);
                    tft.setTextColor(TFT_RED);
                    tft.setTextSize(1);
                    tft.setCursor(10, 290);
                    tft.println("No audio files!");
                }
            }
        }
    }
    
    wasTouched = touched;
}


//denna funktionen hanterar touchen på "main" skärmen, alltså skärmen då musik spelas, och bestämmer vad som ska göras. 
void handlePlayerTouch() {
    static bool wasTouched = false;
    static unsigned long lastTouch = 0;
    
    uint16_t x, y;
    bool touched = readTouch(&x, &y);
    
    if (touched && !wasTouched && (millis() - lastTouch > 300)) {
        lastTouch = millis();
        
        if (y <= 50) {
            if (x <= 60) {
                setVolume(volume - 10);
            } else if (x >= 180) {
                setVolume(volume + 10);
            }
        }
        else if (y >= 170 && y <= 200 && x >= 85 && x <= 155) {
            inMenu = true;
            showMenu();
        }
        else if (y >= 215 && y <= 255) {
            if (x >= 10 && x <= 70) {
                requestPrev = true;
            } else if (x >= 90 && x <= 150) {
                togglePause();
            } else if (x >= 170 && x <= 230) {
                requestNext = true;
            }
        }
        else if (y >= 260 && y <= 290 && x <= 100) {
            shuffle_btn = !shuffle_btn;  
            updatePlayerDisplay();       
        }
    }
    
    wasTouched = touched;
}


//Detta är setup funktionen, här initializar jag några delar, som exempelvis tft
void setup() {
    pinMode(27, OUTPUT);
    digitalWrite(27, HIGH);
    
    tft.init();
    tft.setRotation(0);
    tft.fillScreen(TFT_BLACK);
    tft.setTextColor(TFT_WHITE);
    tft.setTextSize(2);
    tft.setCursor(10, 10);
    tft.println("Starting...");
    
    Wire.begin(TOUCH_SDA, TOUCH_SCL);
    
    mp3.setDataCallback(mp3DataCallback);
    
    fileMutex = xSemaphoreCreateMutex();
    
    tft.setCursor(10, 40);
    tft.println("SD card...");
    
    if (!SD.begin(SD_CS)) {
        tft.setTextColor(TFT_RED);
        tft.println("SD FAILED!");
        while(1) delay(100);
    }
    
    tft.setCursor(10, 70);
    tft.println("Scanning...");
    loadFolderList();
    
    tft.setCursor(10, 100);
    tft.println("Bluetooth...");
    tft.setTextSize(1);
    tft.setCursor(10, 130);
    tft.println("Put headphones in pairing mode!");
    
    //bluetooth
    a2dp_source.set_auto_reconnect(true);
    a2dp_source.set_data_callback_in_frames(get_data_frames); //att den skakalla denna funktionen
    a2dp_source.set_volume(volume); //volymen
    a2dp_source.start("Space Travel 2"); //namnet på hörlurarna/det den ska streama till. i detta fallet heter hörlurarna jag använder space travel 2
    
    //vilken core som används till vilken uppgift, modulen jag använder har 2 cores. detta betyder att jag använder core 0 till att decoda mp3, och att den har en låg prio(1), så att andra funktioner funkar med. 
    xTaskCreatePinnedToCore(
        decoderTask,
        "MP3Decoder",
        4096,
        NULL,
        1,
        &decoderTaskHandle,
        0
    );
    
    cachedBatteryPercent = getBatteryPercent();
    
    inMenu = true;
    showMenu();
}


//detta är "main" loopen där jag skriver vilka funktioner som ska användas. 
void loop() {
    static unsigned long lastProgressUpdate = 0;
    if (!inMenu && isPlaying && !isPaused && (millis() - lastProgressUpdate > 1000)) {
        updateProgressBar();
        lastProgressUpdate = millis();
    }
    
    if (!inMenu && (millis() - lastBatteryUpdate > 30000)) {
        updateBatteryDisplay();
        lastBatteryUpdate = millis();
    }
    
    if (inMenu) {
        handleMenuTouch();
    } else {
        if (requestNext) {
            requestNext = false;
            if (shuffle_btn) {
                openTrack(random(0, trackCount));
            } else {
                openTrack(currentTrack + 1);
            }
        }
        
        if (requestPrev) {
            requestPrev = false;
            openTrack(currentTrack - 1);
        }
        
        handlePlayerTouch();
    }
    
    delay(10);
}