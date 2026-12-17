#include "Inkplate.h"
#include "WiFi.h"
#include "time.h"
#include "sys/time.h"
#include "driver/rtc_io.h"

Inkplate display(INKPLATE_3BIT);

// ======== CHANGE THESE ========
const char* WIFI_SSID = "wifinetwork";
const char* WIFI_PASS = "wifipassword";

const char* IMAGE_URL =
  "https://raw.githubusercontent.com/gdonadio/sky_map/main/output/sky_map_bw.png";

const char* TZ_INFO = "EST5EDT,M3.2.0/2,M11.1.0/2";
// ==============================

// Local times to show the new map. cron-job.org makes the sunrise map at
// 4:30 AM and the sunset map at 1:30 PM, so both are ready in time.
const int REFRESH_TIMES[][2] = {{5, 30}, {16, 30}};
const int NUM_REFRESH_TIMES = sizeof(REFRESH_TIMES) / sizeof(REFRESH_TIMES[0]);

const int RETRY_MINUTES = 10;    // after a failed load, try again this much later...
const int MAX_RETRIES = 6;       // ...up to this many times, then wait for the next refresh time
const int PREWAKE_MINUTES = 30;  // wake this long before each refresh to correct the clock

// How it saves battery: the board deep-sleeps between refreshes (about 25 uA)
// and the e-ink screen keeps the picture with no power. Each wake runs setup()
// from the top; only RTC_DATA_ATTR variables survive sleep.
//
// The sleep timer can drift by several minutes over 11-13 hours, so the board
// wakes once PREWAKE_MINUTES early, re-syncs the clock over Wi-Fi, and then
// sleeps the last stretch to land on time.

RTC_DATA_ATTR long lastLoadedSlot = -1;  // which refresh was last shown
RTC_DATA_ATTR int failedTries = 0;

// A number for the most recent refresh time that has passed, e.g. "today 16:30".
// Before 5:30 AM this is yesterday's 16:30.
long currentSlot(const struct tm& t)
{
  int nowMinutes = t.tm_hour * 60 + t.tm_min;
  int slot = -1;
  for (int i = 0; i < NUM_REFRESH_TIMES; i++)
  {
    if (nowMinutes >= REFRESH_TIMES[i][0] * 60 + REFRESH_TIMES[i][1]) slot = i;
  }
  long day = (long)t.tm_year * 400 + t.tm_yday;
  return day * NUM_REFRESH_TIMES + slot;
}

long secondsUntilNextRefresh(const struct tm& t)
{
  long nowSeconds = t.tm_hour * 3600L + t.tm_min * 60L + t.tm_sec;
  long best = 2 * 86400L;
  for (int i = 0; i < NUM_REFRESH_TIMES; i++)
  {
    long d = REFRESH_TIMES[i][0] * 3600L + REFRESH_TIMES[i][1] * 60L - nowSeconds;
    if (d <= 0) d += 86400L;
    if (d < best) best = d;
  }
  return best;
}

void showMessage(const char* msg)
{
  display.clearDisplay();
  display.setTextSize(2);
  display.setCursor(20, 40);
  display.println(msg);
  display.display();
}

void goToSleep(long seconds)
{
  if (seconds < 60) seconds = 60;
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  // Uncomment if your Inkplate is older than Aug 2021 (saves power in sleep):
  // rtc_gpio_isolate(GPIO_NUM_12);
  esp_sleep_enable_timer_wakeup((uint64_t)seconds * 1000000ULL);
  esp_deep_sleep_start();  // the program stops here; the next wake starts setup() again
}

bool connectWifi()
{
  WiFi.mode(WIFI_MODE_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++)  // up to 30 s
  {
    delay(500);
  }
  return WiFi.status() == WL_CONNECTED;
}

// Gets the real time over the internet. The clock is zeroed first because
// after deep sleep it still holds the old (drifted) time, which would
// otherwise look like a successful sync.
bool syncClock(struct tm& timeinfo)
{
  struct timeval zero = {0, 0};
  settimeofday(&zero, NULL);
  configTzTime(TZ_INFO, "pool.ntp.org", "time.nist.gov");

  for (int i = 0; i < 40; i++)  // up to 20 s
  {
    time_t now = time(NULL);
    if (now > 1700000000)  // any time after 2023 means the sync worked
    {
      localtime_r(&now, &timeinfo);
      return true;
    }
    delay(500);
  }
  return false;
}

// Downloads the map and refreshes the screen. If the download fails the
// screen is left alone, so the previous map stays up.
bool loadImage()
{
  display.clearDisplay();
  bool ok = display.image.draw(IMAGE_URL, 0, 0, false, false);
  if (ok) display.display();
  return ok;
}

void setup()
{
  display.begin();

  // Freshly powered on or reset (not waking from sleep): show the map right away.
  bool firstBoot = esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_TIMER;

  if (!connectWifi())
  {
    if (firstBoot) showMessage("WiFi FAILED - retrying in 10 min");
    goToSleep(RETRY_MINUTES * 60L);
  }

  struct tm timeinfo;
  if (!syncClock(timeinfo))
  {
    if (firstBoot) showMessage("Time sync FAILED - retrying in 10 min");
    goToSleep(RETRY_MINUTES * 60L);
  }

  long slot = currentSlot(timeinfo);
  if (firstBoot || slot != lastLoadedSlot)
  {
    if (loadImage())
    {
      lastLoadedSlot = slot;
      failedTries = 0;
    }
    else if (++failedTries < MAX_RETRIES)
    {
      if (firstBoot) showMessage("Image FAILED - retrying in 10 min");
      goToSleep(RETRY_MINUTES * 60L);
    }
    else
    {
      lastLoadedSlot = slot;  // give up on this one; the old map stays up
      failedTries = 0;
    }
  }

  // Sleep until the next refresh, with a stop PREWAKE_MINUTES early to fix the clock.
  long wait = secondsUntilNextRefresh(timeinfo);
  if (wait > (PREWAKE_MINUTES + 10) * 60L)
  {
    goToSleep(wait - PREWAKE_MINUTES * 60L);
  }
  goToSleep(wait + 30);  // 30 s late is fine; a few seconds early would just mean another short sleep
}

void loop()
{
  // Never reached: every path in setup() ends in deep sleep.
}
