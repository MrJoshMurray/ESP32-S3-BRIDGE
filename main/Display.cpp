#include "Display.h"
#include "Font.h"
#include "Logos.h"

#include "sdkconfig.h"

#include <cstring>

#if defined(CONFIG_BRIDGE_DISPLAY_ENABLE)

#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "display";

#if defined(CONFIG_BRIDGE_DISPLAY_SH1106)
static const bool SH1106 = true;
#else
static const bool SH1106 = false;
#endif

static const unsigned WIDTH = 128U;
static const unsigned PAGES = 8U;           // 64 rows / 8

static i2c_master_bus_handle_t s_bus = nullptr;
static i2c_master_dev_handle_t s_dev = nullptr;

static portMUX_TYPE  s_lock = portMUX_INITIALIZER_UNLOCKED;
static DisplayInfo   s_info;
static DisplayInfo   s_overlay;
static bool          s_overlayOn = false;
static int64_t       s_overlayUntil = 0;     // 0 = until cleared
static uint32_t      s_sequence = 1U;        // bumped by every change
static bool          s_rotate = false;       // wanted orientation; the task sends it to the panel

static uint8_t       s_frame[PAGES][WIDTH];

static bool sendCommands(const uint8_t* commands, unsigned length)
{
	uint8_t buffer[32U];
	buffer[0U] = 0x00U;
	::memcpy(buffer + 1U, commands, length);
	return ::i2c_master_transmit(s_dev, buffer, length + 1U, 20) == ESP_OK;
}

static bool flush()
{
	const uint8_t column = SH1106 ? 2U : 0U;

	for (unsigned page = 0U; page < PAGES; page++) {
		const uint8_t commands[] = {uint8_t(0xB0U | page), uint8_t(column & 0x0FU), uint8_t(0x10U | (column >> 4U))};
		if (!sendCommands(commands, sizeof(commands)))
			return false;

		uint8_t buffer[WIDTH + 1U];
		buffer[0U] = 0x40U;
		::memcpy(buffer + 1U, s_frame[page], WIDTH);
		if (::i2c_master_transmit(s_dev, buffer, sizeof(buffer), 50) != ESP_OK)
			return false;
	}

	return true;
}

static void setPixel(unsigned x, unsigned y)
{
	if (x < WIDTH && y < PAGES * 8U)
		s_frame[y >> 3U][x] |= uint8_t(1U << (y & 7U));
}

// Adafruit GFX drawBitmap format, as MMDVMHost's logos: row-major, MSB = leftmost pixel.
static void drawBitmap(const uint8_t* bitmap, unsigned width, unsigned height)
{
	const unsigned bytesPerRow = (width + 7U) / 8U;
	for (unsigned y = 0U; y < height; y++)
		for (unsigned x = 0U; x < width; x++)
			if (bitmap[y * bytesPerRow + x / 8U] & (0x80U >> (x & 7U)))
				setPixel(x, y);
}

// Text at any pixel row, 6 px per character, like Adafruit GFX's built-in font at size 1.
static void drawText(unsigned y, const char* text)
{
	unsigned x = 0U;
	for (; *text != '\0' && x + 5U <= WIDTH; text++, x += 6U) {
		char c = *text;
		if (c < 0x20 || c > 0x7E)
			c = '?';
		const uint8_t* glyph = FONT[c - 0x20];

		for (unsigned column = 0U; column < 5U; column++)
			for (unsigned row = 0U; row < 8U; row++)
				if (((glyph[column] >> row) & 1U) != 0U)
					setPixel(x + column, y + row);
	}
}

// MMDVMHost OLED.h line positions
static const unsigned LINE_Y[DISPLAY_LINES] = {8U, 18U, 28U, 37U, 47U, 57U};

static bool render(const DisplayInfo& info)
{
	::memset(s_frame, 0x00U, sizeof(s_frame));

	// The status bar: the mode logo across the top 16 rows
	switch (info.logo) {
	case DISPLAY_LOGO::DMR:   drawBitmap(logo_dmr_bmp,   128U, 16U); break;
	case DISPLAY_LOGO::DSTAR: drawBitmap(logo_dstar_bmp, 128U, 16U); break;
	case DISPLAY_LOGO::KISS:  drawBitmap(logo_kiss_bmp,  128U, 16U); break;
	default:                  drawBitmap(logo_glcd_bmp,  128U, 16U); break;
	}

	for (unsigned line = 0U; line < DISPLAY_LINES; line++)
		drawText(LINE_Y[line], info.lines[line]);

	return flush();
}

// Segment remap and COM scan direction: normal (A1 C8) or turned 180 degrees (A0 C0). The frame buffer is redrawn after this.
static bool panelOrientation(bool rotate180)
{
	static const uint8_t NORMAL[]  = {0xA1, 0xC8};
	static const uint8_t ROTATED[] = {0xA0, 0xC0};
	return sendCommands(rotate180 ? ROTATED : NORMAL, 2U);
}

static bool panelInit(bool rotate180)
{
	static const uint8_t COMMON[] = {
		0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40,
		0xA1, 0xC8, 0xDA, 0x12, 0x81, 0xCF, 0xD9, 0xF1,
		0xDB, 0x40, 0xA4, 0xA6,
	};
	static const uint8_t PUMP_SSD1306[] = {0x8D, 0x14};
	static const uint8_t PUMP_SH1106[]  = {0xAD, 0x8B};
	static const uint8_t ON[]           = {0xAF};

	if (::i2c_master_probe(s_bus, CONFIG_BRIDGE_DISPLAY_ADDRESS, 20) != ESP_OK)
		return false;
	if (!sendCommands(COMMON, sizeof(COMMON)))
		return false;
	if (!sendCommands(SH1106 ? PUMP_SH1106 : PUMP_SSD1306, 2U))
		return false;
	if (!panelOrientation(rotate180))
		return false;

	::memset(s_frame, 0x00U, sizeof(s_frame));
	if (!flush())
		return false;
	return sendCommands(ON, sizeof(ON));
}

