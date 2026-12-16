#include "QSOInfo.h"
#include "Display.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

static const uint8_t MMDVM_FRAME_START = 0xE0U;
static const uint8_t MMDVM_SET_MODE    = 0x03U;
static const uint8_t MMDVM_QSO_INFO    = 0x91U;

static const uint8_t MODE_DSTAR  = 1U;
static const uint8_t MODE_DMR    = 2U;
static const uint8_t MODE_YSF    = 3U;
static const uint8_t MODE_P25    = 4U;
static const uint8_t MODE_NXDN   = 5U;
static const uint8_t MODE_POCSAG = 6U;
static const uint8_t MODE_IP     = 250U;

static DisplayInfo blankDisplay()
{
	return displayBlank();
}

static void setLine(DisplayInfo& info, unsigned line, const char* format, ...)
	__attribute__((format(printf, 3, 4)));

static void setLine(DisplayInfo& info, unsigned line, const char* format, ...)
{
	if (line >= DISPLAY_LINES)
		return;

	va_list args;
	va_start(args, format);
	::vsnprintf(info.lines[line], sizeof(info.lines[line]), format, args);
	va_end(args);
}

static void readField(char* output, unsigned outputLength, const uint8_t* input, unsigned inputLength)
{
	if (outputLength == 0U)
		return;

	unsigned first = 0U;
	while (first < inputLength && input[first] == ' ')
		first++;

	unsigned last = inputLength;
	while (last > first && input[last - 1U] == ' ')
		last--;

	unsigned length = last - first;
	if (length >= outputLength)
		length = outputLength - 1U;

	for (unsigned i = 0U; i < length; i++) {
		uint8_t c = input[first + i];
		output[i] = c >= 0x20U && c <= 0x7EU ? (char)c : '?';
	}
	output[length] = '\0';
}

static void readText(char* output, unsigned outputLength, const uint8_t* input, unsigned inputLength)
{
	if (outputLength == 0U)
		return;

	if (inputLength >= outputLength)
		inputLength = outputLength - 1U;
	for (unsigned i = 0U; i < inputLength; i++) {
		uint8_t c = input[i];
		output[i] = c >= 0x20U && c <= 0x7EU ? (char)c : '?';
	}
	output[inputLength] = '\0';
}

// MMDVMHost's OLED puts the mode logo over the top 16 rows, so the text lines in use are OLED_LINE3..OLED_LINE6 (lines[2]..lines[5]);
// lines[0] and lines[1] stay empty. The 0x91 frame layouts are the ones MMDVM-Host's CModem::write*Info (and the ESP32 host) send.
static const unsigned L3 = 2U, L4 = 3U, L5 = 4U, L6 = 5U;

static const char* how(char type)
{
	return type == 'R' ? "RF" : (type == 'N' ? "Net" : "");
}

static void showDStar(const uint8_t* data, unsigned length)
{
	if (length < 30U)
		return;

	char my1[9U], my2[5U], your[9U], reflector[9U];
	readField(my1, sizeof(my1), data + 1U, 8U);
	readField(my2, sizeof(my2), data + 9U, 4U);
	readField(your, sizeof(your), data + 13U, 8U);
	readField(reflector, sizeof(reflector), data + 22U, 8U);

	DisplayInfo info = blankDisplay();
	info.logo = DISPLAY_LOGO::DSTAR;
	setLine(info, L3, "%s%s%s", my1, my2[0U] != '\0' ? "/" : "", my2);
	setLine(info, L4, "-> %s", your);
	if (reflector[0U] != '\0')
		setLine(info, L5, "via %s", reflector);
	setLine(info, L6, "%s", how(char(data[21U])));
	displayUpdate(info);
}

static void showDMR(const uint8_t* data, unsigned length)
{
	if (length < 44U)
		return;

	char source[21U], destination[21U];
	readField(source, sizeof(source), data + 2U, 20U);
	readField(destination, sizeof(destination), data + 23U, 20U);

	DisplayInfo info = blankDisplay();
	info.logo = DISPLAY_LOGO::DMR;
	setLine(info, L3, "%s", source);
	setLine(info, L4, "Slot %u  %s", data[1U], how(char(data[43U])));
	setLine(info, L5, "%s %s", data[22U] == 'G' ? "TG" : "ID", destination);
	displayUpdate(info);
}

static void showYSF(const uint8_t* data, unsigned length)
{
	if (length < 33U)
		return;

	char source[11U], destination[11U], origin[11U];
	readField(source, sizeof(source), data + 1U, 10U);
	readField(destination, sizeof(destination), data + 11U, 10U);
	readField(origin, sizeof(origin), data + 22U, 10U);

	DisplayInfo info = blankDisplay();
	setLine(info, L3, "%s", source);
	setLine(info, L4, "-> %s", destination);
	if (origin[0U] != '\0')
		setLine(info, L5, "via %s", origin);
	setLine(info, L6, "YSF DG-ID %u  %s", data[32U], how(char(data[21U])));
	displayUpdate(info);
}

