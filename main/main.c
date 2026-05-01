#include <stdio.h>

// ESP errors, logging, events
#include "esp_err.h"
#include "esp_log.h"
#include "esp_event.h"

// GPIO
#include "driver/gpio.h"
#include "soc/gpio_struct.h"

// I2C
#include "driver/i2c_master.h"

// LCD drivers
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_ili9341.h"
#include "esp_random.h" 

// Ethernet drivers
#include "esp_eth.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_eth_phy_w5500.h"
#include "esp_eth_mac_w5500.h"

// I2C Basics
#define PIN_NUM_I2C_SDA 12
#define PIN_NUM_I2C_SCL 11
#define I2C_FREQ 400000
#define I2C_PORT 0

// I2C Addresses
#define I2C_ADDR_AXP2101 0x34 // PMU
#define I2C_ADDR_AW9523B 0x58 // GPIO Expander

// Common SPI Defines
#define SPI_HOST_ID     SPI2_HOST
#define PIN_NUM_MISO    35
#define PIN_NUM_MOSI    37
#define PIN_NUM_CLK     36 

// SD Card Reader
#define PIN_NUM_SXC_CS      4

// LCD pins
#define PIN_NUM_LCD_CS      3
#define PIN_NUM_LCD_DC      35 

// LCD Attributes
#define LCD_H_RES 320
#define LCD_V_RES 240
#define LCD_H_OFF 0
#define LCD_V_OFF 0
#define LCD_IMG_SIZE (LCD_H_RES * LCD_V_RES * sizeof(uint16_t))

// LCD backlight via AXP2101 PMU (I2C)
// LCD reset via AW9523B GPIO Expander (I2C)

/*
 * M5Stack Shims
 */

// RA-02
#define PIN_NUM_433_CS  18
#define PIN_NUM_433_RST  17
#define PIN_NUM_433_DIO0  8
#define PIN_NUM_433_DIO2  2

// RA-01
#define PIN_NUM_868_CS  6
#define PIN_NUM_868_RST  5
#define PIN_NUM_868_DIO0  10

// Ethernet pins
#define PIN_NUM_ETH_CS      9
#define PIN_NUM_ETH_RST     7
#define PIN_NUM_ETH_INT     14

static const char *TAG = "CORES3_SPI_TEST";
static esp_event_handler_instance_t eth_ev_instance = NULL;

// Event handler for Ethernet events
static void eth_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    uint8_t mac_addr[6] = {0};
    // we can get the ethernet driver handle from event data
    esp_eth_handle_t eth_handle = *(esp_eth_handle_t *)event_data;

    switch (event_id) {
    case ETHERNET_EVENT_CONNECTED:
        esp_eth_ioctl(eth_handle, ETH_CMD_G_MAC_ADDR, mac_addr);
        ESP_LOGI(TAG, "Ethernet Link Up");
        ESP_LOGI(TAG, "Ethernet HW Addr %02x:%02x:%02x:%02x:%02x:%02x",
                    mac_addr[0], mac_addr[1], mac_addr[2], mac_addr[3], mac_addr[4], mac_addr[5]);
        break;
    case ETHERNET_EVENT_DISCONNECTED:
        ESP_LOGI(TAG, "Ethernet Link Down");
        break;
    case ETHERNET_EVENT_START:
        ESP_LOGI(TAG, "Ethernet Started");
        break;
    case ETHERNET_EVENT_STOP:
        ESP_LOGI(TAG, "Ethernet Stopped");
        break;
    default:
        break;
    }
}

// Event handler for TCP/IP events
static void got_ip_event_handler(void *arg, esp_event_base_t event_base,
    int32_t event_id, void *event_data)
{
    ip_event_got_ip_t *event = (ip_event_got_ip_t *) event_data;
    const esp_netif_ip_info_t *ip_info = &event->ip_info;

    ESP_LOGI(TAG, "Ethernet Got IP Address");
    ESP_LOGI(TAG, "~~~~~~~~~~~");
    ESP_LOGI(TAG, "ETHIP:" IPSTR, IP2STR(&ip_info->ip));
    ESP_LOGI(TAG, "ETHMASK:" IPSTR, IP2STR(&ip_info->netmask));
    ESP_LOGI(TAG, "ETHGW:" IPSTR, IP2STR(&ip_info->gw));
    ESP_LOGI(TAG, "~~~~~~~~~~~");
}