static void displayTask(void*)
{
	bool     present = false;
	bool     warned = false;
	int64_t  nextProbe = 0;
	uint32_t shown = 0U;
	bool     rotated = false;   // what the panel was last told

	for (;;) {
		const int64_t now = ::esp_timer_get_time();

		// The panel is optional and may be plugged in later: look for it every 5 s until it answers.
		if (!present) {
			if (now >= nextProbe) {
				::taskENTER_CRITICAL(&s_lock);
				rotated = s_rotate;
				::taskEXIT_CRITICAL(&s_lock);
				present = panelInit(rotated);
				if (present) {
					ESP_LOGI(TAG, "OLED found at 0x%02X", CONFIG_BRIDGE_DISPLAY_ADDRESS);
					shown = 0U;
				} else {
					if (!warned)
						ESP_LOGW(TAG, "no OLED at 0x%02X (looking again every 5 s)", CONFIG_BRIDGE_DISPLAY_ADDRESS);
					warned = true;
					nextProbe = now + 5000000;
				}
			}
			if (!present) {
				::vTaskDelay(pdMS_TO_TICKS(100));
				continue;
			}
		}

		DisplayInfo info;
		uint32_t sequence;
		bool rotate;
		::taskENTER_CRITICAL(&s_lock);
		if (s_overlayOn && s_overlayUntil != 0 && now >= s_overlayUntil) {
			s_overlayOn = false;
			s_sequence++;
		}
		info = s_overlayOn ? s_overlay : s_info;
		sequence = s_sequence;
		rotate = s_rotate;
		::taskEXIT_CRITICAL(&s_lock);

		if (rotate != rotated) {
			if (panelOrientation(rotate)) {
				rotated = rotate;
				shown = 0U;   // redraw the screen the new way up
			} else {
				ESP_LOGW(TAG, "OLED stopped answering");
				present = false;
				warned = false;
				nextProbe = now + 1000000;
				continue;
			}
		}

		if (sequence != shown) {
			if (render(info)) {
				shown = sequence;
			} else {
				ESP_LOGW(TAG, "OLED stopped answering");
				present = false;
				warned = false;
				nextProbe = now + 1000000;
			}
		}

		::vTaskDelay(pdMS_TO_TICKS(20));
	}
}

bool displayInit(bool rotate180)
{
	s_rotate = rotate180;

	i2c_master_bus_config_t bus = {};
	bus.i2c_port = I2C_NUM_0;
	bus.sda_io_num = (gpio_num_t)CONFIG_BRIDGE_DISPLAY_SDA_GPIO;
	bus.scl_io_num = (gpio_num_t)CONFIG_BRIDGE_DISPLAY_SCL_GPIO;
	bus.clk_source = I2C_CLK_SRC_DEFAULT;
	bus.glitch_ignore_cnt = 7;
	bus.flags.enable_internal_pullup = true;
	if (::i2c_new_master_bus(&bus, &s_bus) != ESP_OK) {
		ESP_LOGE(TAG, "cannot set up the I2C bus");
		return false;
	}

	i2c_device_config_t dev = {};
	dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
	dev.device_address = CONFIG_BRIDGE_DISPLAY_ADDRESS;
	dev.scl_speed_hz = CONFIG_BRIDGE_DISPLAY_I2C_HZ;
	if (::i2c_master_bus_add_device(s_bus, &dev, &s_dev) != ESP_OK) {
		ESP_LOGE(TAG, "cannot add the OLED to the I2C bus");
		return false;
	}

	s_info = displayBlank();
	s_overlay = displayBlank();
	return ::xTaskCreatePinnedToCore(displayTask, "display", 4096U, nullptr, 2U, nullptr, 0) == pdPASS;
}

void displayUpdate(const DisplayInfo& info)
{
	::taskENTER_CRITICAL(&s_lock);
	s_info = info;
	s_sequence++;
	::taskEXIT_CRITICAL(&s_lock);
}

void displayOverlay(const DisplayInfo& info, uint32_t timeoutMs)
{
	const int64_t until = timeoutMs == 0U ? 0 : ::esp_timer_get_time() + int64_t(timeoutMs) * 1000;
	::taskENTER_CRITICAL(&s_lock);
	s_overlay = info;
	s_overlayOn = true;
	s_overlayUntil = until;
	s_sequence++;
	::taskEXIT_CRITICAL(&s_lock);
}

void displaySetRotate(bool rotate180)
{
	::taskENTER_CRITICAL(&s_lock);
	s_rotate = rotate180;
	::taskEXIT_CRITICAL(&s_lock);
}

void displayOverlayClear()
{
	::taskENTER_CRITICAL(&s_lock);
	if (s_overlayOn) {
		s_overlayOn = false;
		s_sequence++;
	}
	::taskEXIT_CRITICAL(&s_lock);
}

#else

bool displayInit(bool) { return false; }
void displaySetRotate(bool) {}
void displayUpdate(const DisplayInfo&) {}
void displayOverlay(const DisplayInfo&, uint32_t) {}
void displayOverlayClear() {}

#endif

DisplayInfo displayBlank()
{
	DisplayInfo info;
	::memset(&info, 0x00, sizeof(info));
	info.logo = DISPLAY_LOGO::MMDVM;
	return info;
}
