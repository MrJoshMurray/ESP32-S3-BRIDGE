#include "BleLink.h"
#include "Bridge.h"
#include "Display.h"
#include "Settings.h"

#include "sdkconfig.h"

#if defined(CONFIG_BRIDGE_BLE_ENABLE)

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include <atomic>
#include <cstdio>
#include <cstring>

extern "C" void ble_store_config_init(void);

static const char* TAG = "ble";

static bool SECURE = true;         // from the settings, at start-up
static bool s_randomKey = false;

// 6E40000x-B5A3-F393-E0A9-E50E24DCCA9E, little endian
#define NUS_UUID(x) BLE_UUID128_INIT(0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0, 0x93, 0xF3, 0xA3, 0xB5, (x), 0x00, 0x40, 0x6E)
static const ble_uuid128_t NUS_SERVICE = NUS_UUID(0x01);
static const ble_uuid128_t NUS_RX      = NUS_UUID(0x02);
static const ble_uuid128_t NUS_TX      = NUS_UUID(0x03);

static std::atomic<uint16_t> s_conn{BLE_HS_CONN_HANDLE_NONE};
static std::atomic<bool>     s_subscribed{false};
static std::atomic<bool>     s_secured{false};    // encrypted and, when SECURE, authenticated (MITM)
static std::atomic<uint16_t> s_mtu{23U};
static uint16_t              s_txHandle = 0U;
static uint8_t               s_ownAddrType = 0U;
static bool                  s_pairingShown = false;
static char                  s_name[32];
static StreamBufferHandle_t  s_toHost = nullptr;

static void advertise();

static bool canSend()
{
	return s_conn != BLE_HS_CONN_HANDLE_NONE && s_subscribed && (!SECURE || s_secured);
}

// ---- GATT --------------------------------------------------------------------------------------------------------------------------------------------
static int rxAccess(uint16_t conn, uint16_t attr, ble_gatt_access_ctxt* ctxt, void* arg)
{
	if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR)
		return BLE_ATT_ERR_UNLIKELY;
	if (SECURE && !s_secured)
		return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;

	uint8_t  buffer[512U];
	uint16_t length = 0U;
	if (::ble_hs_mbuf_to_flat(ctxt->om, buffer, sizeof(buffer), &length) != 0)
		return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

	bridgeFromHost(Link::BLE, buffer, length);
	return 0;
}

static int txAccess(uint16_t conn, uint16_t attr, ble_gatt_access_ctxt* ctxt, void* arg)
{
	return BLE_ATT_ERR_READ_NOT_PERMITTED;
}

// not const: bleLinkInit() adds the encryption requirement to the RX flags when pairing is on
static ble_gatt_chr_def NUS_CHARACTERISTICS[] = {
	{
		.uuid      = &NUS_RX.u,
		.access_cb = rxAccess,
		.flags     = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
	},
	{
		.uuid       = &NUS_TX.u,
		.access_cb  = txAccess,
		.flags      = BLE_GATT_CHR_F_NOTIFY,
		.val_handle = &s_txHandle,
	},
	{},
};

static const ble_gatt_svc_def SERVICES[] = {
	{
		.type            = BLE_GATT_SVC_TYPE_PRIMARY,
		.uuid            = &NUS_SERVICE.u,
		.characteristics = NUS_CHARACTERISTICS,
	},
	{},
};

// ---- the modem's output, as notifications ------------------------------------------------------------------------------------------------------------
static void txTask(void*)
{
	uint8_t buffer[244U];   // a 247 byte ATT MTU less the 3 byte notification header

	for (;;) {
		size_t max = s_mtu > 3U ? size_t(s_mtu - 3U) : 20U;
		if (max > sizeof(buffer))
			max = sizeof(buffer);

		size_t count = ::xStreamBufferReceive(s_toHost, buffer, max, portMAX_DELAY);
		if (count == 0U)
			continue;

		// out of buffers (the client is slow to take them): try again for up to 250 ms, then give the data up
		for (unsigned attempt = 0U; attempt < 50U && canSend(); attempt++) {
			os_mbuf* om = ::ble_hs_mbuf_from_flat(buffer, count);
			int rc = om == nullptr ? BLE_HS_ENOMEM : ::ble_gatts_notify_custom(s_conn, s_txHandle, om);   // consumes om
			if (rc == 0)
				break;
			if (rc != BLE_HS_ENOMEM && rc != BLE_HS_EBUSY) {
				ESP_LOGW(TAG, "notify failed: %d", rc);
				break;
			}
			::vTaskDelay(pdMS_TO_TICKS(5));
		}
	}
}

