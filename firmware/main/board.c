#include "board.h"

#include "bletrack_proto.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "jcl_no_heap.h"

static const char *TAG = "board";

/* Embedded right after esp_app_desc_t: lets OTA refuse images for another board. */
const __attribute__((used, section(".rodata_custom_desc"))) bletrack_image_board_t g_image_board = {
    .magic = BLETRACK_IMAGE_BOARD_MAGIC,
    .board = CONFIG_BLETRACK_BOARD_ID,
};

static uint32_t s_caps;
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_touch;

#if CONFIG_BLETRACK_BOARD_WS_AMOLED_191
#define I2C_SDA 40
#define I2C_SCL 39
#elif CONFIG_BLETRACK_OLED_SSD1306
#define I2C_SDA CONFIG_BLETRACK_OLED_SDA
#define I2C_SCL CONFIG_BLETRACK_OLED_SCL
#endif

#define FT3168_ADDR 0x38

void board_init(void)
{
    if (CONFIG_BLETRACK_LED_GPIO >= 0) s_caps |= BOARD_CAP_LED;
    if (CONFIG_BLETRACK_BUTTON_GPIO >= 0) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << CONFIG_BLETRACK_BUTTON_GPIO,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
        };
        gpio_config(&io);
        s_caps |= BOARD_CAP_BUTTON;
    }
#ifdef I2C_SDA
    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bc, &s_bus) != ESP_OK) {
        ESP_LOGW(TAG, "no I2C bus");
        s_bus = NULL;
    }
#endif
#if CONFIG_BLETRACK_BOARD_WS_AMOLED_191
    if (s_bus && i2c_master_probe(s_bus, FT3168_ADDR, 50) == ESP_OK) {
        i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = FT3168_ADDR,
                                   .scl_speed_hz = 300000 };
        if (i2c_master_bus_add_device(s_bus, &dc, &s_touch) == ESP_OK) {
            uint8_t normal[2] = { 0x00, 0x00 }; /* device mode: normal */
            i2c_master_transmit(s_touch, normal, 2, 50);
            s_caps |= BOARD_CAP_TOUCH;
        }
    }
#endif
    ESP_LOGI(TAG, "board %s, caps 0x%02lx", board_id(), (unsigned long)s_caps);
}

uint32_t board_caps(void)
{
    return s_caps;
}

void board_add_caps(uint32_t caps)
{
    s_caps |= caps;
}

const char *board_id(void)
{
    return CONFIG_BLETRACK_BOARD_ID;
}

void *board_i2c_bus(void)
{
    return s_bus;
}

bool board_touch_read(int *x, int *y)
{
    if (!s_touch) return false;
    uint8_t reg = 0x02, b[5];
    if (i2c_master_transmit_receive(s_touch, &reg, 1, b, 5, 20) != ESP_OK || (b[0] & 0x0f) == 0) {
        return false;
    }
    /* FT3168 reports in portrait; map to the 536x240 landscape panel (as Waveshare's demo). */
    int ty = ((b[1] & 0x0f) << 8) | b[2];
    int tx = ((b[3] & 0x0f) << 8) | b[4];
    if (tx > 535) tx = 535;
    if (ty > 239) ty = 239;
    *x = tx;
    *y = 239 - ty;
    return true;
}