esp_eth_handle_t *setup_w5500poe(esp_lcd_spi_bus_handle_t spi_host_id) {
    esp_err_t ret = ESP_OK;

    /*
     * Start Physical layer
     */ 
    // Config PHY and MAC
    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    mac_config.rx_task_stack_size = 3072;
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.phy_addr = 1;
    phy_config.reset_gpio_num = PIN_NUM_ETH_RST;

    // Install interrupt service for W5500
    ret = gpio_install_isr_service(0);
    ESP_ERROR_CHECK(ret);

    // SPI configuration for the device
    spi_device_interface_config_t spidev_config = {
        .command_bits = 16,
        .address_bits = 8,
        .clock_speed_hz = 33 * 1000 * 1000, // Minimum reliable speed
        .mode = 0, 
        .spics_io_num = PIN_NUM_ETH_CS,
        .queue_size = 20,
    };

    // W5500 Ethernet SPI driver
    eth_w5500_config_t w5500_config = ETH_W5500_DEFAULT_CONFIG(spi_host_id, &spidev_config); 
    w5500_config.int_gpio_num = PIN_NUM_ETH_INT;
    esp_eth_mac_t *mac = esp_eth_mac_new_w5500(&w5500_config, &mac_config);
    esp_eth_phy_t *phy = esp_eth_phy_new_w5500(&phy_config);

    // Install the event-driven Ethernet Driver
    esp_eth_handle_t *eth_handle = NULL;
    eth_handle = calloc(1, sizeof(esp_eth_handle_t));
    esp_eth_config_t eth_config = ETH_DEFAULT_CONFIG(mac, phy);
    ret = esp_eth_driver_install(&eth_config, eth_handle);
    ESP_ERROR_CHECK(ret);

    // MAC Address Set
    uint8_t eth_mac[6] = {0};
    ESP_ERROR_CHECK(esp_read_mac(eth_mac, ESP_MAC_ETH));
    ESP_ERROR_CHECK(esp_eth_ioctl(*eth_handle, ETH_CMD_S_MAC_ADDR, eth_mac));

    /* 
     * Start Network Layer
     */
    ret = esp_netif_init();
    ESP_ERROR_CHECK(ret);

    // Background event loop
    ret = esp_event_loop_create_default();
    ESP_ERROR_CHECK(ret);

    // Netif setup defaults
    esp_netif_config_t netif_config = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = NULL;
    netif = esp_netif_new(&netif_config);
    assert(netif);

    // Attach Network to Data Link
    esp_eth_netif_glue_handle_t eth_netif_glue = esp_eth_new_netif_glue(*eth_handle);
    assert(eth_netif_glue);

    ret = esp_netif_attach(netif, eth_netif_glue);
    ESP_ERROR_CHECK(ret);

    /* 
     * EVENT HANDLING
     */
    
    // Add the Ethernet event handler
    ret = esp_event_handler_instance_register(ETH_EVENT, ESP_EVENT_ANY_ID, &eth_event_handler, NULL, &eth_ev_instance); 
    ESP_ERROR_CHECK(ret);

    // Add the IP event handler
    ret = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &got_ip_event_handler, NULL, &eth_ev_instance);
    ESP_ERROR_CHECK(ret);

    // Now start OSI Layer 2: Data Link
    ret = esp_eth_start(*eth_handle);
    ESP_ERROR_CHECK(ret);

    return eth_handle;
}

/*
 ******** LCD Panel ********
 */
