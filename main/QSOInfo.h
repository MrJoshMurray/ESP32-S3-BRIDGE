// Passive MMDVM frame parser and renderer for MMDVM_QSO_INFO (0x91), from the RP2350 bridge.
// Not thread safe: the bridge calls it with its host lock held.
#pragma once

#include <cstdint>

class CQSOInfo {
public:
	CQSOInfo();

	// Feed bytes travelling from the host to the modem. Bytes are only observed;
	// the bridge always forwards them unchanged.
	void write(uint8_t byte);

	// Drop a half parsed frame (a new host, or the end of the modem flash mode).
	void resync();

	void showIdle();

	// The bridge's own line on the idle screen (which host has the modem).
	void setStatus(const char* text);

	// A KISS host has the modem. It sends no QSO information, so the bridge draws the whole idle screen: the KISS logo, the host
	// and the modem speed.
	void setKiss(bool kiss, uint32_t baud = 0U);

private:
	enum class STATE : uint8_t {
		START,
		LENGTH,
		EXTENDED_LENGTH,
		FRAME
	};

	STATE    m_state;
	uint8_t  m_buffer[256U];
	unsigned m_length;
	unsigned m_offset;
	bool     m_capture;

	void reset();
	void process();
};
