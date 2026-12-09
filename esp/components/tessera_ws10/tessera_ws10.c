/*
 * Tessera board support: Waveshare ESP32-P4-WIFI6-DB + Waveshare 10.1-DSI-TOUCH-A.
 *
 * Pins, timing and the backlight come from Waveshare's ESP32-P4-WIFI6-DB BSP and the board schematic (docs/WS10.md).
 * NOT YET RUN ON THE HARDWARE: the list of things to check is in docs/WS10.md.
 */
#include "bsp/esp-bsp.h"

#include "sdkconfig.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_lcd_jd9365.h"
#include "esp_lcd_touch_gt911.h"
#include "hal/axi_icm_ll.h"

static const char *TAG = "ws10";

/* MIPI DSI: 2 lanes at 1500 Mbit/s, Waveshare's rate for this screen. The D-PHY runs from LDO3 at 2.5 V. */
#define DSI_LANES               (2)
#define DSI_LANE_MBPS           (1500)
#define DSI_PHY_LDO_CHANNEL     (3)
#define DSI_PHY_LDO_MV          (2500)
/* The screen's MCU: panel power (0x95) and backlight (0x96, 0 to 255). */
#define SCREEN_MCU_ADDRESS      (0x45)
#define BACKLIGHT_REGISTER      (0x96)
#define I2C_SPEED_HZ            (400000)

#if CONFIG_TESSERA_DISPLAY_ROTATION == 270
#define LANDSCAPE LV_DISPLAY_ROTATION_270
#else
#define LANDSCAPE LV_DISPLAY_ROTATION_90
#endif

static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_backlight;
static esp_ldo_channel_handle_t s_phy_ldo;
static lv_indev_t *s_touch;

esp_err_t bsp_i2c_init(void)
{
    if (s_i2c) {
        return ESP_OK;
    }
    const i2c_master_bus_config_t config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = BSP_I2C_NUM,
        .sda_io_num = BSP_I2C_SDA,
        .scl_io_num = BSP_I2C_SCL,
        .glitch_ignore_cnt = 7,
        /* The DSI connector has 2.2 k pull-ups on the screen side. */
    };
    return i2c_new_master_bus(&config, &s_i2c);
}

i2c_master_bus_handle_t bsp_i2c_get_handle(void)
{
    return s_i2c;
}

/* Not the abort macros anywhere here: a screen or touch chip that does not answer must not restart the panel in a
 * loop before the host link runs, which is the only way to put new firmware on it. */
static esp_err_t backlight_init(void)
{
    if (s_backlight) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(bsp_i2c_init(), TAG, "I2C bus not opened");
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = SCREEN_MCU_ADDRESS,
        .scl_speed_hz = I2C_SPEED_HZ,
    };
    return i2c_master_bus_add_device(s_i2c, &config, &s_backlight);
}

esp_err_t bsp_display_brightness_set(int brightness_percent)
{
    if (brightness_percent > 100) {
        brightness_percent = 100;
    }
    if (brightness_percent < 0) {
        brightness_percent = 0;
    }
    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "Backlight controller not ready");
    const uint8_t data[2] = {BACKLIGHT_REGISTER, (uint8_t)(255U * (uint32_t)brightness_percent / 100U)};
    ESP_LOGI(TAG, "Backlight %d%%", brightness_percent);
    return i2c_master_transmit(s_backlight, data, sizeof(data), 100);
}

static esp_err_t screen_new(esp_lcd_panel_io_handle_t *ret_io, esp_lcd_panel_handle_t *ret_panel)
{
    esp_err_t ret = ESP_OK;
    esp_lcd_dsi_bus_handle_t bus = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;

    const esp_ldo_channel_config_t ldo = {.chan_id = DSI_PHY_LDO_CHANNEL, .voltage_mv = DSI_PHY_LDO_MV};
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo, &s_phy_ldo), TAG, "DSI PHY power (LDO3) not on");

    /* phy_clk_src left at 0: IDF picks the right source for the v3.x chip. */
    const esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id = 0,
        .num_data_lanes = DSI_LANES,
        .lane_bit_rate_mbps = DSI_LANE_MBPS,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &bus), err, TAG, "DSI bus not created");

    const esp_lcd_dbi_io_config_t dbi_config = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &dbi_config, &io), err, TAG, "DSI command channel not created");

    /* Waveshare's 800 x 1280 timing: 80 MHz, 60 Hz. The driver's own init table is the one Waveshare uses for this
     * screen. The driver powers the panel up through the screen's MCU (I2C port 1, GPIO7/8, 0x45) and reuses the bus
     * opened here, so the bus must be open first. It also turns DMA2D on itself. */
    ESP_GOTO_ON_ERROR(bsp_i2c_init(), err, TAG, "I2C bus not opened");
    esp_lcd_dpi_panel_config_t dpi_config = JD9365_800_1280_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_FMT_RGB565);
    dpi_config.num_fbs = 1;  /* LVGL draws in partial buffers; the PPA writes the turned areas into this one */
    jd9365_vendor_config_t vendor_config = {
        .mipi_config = {
            .dsi_bus = bus,
            .dpi_config = &dpi_config,
            .lane_num = DSI_LANES,
        },
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .bits_per_pixel = 16,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .reset_gpio_num = GPIO_NUM_NC,  /* no reset line on the connector */
        .vendor_config = &vendor_config,
    };
    ESP_GOTO_ON_ERROR(esp_lcd_new_panel_jd9365(io, &panel_config, &panel), err, TAG, "JD9365 panel not created");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_reset(panel), err, TAG, "Panel reset failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_init(panel), err, TAG, "Panel init failed");
    ESP_GOTO_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), err, TAG, "Panel on failed");

    /* 1280 x 800 at 60 Hz in RGB565 reads about 120 MB/s from PSRAM. Highest read priority for the panel's DW-GDMA
     * ports, so CPU use of PSRAM cannot leave a line without data. */
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(0, 0, 15);
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(1, 0, 15);

    /* The driver leaves the backlight at full; dark until the application lights it after the first frame. */
    if (bsp_display_brightness_set(0) != ESP_OK) {
        ESP_LOGW(TAG, "Backlight did not answer");
    }
    *ret_io = io;
    *ret_panel = panel;
    return ESP_OK;

