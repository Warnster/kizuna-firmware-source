// USB descriptors for the Kizuna capture build: a CDC serial port named by serial number "KZCAP"
// (macOS: /dev/cu.usbmodemKZCAP1). Test-only USB ID 1209:0002 (pid.codes test range): not for a product.
#include "tusb.h"

static const tusb_desc_device_t sDevice = {
    .bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE, .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC, .bDeviceSubClass = MISC_SUBCLASS_COMMON, .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE, .idVendor = 0x1209, .idProduct = 0x0002, .bcdDevice = 0x0100,
    .iManufacturer = 1, .iProduct = 2, .iSerialNumber = 3, .bNumConfigurations = 1,
};
uint8_t const* tud_descriptor_device_cb(void) { return (uint8_t const*)&sDevice; }

enum { ITF_CDC, ITF_CDC_DATA, ITF_TOTAL };
#define CONFIG_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)
static const uint8_t sConfig[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_TOTAL, 0, CONFIG_LEN, 0x80, 100),
    TUD_CDC_DESCRIPTOR(ITF_CDC, 0, 0x82, 8, 0x01, 0x81, 64),
};
uint8_t const* tud_descriptor_configuration_cb(uint8_t index) { (void)index; return sConfig; }

static const char* const sStrings[] = { 0, "Kizuna", "Kizuna DSpico capture", "KZCAP" };
static uint16_t sStr[32];
uint16_t const* tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;
    uint8_t n;
    if (index == 0) { sStr[1] = 0x0409; n = 1; }
    else {
        if (index >= sizeof(sStrings) / sizeof(sStrings[0])) return 0;
        const char* s = sStrings[index];
        for (n = 0; s[n] && n < 31; n++) sStr[1 + n] = (uint8_t)s[n];
    }
    sStr[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
    return sStr;
}