void bleLinkSend(const uint8_t* data, size_t length)
{
	if (s_toHost == nullptr || !canSend())
		return;
	::xStreamBufferSend(s_toHost, data, length, 0);
}

// ---- pairing -----------------------------------------------------------------------------------------------------------------------------------------
static uint32_t passkey()
{
	return s_randomKey ? ::esp_random() % 1000000U : settings().blePasskey;
}

static void showPasskey(uint32_t key)
{
	DisplayInfo info = displayBlank();
	::snprintf(info.lines[2], sizeof(info.lines[2]), "Bluetooth pairing");
	::snprintf(info.lines[3], sizeof(info.lines[3]), "Passkey:");
	::snprintf(info.lines[4], sizeof(info.lines[4]), "       %06u", unsigned(key));
	displayOverlay(info, 60000U);
	s_pairingShown = true;
}

static void hidePasskey()
{
	if (s_pairingShown) {
		s_pairingShown = false;
		displayOverlayClear();
	}
}

bool bleLinkAuthenticated()
{
	return SECURE && s_conn != BLE_HS_CONN_HANDLE_NONE && s_secured;
}

void bleLinkClearBonds()
{
	ESP_LOGW(TAG, "clearing the Bluetooth bonds");
	::ble_store_clear();
	if (s_conn != BLE_HS_CONN_HANDLE_NONE)
		::ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);

	DisplayInfo info = displayBlank();
	::snprintf(info.lines[3], sizeof(info.lines[3]), "Bluetooth bonds");
	::snprintf(info.lines[4], sizeof(info.lines[4]), "cleared");
	displayOverlay(info, 3000U);
}

// ---- GAP ---------------------------------------------------------------------------------------------------------------------------------------------
static void checkSecurity(uint16_t conn)
{
	ble_gap_conn_desc desc;
	if (::ble_gap_conn_find(conn, &desc) != 0)
		return;
	s_secured = desc.sec_state.encrypted && (!SECURE || desc.sec_state.authenticated);
	ESP_LOGI(TAG, "link %s%s%s", desc.sec_state.encrypted ? "encrypted" : "not encrypted", desc.sec_state.authenticated ? ", authenticated" : "",
	         desc.sec_state.bonded ? ", bonded" : "");
	if (SECURE && desc.sec_state.encrypted && !desc.sec_state.authenticated)
		ESP_LOGW(TAG, "the client paired without the passkey (Just Works): its writes are refused; remove the bond on the client and pair again");
}

static int gapEvent(ble_gap_event* event, void* arg)
{
	switch (event->type) {
	case BLE_GAP_EVENT_CONNECT:
		if (event->connect.status != 0) {
			advertise();
			return 0;
		}
		ESP_LOGI(TAG, "connected");
		s_conn = event->connect.conn_handle;
		s_subscribed = false;
		s_secured = false;
		s_mtu = 23U;
		bridgeBleConnected(true);
		{
			// 7.5 - 15 ms connection interval: MMDVM traffic is small but latency sensitive
			ble_gap_upd_params params = {};
			params.itvl_min = 6U;
			params.itvl_max = 12U;
			params.latency = 0U;
			params.supervision_timeout = 400U;   // 4 s
			::ble_gap_update_params(event->connect.conn_handle, &params);
		}
		if (SECURE)
			::ble_gap_security_initiate(event->connect.conn_handle);
		return 0;

	case BLE_GAP_EVENT_DISCONNECT:
		ESP_LOGI(TAG, "disconnected (reason 0x%03X)", event->disconnect.reason);
		s_conn = BLE_HS_CONN_HANDLE_NONE;
		s_subscribed = false;
		s_secured = false;
		hidePasskey();
		bridgeBleConnected(false);
		bridgeLinkDown(Link::BLE);
		advertise();
		return 0;

	case BLE_GAP_EVENT_ADV_COMPLETE:
		advertise();
		return 0;

	case BLE_GAP_EVENT_SUBSCRIBE:
		if (event->subscribe.attr_handle == s_txHandle) {
			s_subscribed = event->subscribe.cur_notify != 0;
			ESP_LOGI(TAG, "notifications %s", s_subscribed ? "on" : "off");
		}
		return 0;

	case BLE_GAP_EVENT_MTU:
		s_mtu = event->mtu.value;
		ESP_LOGI(TAG, "MTU %u", event->mtu.value);
		return 0;

	case BLE_GAP_EVENT_ENC_CHANGE:
		hidePasskey();
		if (event->enc_change.status == 0)
			checkSecurity(event->enc_change.conn_handle);
		else
			ESP_LOGW(TAG, "pairing / encryption failed: %d", event->enc_change.status);
		return 0;

	case BLE_GAP_EVENT_PASSKEY_ACTION:
		if (event->passkey.params.action == BLE_SM_IOACT_DISP) {
			ble_sm_io io = {};
			io.action = BLE_SM_IOACT_DISP;
			io.passkey = passkey();
			ESP_LOGI(TAG, "pairing: passkey shown on the OLED");
			showPasskey(io.passkey);
			::ble_sm_inject_io(event->passkey.conn_handle, &io);
		}
		return 0;

	case BLE_GAP_EVENT_REPEAT_PAIRING: {
		// a known client that lost its keys: forget the old bond and pair again
		ble_gap_conn_desc desc;
		if (::ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0)
			::ble_store_util_delete_peer(&desc.peer_id_addr);
		return BLE_GAP_REPEAT_PAIRING_RETRY;
	}

	default:
		return 0;
	}
}