err:
    if (panel) {
        esp_lcd_panel_del(panel);
    }
    if (io) {
        esp_lcd_panel_io_del(io);
    }
    if (bus) {
        esp_lcd_del_dsi_bus(bus);
    }
    esp_ldo_release_channel(s_phy_ldo);
    s_phy_ldo = NULL;
    return ret;
}

static lv_indev_t *touch_start(lv_display_t *display)
{
    const esp_lcd_touch_config_t config = {
        /* The panel's own orientation: LVGL turns the points with the display. */
        .x_max = BSP_LCD_H_RES,
        .y_max = BSP_LCD_V_RES,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,  /* polled */
    };
    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    io_config.scl_speed_hz = I2C_SPEED_HZ;
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_touch_handle_t touch = NULL;
    /* The GT9271 answers at 0x5D or 0x14, depending on the INT level at its reset. */
    const uint16_t addresses[] = {ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP};
    for (size_t i = 0; i < sizeof(addresses) / sizeof(addresses[0]) && !touch; ++i) {
        io_config.dev_addr = addresses[i];
        if (esp_lcd_new_panel_io_i2c(s_i2c, &io_config, &io) != ESP_OK) {
            continue;
        }
        if (esp_lcd_touch_new_i2c_gt911(io, &config, &touch) != ESP_OK) {
            esp_lcd_panel_io_del(io);
            io = NULL;
            touch = NULL;
        }
    }
    if (!touch) {
        ESP_LOGE(TAG, "Touch controller did not answer at 0x5D or 0x14; running without touch");
        return NULL;
    }
    const lvgl_port_touch_cfg_t touch_config = {.disp = display, .handle = touch};
    return lvgl_port_add_touch(&touch_config);
}

lv_display_t *bsp_display_start_with_config(const bsp_display_cfg_t *cfg)
{
    if (lvgl_port_init(&cfg->lvgl_port_cfg) != ESP_OK) {
        ESP_LOGE(TAG, "LVGL port not started");
        return NULL;
    }
    if (bsp_i2c_init() != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus not opened");
        return NULL;
    }
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
    if (screen_new(&io, &panel) != ESP_OK) {
        return NULL;
    }

    const lvgl_port_display_cfg_t display_config = {
        .io_handle = io,
        .panel_handle = panel,
        .buffer_size = cfg->buffer_size,
        .double_buffer = cfg->double_buffer,
        .hres = BSP_LCD_H_RES,
        .vres = BSP_LCD_V_RES,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = cfg->flags.buff_dma,
            .buff_spiram = cfg->flags.buff_spiram,
            /* Turned by the PPA in hardware (CONFIG_LVGL_PORT_ENABLE_PPA), area by area on the way to the frame buffer. */
            .sw_rotate = true,
        },
    };
    const lvgl_port_display_dsi_cfg_t dsi_config = {.flags = {.avoid_tearing = false}};
    lv_display_t *display = lvgl_port_add_disp_dsi(&display_config, &dsi_config);
    if (!display) {
        ESP_LOGE(TAG, "LVGL display not added");
        return NULL;
    }
    /* Landscape before anything is laid out: the UI reads 1280 x 800 from LVGL. LVGL turns the touch points back. */
    lvgl_port_lock(0);
    lv_display_set_rotation(display, LANDSCAPE);
    lvgl_port_unlock();

    s_touch = touch_start(display);
    return display;
}

lv_indev_t *bsp_display_get_input_dev(void)
{
    return s_touch;
}

bool bsp_display_lock(uint32_t timeout_ms)
{
    return lvgl_port_lock(timeout_ms);
}

void bsp_display_unlock(void)
{
    lvgl_port_unlock();
}