esp_lcd_panel_handle_t setup_lcd_panel(esp_lcd_spi_bus_handle_t spi_host_id) 
{
    esp_err_t ret;

    // Set up the LCD panel SPI 244 x  360 (87840 x )
    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = PIN_NUM_LCD_DC,
        .cs_gpio_num = PIN_NUM_LCD_CS,
        .pclk_hz = SPI_MASTER_FREQ_9M, 
        .spi_mode = 0,
        .trans_queue_depth = 1,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    
    ret = esp_lcd_new_panel_io_spi(spi_host_id, &io_config, &io_handle);
    ESP_ERROR_CHECK(ret);

    // Set up a LCD panel handle for use in operations
    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = -1, 
        .bits_per_pixel = 16,
    };
    ret = esp_lcd_new_panel_ili9341(io_handle, &panel_config, &panel_handle);
    ESP_ERROR_CHECK(ret);

    // Obligatory LCD panel reset
    printf("Reset LCD\n");
    ret = esp_lcd_panel_reset(panel_handle);
    ESP_ERROR_CHECK(ret);
    vTaskDelay(150 / portTICK_PERIOD_MS);

    // Initialise LCD panel per its type
    printf("Initialise LCD\n");
    ret = esp_lcd_panel_init(panel_handle);
    ESP_ERROR_CHECK(ret);
    vTaskDelay(10 / portTICK_PERIOD_MS);

    // Set the border offsets
    ret = esp_lcd_panel_set_gap(panel_handle, LCD_H_OFF, LCD_V_OFF);
    ESP_ERROR_CHECK(ret);

    // Bit-wise invert the colour data
    ret = esp_lcd_panel_invert_color(panel_handle, true);
    ESP_ERROR_CHECK(ret);
    vTaskDelay(10 / portTICK_PERIOD_MS);

    // Turn on the display
    printf("Turn on LCD\n");
    ret = esp_lcd_panel_disp_on_off(panel_handle, true);
    ESP_ERROR_CHECK(ret);
    vTaskDelay(10 / portTICK_PERIOD_MS);

    return panel_handle;
}

/*
 ******** Generic SPI ********
 */

void setup_spi_bus(esp_lcd_spi_bus_handle_t spi_host_id) 
{
    esp_err_t ret;

    // SPI bus configuration
    spi_bus_config_t bus_cfg = {
        .miso_io_num = PIN_NUM_MISO,
        .mosi_io_num = PIN_NUM_MOSI,
        .sclk_io_num = PIN_NUM_CLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_IMG_SIZE, // LCD canvas 
    };
    ret = spi_bus_initialize(spi_host_id, &bus_cfg, SPI_DMA_CH_AUTO);
    ESP_ERROR_CHECK(ret);
}

/*
 ******** I2C Setup ********
 */

 void setup_i2c_bus(void) {
    esp_err_t ret;

    i2c_master_bus_config_t i2c_bus_config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = 0,
        .scl_io_num = PIN_NUM_I2C_SCL,
        .sda_io_num = PIN_NUM_I2C_SDA,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    i2c_master_bus_handle_t i2c_bus_handle;
    ret = i2c_new_master_bus(&i2c_bus_config, &i2c_bus_handle);
    ESP_ERROR_CHECK(ret);    
}

i2c_master_dev_handle_t setup_i2c_dev(i2c_port_num_t i2c_port_num, uint16_t i2c_addr) 
{
    esp_err_t ret;

    i2c_master_bus_handle_t i2c_bus_handle;
    ret = i2c_master_get_bus_handle(0, &i2c_bus_handle);
    ESP_ERROR_CHECK(ret);

    i2c_device_config_t i2c_dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = i2c_addr,
        .scl_speed_hz = I2C_FREQ,
    };

    i2c_master_dev_handle_t i2c_dev_handle;
    ret = i2c_master_bus_add_device(i2c_bus_handle, &i2c_dev_config, &i2c_dev_handle);
    ESP_ERROR_CHECK(ret);

    return i2c_dev_handle;
}