static void advertise()
{
	ble_hs_adv_fields fields = {};
	fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
	fields.name = (const uint8_t*)s_name;
	fields.name_len = (uint8_t)::strlen(s_name);
	fields.name_is_complete = 1;
	int rc = ::ble_gap_adv_set_fields(&fields);
	if (rc != 0) {
		ESP_LOGE(TAG, "advertising data: %d", rc);
		return;
	}

	ble_hs_adv_fields response = {};
	response.uuids128 = &NUS_SERVICE;
	response.num_uuids128 = 1;
	response.uuids128_is_complete = 1;
	rc = ::ble_gap_adv_rsp_set_fields(&response);
	if (rc != 0) {
		ESP_LOGE(TAG, "scan response data: %d", rc);
		return;
	}

	ble_gap_adv_params params = {};
	params.conn_mode = BLE_GAP_CONN_MODE_UND;
	params.disc_mode = BLE_GAP_DISC_MODE_GEN;
	rc = ::ble_gap_adv_start(s_ownAddrType, nullptr, BLE_HS_FOREVER, &params, gapEvent, nullptr);
	if (rc != 0 && rc != BLE_HS_EALREADY)
		ESP_LOGE(TAG, "advertising: %d", rc);
}

static void onSync()
{
	::ble_hs_util_ensure_addr(0);
	::ble_hs_id_infer_auto(0, &s_ownAddrType);
	ESP_LOGI(TAG, "advertising as \"%s\"", s_name);
	advertise();
}

static void onReset(int reason)
{
	ESP_LOGW(TAG, "host reset: %d", reason);
}

static void hostTask(void*)
{
	::nimble_port_run();
	::nimble_port_freertos_deinit();
}

void bleLinkInit()
{
	uint8_t mac[6];
	::esp_read_mac(mac, ESP_MAC_BT);
	::snprintf(s_name, sizeof(s_name), "%s-%02X%02X", settings().bleName, mac[4], mac[5]);

	SECURE = settings().bleSecurity != BleSecurity::NONE;
	s_randomKey = settings().bleSecurity == BleSecurity::RANDOM;
	if (SECURE)
		NUS_CHARACTERISTICS[0].flags |= BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN;

	s_toHost = ::xStreamBufferCreate(4096U, 1U);

	esp_err_t err = ::nimble_port_init();
	if (err != ESP_OK) {
		ESP_LOGE(TAG, "NimBLE did not start: %s", ::esp_err_to_name(err));
		return;
	}

	ble_hs_cfg.sync_cb = onSync;
	ble_hs_cfg.reset_cb = onReset;
	ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
	ble_hs_cfg.sm_bonding = 1;
	ble_hs_cfg.sm_sc = 1;
	ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
	ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
	if (SECURE) {
		ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;   // we "display" the passkey (OLED, or the fixed one); the client types it
		ble_hs_cfg.sm_mitm = 1;
	} else {
		ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
		ble_hs_cfg.sm_mitm = 0;
	}

	::ble_svc_gap_init();
	::ble_svc_gatt_init();
	ESP_ERROR_CHECK(::ble_gatts_count_cfg(SERVICES));
	ESP_ERROR_CHECK(::ble_gatts_add_svcs(SERVICES));
	::ble_svc_gap_device_name_set(s_name);
	::ble_store_config_init();

	::xTaskCreatePinnedToCore(txTask, "ble_tx", 4096U, nullptr, 8U, nullptr, 0);
	::nimble_port_freertos_init(hostTask);
}

#else

void bleLinkInit() {}
void bleLinkSend(const uint8_t*, size_t) {}
void bleLinkClearBonds() {}
bool bleLinkAuthenticated() { return false; }

#endif