static void showP25NXDN(const uint8_t* data, unsigned length, const char* mode)
{
	if (length < 28U)
		return;

	char source[21U], destination[6U];
	readField(source, sizeof(source), data + 1U, 20U);
	readField(destination, sizeof(destination), data + 22U, 5U);

	DisplayInfo info = blankDisplay();
	setLine(info, L3, "%s", source);
	setLine(info, L4, "%s  %s", mode, how(char(data[27U])));
	setLine(info, L5, "%s %s", data[21U] == 'G' ? "TG" : "ID", destination);
	displayUpdate(info);
}

static void showPOCSAG(const uint8_t* data, unsigned length)
{
	if (length < 8U)
		return;

	char ric[8U];
	readField(ric, sizeof(ric), data + 1U, 7U);

	DisplayInfo info = blankDisplay();
	setLine(info, L3, "POCSAG RIC %s", ric);

	// the message over the remaining three lines
	unsigned position = 8U;
	for (unsigned line = L4; line <= L6 && position < length; line++) {
		unsigned count = length - position;
		if (count > DISPLAY_LINE_CHARS)
			count = DISPLAY_LINE_CHARS;
		readText(info.lines[line], sizeof(info.lines[line]), data + position, count);
		position += count;
	}

	displayUpdate(info);
}

static char s_address[DISPLAY_LINE_CHARS + 1U];
static char s_status[DISPLAY_LINE_CHARS + 1U];
static bool     s_kiss = false;
static uint32_t s_kissBaud = 0U;
static bool s_idle = true;   // the idle screen is up, so a new status line is drawn at once

static void showIdleScreen()
{
	DisplayInfo info = blankDisplay();
	if (s_kiss) {
		info.logo = DISPLAY_LOGO::KISS;
		if (s_status[0U] != '\0')
			setLine(info, L3, "%s", s_status);
		setLine(info, L4, "Modem: %u 8N1", unsigned(s_kissBaud));
		displayUpdate(info);
		s_idle = true;
		return;
	}
	setLine(info, L4, "       -IDLE-");
	if (s_status[0U] != '\0')
		setLine(info, L5, "%s", s_status);
	if (s_address[0U] != '\0')
		setLine(info, L6, "%s", s_address);
	displayUpdate(info);
	s_idle = true;
}

static void showIP(const uint8_t* data, unsigned length)
{
	if (length < 2U)
		return;

	readField(s_address, sizeof(s_address), data + 1U, length - 1U);
	showIdleScreen();
}

CQSOInfo::CQSOInfo() :
m_state(STATE::START),
m_buffer(),
m_length(0U),
m_offset(0U),
m_capture(false)
{
}

void CQSOInfo::reset()
{
	m_state   = STATE::START;
	m_length  = 0U;
	m_offset  = 0U;
	m_capture = false;
}

void CQSOInfo::write(uint8_t byte)
{
	switch (m_state) {
	case STATE::START:
		if (byte == MMDVM_FRAME_START) {
			m_buffer[0U] = byte;
			m_offset = 1U;
			m_state = STATE::LENGTH;
		}
		break;

	case STATE::LENGTH:
		m_buffer[m_offset++] = byte;
		if (byte == 0U) {
			m_state = STATE::EXTENDED_LENGTH;
		} else if (byte < 3U) {
			reset();
		} else {
			m_length  = byte;
			m_capture = true;
			m_state   = STATE::FRAME;
		}
		break;

	case STATE::EXTENDED_LENGTH:
		m_buffer[m_offset++] = byte;
		m_length  = unsigned(byte) + 255U;
		m_capture = false;             // QSO_INFO emitted by MMDVM-Host always uses a short frame.
		m_state   = STATE::FRAME;
		break;

	case STATE::FRAME:
		if (m_capture && m_offset < sizeof(m_buffer))
			m_buffer[m_offset] = byte;
		m_offset++;
		if (m_offset >= m_length) {
			if (m_capture)
				process();
			reset();
		}
		break;
	}
}

void CQSOInfo::process()
{
	if (m_length < 3U)
		return;

	if (m_buffer[2U] == MMDVM_SET_MODE) {
		if (m_length >= 4U && m_buffer[3U] == 0U)
			showIdle();
		return;
	}

	if (m_length < 4U || m_buffer[2U] != MMDVM_QSO_INFO)
		return;

	const uint8_t* data = m_buffer + 3U;
	unsigned length = m_length - 3U;

	if (data[0U] != MODE_IP)
		s_idle = false;

	switch (data[0U]) {
	case MODE_DSTAR:  showDStar(data, length); break;
	case MODE_DMR:    showDMR(data, length); break;
	case MODE_YSF:    showYSF(data, length); break;
	case MODE_P25:    showP25NXDN(data, length, "P25"); break;
	case MODE_NXDN:   showP25NXDN(data, length, "NXDN"); break;
	case MODE_POCSAG: showPOCSAG(data, length); break;
	case MODE_IP:     showIP(data, length); break;
	default: break;
	}
}

void CQSOInfo::showIdle()
{
	showIdleScreen();
}

void CQSOInfo::resync()
{
	reset();
}

void CQSOInfo::setKiss(bool kiss, uint32_t baud)
{
	if (kiss == s_kiss && baud == s_kissBaud)
		return;
	s_kiss = kiss;
	s_kissBaud = baud;
	if (s_idle)
		showIdleScreen();
}

void CQSOInfo::setStatus(const char* text)
{
	::snprintf(s_status, sizeof(s_status), "%s", text);
	if (s_idle)
		showIdleScreen();
}