void app_main(void)
{
    esp_err_t ret;

    // Pause to avoid development-induced crash-loop
    vTaskDelay(10000 / portTICK_PERIOD_MS);

    // CoreS3 - Initialise I2C bus
    setup_i2c_bus();

    // CoreS3 - Prep the PMU and GPIO expander
    i2c_master_dev_handle_t axp2101_handle = setup_i2c_dev(I2C_PORT, I2C_ADDR_AXP2101);
    i2c_master_dev_handle_t aw9523b_handle = setup_i2c_dev(I2C_PORT, I2C_ADDR_AW9523B);

    // CoreS3 - Push/Pull on
    uint8_t aw_push_pull_on[2] = { 0x11, 0x10 };
    ret = i2c_master_transmit(aw9523b_handle, &aw_push_pull_on[0], 2, -1);
    ESP_ERROR_CHECK(ret);

    // CoreS3 - LCD Backlight Voltage - AXP2101: dldo1 voltage (0x99) = 100% brightness (0x17)
    uint8_t lcd_lite_voltage[2] = { 0x99, 0x17 };
    ret = i2c_master_transmit(axp2101_handle, &lcd_lite_voltage[0], 2, -1);
    ESP_ERROR_CHECK(ret);

    // CoreS3 - Read AXP2101 reg 0x90: LDOS ON/OFF
    uint8_t ldos_keypair[2] = { 0x90, 0x00 };
    ret = i2c_master_transmit_receive(axp2101_handle, &ldos_keypair[0], 1, &ldos_keypair[1], 1, -1);
    ESP_ERROR_CHECK(ret);

    // CoreS3 - Write AXP2101 reg 0x90: LCD Backlight on (bit7: dldo1)
    ldos_keypair[1] |= 0x80;
    ret = i2c_master_transmit(axp2101_handle, &ldos_keypair[0], 2, -1);
    ESP_ERROR_CHECK(ret);

    // CoreS3 - LCD Power On - PMU Port 1, LCD RST = HIGH
    uint8_t lcd_power_on[2] = { 0x03, 0x02 };
    ret = i2c_master_transmit(aw9523b_handle, &lcd_power_on[0], 2, -1);
    ESP_ERROR_CHECK(ret);

    // Pull SPI CS HIGH for all attached SPI devices
    gpio_set_direction(PIN_NUM_ETH_CS, GPIO_MODE_OUTPUT);
    gpio_set_direction(PIN_NUM_SXC_CS, GPIO_MODE_OUTPUT);
    gpio_set_direction(PIN_NUM_LCD_CS, GPIO_MODE_OUTPUT);
    gpio_set_direction(PIN_NUM_868_CS, GPIO_MODE_OUTPUT);
    gpio_set_direction(PIN_NUM_433_CS, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_NUM_ETH_CS, 1);
    gpio_set_level(PIN_NUM_SXC_CS, 1);
    gpio_set_level(PIN_NUM_LCD_CS, 1);
    gpio_set_level(PIN_NUM_868_CS, 1);
    gpio_set_level(PIN_NUM_433_CS, 1);

    // Initialise SPI bus
    setup_spi_bus(SPI_HOST_ID);

    // W5500 setup - return a handle for debugging?
    esp_eth_handle_t *w5500poe_handle = setup_w5500poe(SPI_HOST_ID);
    assert(w5500poe_handle);

    // LCD setup
    esp_lcd_panel_handle_t lcdpanel_handle = setup_lcd_panel(SPI_HOST_ID);
    assert(lcdpanel_handle);  
    uint8_t *canvas = heap_caps_malloc(LCD_IMG_SIZE, MALLOC_CAP_SPIRAM);

    // Loop forever
    while(1) {
        // LCD Panel - random fill
        esp_fill_random(canvas, LCD_IMG_SIZE);
        printf("LCD Panel: Change\n");
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(lcdpanel_handle, 0, 0, LCD_H_RES, LCD_V_RES, canvas));
        vTaskDelay(5000 / portTICK_PERIOD_MS);
    }
}
