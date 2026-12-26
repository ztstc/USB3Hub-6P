/**
 * @file bsp_hub.c
 * @brief CH637X 状态读取：SMBus 主机（硬件 I2C1）+ 块读解析
 *
 * 为什么从 GPIO 模拟改成硬件 I2C：
 *   bit-bang 的时序靠 esp_rom_delay_us() 忙等，一旦在某个 bit 中间被高优先级
 *   任务抢占 1ms，CH637 会判总线超时/收到 STOP，整个事务作废。而 LVGL 渲染
 *   一帧就是 9ms 的连续占用，两者同核必然互相踩。
 *   S3 的两个 I2C 控制器里，I2C_NUM_0 给了传感器总线（INA3221×2，
 *   V1.7 起仅此两片），I2C_NUM_1 原本空闲 —— 正好给 SMBus 用。
 *   换成硬件 I2C 后：时序由外设产生，不受调度影响；等待期间任务挂起，
 *   CPU 占用从"忙等 2ms"变成"几乎为 0"。
 *
 * 保留 bit-bang 实现（HUB_USE_BITBANG=1）用于对照验证：换硬件后先两边各读
 * 1000 次比对数据，确认解析一致再删。
 *
 * 硬件要求：SMBCLK/SMBDAT 各一颗 2.2k~4.7k 上拉到 3V3。
 *           CH637 复位期间 MCU 侧必须不拉低（I2C 主机初始化后自动释放）。
 */

#include "bsp_hub.h"
#include "bsp_pins.h"

#include <stdio.h>
#include <string.h>
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "bsp_hub";

#define HUB_USE_BITBANG   0        /* 1 = 用旧的 GPIO 模拟实现（仅用于对照） */
#define SMB_FREQ_HZ       100000   /* CH637 SMBus 只支持 100kHz */
#define SMB_TIMEOUT_MS    50
#define SMB_BLK_MAX       32       /* 手册：块读块写 ≤32 字节 */

static hub_status_t    s_st;
static bool            s_monitor_on;
static SemaphoreHandle_t s_bus_lock;
static volatile bool s_suspended;
static esp_err_t bsp_hub_hard_recover_locked(void);

static bool hub_lock(void)
{
    if (!s_bus_lock) s_bus_lock = xSemaphoreCreateRecursiveMutex();
    if (!s_bus_lock) return false;
    xSemaphoreTakeRecursive(s_bus_lock, portMAX_DELAY);
    return true;
}
static void hub_unlock(void)
{
    if (s_bus_lock) xSemaphoreGiveRecursive(s_bus_lock);
}
/* CH637X 速率块实测是小端：raw 如 8F 00 00 00 表示 143B/s，
 * 不是大端的 2.4GB/s。手册的例子按大端写，但板子上这颗 X 是反向。 */
static hub_parse_cfg_t s_cfg = { .big_endian = false, .rx_first = true };
static bool            s_inited;

#if !HUB_USE_BITBANG
static bool s_bus_ok;
static bool s_dev_ok;
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
#endif

/* ---------------- 底层传输 ---------------- */

#if HUB_USE_BITBANG
/* ---- 旧的 GPIO 模拟实现（保留对照） ---- */
#define SMB_HALF_US   5
#define SCL_H()  gpio_set_level(BSP_SMB_CLK, 1)
#define SCL_L()  gpio_set_level(BSP_SMB_CLK, 0)
#define DAT_H()  gpio_set_level(BSP_SMB_DAT, 1)
#define DAT_L()  gpio_set_level(BSP_SMB_DAT, 0)
#define DAT_R()  gpio_get_level(BSP_SMB_DAT)

static inline void dly(void) { esp_rom_delay_us(SMB_HALF_US); }

static void smb_start(void)
{
    DAT_H(); SCL_H(); dly();
    DAT_L(); dly();
    SCL_L(); dly();
}

static void smb_stop(void)
{
    DAT_L(); dly();
    SCL_H(); dly();
    DAT_H(); dly();
}

static void smb_write_bit(int bit)
{
    SCL_L(); dly();
    if (bit) DAT_H(); else DAT_L();
    dly();
    SCL_H(); dly();
    SCL_L(); dly();
}

static int smb_read_ack(void)
{
    int nack;
    DAT_H();
    SCL_L(); dly();
    SCL_H(); dly();
    nack = DAT_R();
    SCL_L(); dly();
    return nack;
}

static int smb_write_byte(uint8_t b)
{
    for (int i = 7; i >= 0; i--) smb_write_bit((b >> i) & 1);
    return smb_read_ack();
}

static uint8_t smb_read_byte(bool ack)
{
    uint8_t b = 0;
    DAT_H();
    for (int i = 0; i < 8; i++) {
        SCL_L(); dly();
        SCL_H(); dly();
        b = (uint8_t)((b << 1) | (DAT_R() & 1));
        SCL_L(); dly();
    }
    smb_write_bit(ack ? 0 : 1);
    return b;
}

static int smb_block_read(uint8_t reg, uint8_t *buf, int max)
{
    int nack, cnt;

    smb_start();
    nack  = smb_write_byte((uint8_t)(BSP_ADDR_CH637 << 1));
    nack |= smb_write_byte(reg);
    if (nack) { smb_stop(); return -1; }

    smb_start();
    nack = smb_write_byte((uint8_t)((BSP_ADDR_CH637 << 1) | 1));
    if (nack) { smb_stop(); return -2; }

    cnt = smb_read_byte(true);
    if (cnt <= 0 || cnt > max) { smb_read_byte(false); smb_stop(); return -3; }
    for (int i = 0; i < cnt; i++) buf[i] = smb_read_byte(i < (cnt - 1));
    smb_stop();
    return cnt;
}

static int smb_block_write(uint8_t reg, const uint8_t *data, int n)
{
    smb_start();
    int nack = smb_write_byte((uint8_t)(BSP_ADDR_CH637 << 1));
    nack |= smb_write_byte(reg);
    nack |= smb_write_byte((uint8_t)n);
    for (int i = 0; i < n; i++) nack |= smb_write_byte(data[i]);
    smb_stop();
    return nack ? -1 : 0;
}

#else
/* ---- 硬件 I2C 实现 ---- */

/**
 * SMBus 块读：S Addr|W [A] Cmd [A] Sr Addr|R [A] Count [A] Data... [N] P
 *
 * 坑：Count 是读出来才知道的，但硬件 I2C 要求一次事务给定期望长度
 * （中途停不下来，STOP 后从机读指针就复位了）。所以按 SMB_BLK_MAX+1
 * 一次性读满，再按首字节截断。SMBus 从机在主机持续供时钟时不会主动 NACK，
 * 多读的字节落在缓冲区尾部，丢弃即可。
 */
static int smb_block_read(uint8_t reg, uint8_t *buf, int max)
{
    uint8_t raw[SMB_BLK_MAX + 1];
    int want = SMB_BLK_MAX + 1;
    if (want > max + 1) want = max + 1;

    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, raw, want,
                                                SMB_TIMEOUT_MS);
    if (err != ESP_OK) {
        ESP_LOGD(TAG, "块读 0x%02X 失败: %s", reg, esp_err_to_name(err));
        return -1;
    }

    int cnt = raw[0];
    if (cnt <= 0 || cnt > max) return -3;
    memcpy(buf, raw + 1, cnt);
    return cnt;
}

/** SMBus 块写：S Addr|W [A] Cmd [A] Count [A] Data... [A] P（这里只写 1 字节） */
static int smb_block_write(uint8_t reg, const uint8_t *data, int n)
{
    uint8_t frame[2 + SMB_BLK_MAX];
    if (n > SMB_BLK_MAX) return -1;
    frame[0] = reg;
    frame[1] = (uint8_t)n;
    memcpy(&frame[2], data, n);

    esp_err_t err = i2c_master_transmit(s_dev, frame, n + 2, SMB_TIMEOUT_MS);
    if (err != ESP_OK) {
        ESP_LOGD(TAG, "块写 0x%02X 失败: %s", reg, esp_err_to_name(err));
        return -1;
    }
    return 0;
}
#endif

/* ---------------- 解析 ---------------- */

static hub_speed_t speed_of(uint8_t code)
{
    switch (code & 0x3) {
    case 0:  return HUB_SPD_LS;
    case 1:  return HUB_SPD_FS;
    case 2:  return HUB_SPD_HS;
    default: return HUB_SPD_SS;
    }
}

const char *bsp_hub_speed_str(hub_speed_t s)
{
    switch (s) {
    case HUB_SPD_LS: return "1.5M";
    case HUB_SPD_FS: return "12M";
    case HUB_SPD_HS: return "480M";
    case HUB_SPD_SS: return "5G";
    default:         return "—";
    }
}

static uint32_t be32(const uint8_t *p)
{
    if (s_cfg.big_endian) {
        return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    }
    return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
}

static void parse_rate(const uint8_t *blk, int group_idx, uint32_t *rx, uint32_t *tx)
{
    const uint8_t *g = blk + group_idx * 8;
    uint32_t a = be32(g), b = be32(g + 4);
    if (s_cfg.rx_first) { *rx = a; *tx = b; } else { *rx = b; *tx = a; }
}

/* ---------------- 对外接口 ---------------- */

esp_err_t bsp_hub_init(void)
{
#if HUB_USE_BITBANG
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << BSP_SMB_CLK) | (1ULL << BSP_SMB_DAT),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);
    SCL_H(); DAT_H();
#else
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port          = I2C_NUM_1,          /* I2C0 已给传感器总线 */
        .sda_io_num        = BSP_SMB_DAT,
        .scl_io_num        = BSP_SMB_CLK,
        .clk_source        = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false,   /* 用外部 2.2k~4.7k */
    };
    if (!s_bus_ok) {
        ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_bus), TAG, "I2C1 bus");
        s_bus_ok = true;
    }

    if (!s_dev_ok) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address  = BSP_ADDR_CH637,
            .scl_speed_hz    = SMB_FREQ_HZ,
        };
        ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev),
                            TAG, "CH637 device");
        s_dev_ok = true;
    }
#endif

    vTaskDelay(pdMS_TO_TICKS(30));   /* 等 CH637 POR 完成（手册 Trpor ≈ 25ms） */

    memset(&s_st, 0, sizeof(s_st));
    s_inited = true;

    uint8_t buf[SMB_BLK_MAX + 1];
    int n = smb_block_read(0xE4, buf, sizeof(buf));
    if (n < 0) {
        ESP_LOGW(TAG, "首次块读失败(%d)，CH637 可能未就绪或 SMBus 未开启", n);
        return ESP_FAIL;
    } else {
        ESP_LOGI(TAG, "CH637 应答正常，块读 %d 字节（%s）", n,
                 HUB_USE_BITBANG ? "bit-bang" : "hw-i2c");
    }
    return ESP_OK;
}

#if !HUB_USE_BITBANG
/* 主机开关机时 CH637 的 SMBus 从机若正好卡在半个字节中间，可能把 SDA
 * 一直拉低，导致控制器重建后仍然超时。用 9 个 SCL 脉冲把从机移位状态
 * 走完，再发 STOP 释放总线；随后才可以重新 i2c_new_master_bus。 */
static void smb_bus_clear(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << BSP_SMB_CLK) | (1ULL << BSP_SMB_DAT),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);
    gpio_set_level(BSP_SMB_CLK, 1);
    gpio_set_level(BSP_SMB_DAT, 1);
    esp_rom_delay_us(10);
    for (int i = 0; i < 9; i++) {
        gpio_set_level(BSP_SMB_CLK, 0);
        esp_rom_delay_us(5);
        gpio_set_level(BSP_SMB_CLK, 1);
        esp_rom_delay_us(5);
    }
    /* STOP：SCL 高时 SDA 先低后高 */
    gpio_set_level(BSP_SMB_DAT, 0);
    esp_rom_delay_us(5);
    gpio_set_level(BSP_SMB_CLK, 1);
    esp_rom_delay_us(5);
    gpio_set_level(BSP_SMB_DAT, 1);
    esp_rom_delay_us(10);
    ESP_LOGW(TAG, "SMBus 清总线：9 脉冲后 SDA=%d SCL=%d",
             gpio_get_level(BSP_SMB_DAT), gpio_get_level(BSP_SMB_CLK));
}
#endif

/**
 * 辅助供电先上电、USB host 后接入时，CH637 可能尚未就绪，开机一次的初始化
 * 没有被后续轮询补回来，导致端口状态一直全空但 INA 有负载。此时由
 * acq_slow 检测并调用本函数：总线活着就重新写 E8 开启速率统计，总线卡死
 * 就释放 I2C 设备/总线后重做初始化。
 */
static esp_err_t bsp_hub_recover_locked(void)
{
#if HUB_USE_BITBANG
    s_inited = false;
    return bsp_hub_init();
#else
    if (s_inited && s_bus_ok && s_dev_ok) {
        uint8_t buf[SMB_BLK_MAX + 1];
        int n = smb_block_read(0xE4, buf, sizeof(buf));
        if (n >= 5) {
            ESP_LOGW(TAG, "CH637 状态全空但系统仍有负载，重新开启速率统计");
            return bsp_hub_enable_speed_monitor(true);
        }
    }
    return bsp_hub_hard_recover_locked();
#endif
}

/** 无论当前能否读到块，强制释放并重建 SMBus；用于状态为全零但 HID 仍在线的情况。 */
static esp_err_t bsp_hub_hard_recover_locked(void)
{
#if HUB_USE_BITBANG
    s_inited = false;
    return bsp_hub_init();
#else
    ESP_LOGW(TAG, "CH637 强制重建 SMBus（清总线 + 重新初始化 + 开启速率统计）");
    s_inited = false;
    if (s_dev_ok && s_dev) {
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        s_dev_ok = false;
    }
    if (s_bus_ok && s_bus) {
        i2c_del_master_bus(s_bus);
        s_bus = NULL;
        s_bus_ok = false;
    }
    smb_bus_clear();
    esp_err_t e = bsp_hub_init();
    if (e == ESP_OK) e = bsp_hub_enable_speed_monitor(true);
    return e;
#endif
}

esp_err_t bsp_hub_enable_speed_monitor(bool en)
{
#if !HUB_USE_BITBANG
    if (!s_dev_ok || !s_dev) return ESP_ERR_INVALID_STATE;
#endif
    /* CH637X 的 0xE8 单独块读会返回非 1 字节的 Count（实测 -3），
     * 但 0xE4 起一次块读 32 字节里包含 0xE4..0xE8，第 5 字节就是 E8。
     * 从 E4 块里取 E8 原值，再单独块写 E8，避免误判为不支持。 */
    uint8_t block[SMB_BLK_MAX + 1];
    int n = smb_block_read(0xE4, block, sizeof(block));
    if (n < 5) {
        ESP_LOGW(TAG, "读 0xE4 失败(%d)，无法取 0xE8", n);
        return ESP_FAIL;
    }
    uint8_t v = block[4];
    /* bit3-1 = 110 使能实时速率统计；其余位保持原值（含 7# 口状态） */
    if (en) v = (uint8_t)((v & ~0x0E) | 0x0C);
    else    v = (uint8_t)(v & ~0x0E);

    if (smb_block_write(0xE8, &v, 1) != 0) {
        ESP_LOGW(TAG, "写 0xE8 失败");
        return ESP_FAIL;
    }
    s_monitor_on = en;
    ESP_LOGI(TAG, "实时速率统计 %s", en ? "已开启" : "已关闭");
    return ESP_OK;
}

static esp_err_t bsp_hub_poll_locked(hub_status_t *out)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;

    uint8_t buf[SMB_BLK_MAX + 1];
    int n = smb_block_read(0xE4, buf, sizeof(buf));   /* 0xE4..0xE8 一次读完 */
    if (n < 5) {
        /* 读不到就如实报错，不伪装成"全部未连接"（上层要显示"状态未知"） */
        return ESP_FAIL;
    }

    s_st.upstream_u3    = (buf[0] & 0x40) != 0;
    s_st.upstream_u2    = (buf[0] & 0x04) != 0;
    /* 0xE4 里 bit5-4 只描述 U3 侧速率、bit1-0 只描述 U2 侧速率（手册 5.7）。
     * 上行只跑 USB2 时 bit6=0，bit5-4 保持 00（=低速）——照旧直接读 bit5-4
     * 会把它显示成「1.5M」，比真实值低两个档。必须「哪一侧连着就读哪一侧」。 */
    if (s_st.upstream_u3) {
        s_st.upstream_speed = speed_of((buf[0] >> 4) & 0x3);
    } else if (s_st.upstream_u2) {
        s_st.upstream_speed = speed_of(buf[0] & 0x3);
    } else {
        s_st.upstream_speed = HUB_SPD_NONE;
    }

    for (int i = 0; i < HUB_PORT_NUM; i++) {
        uint8_t b  = buf[1 + (i / 2)];
        bool    hi = (i % 2) == 0;
        uint8_t conn = hi ? ((b >> 6) & 0x1) : ((b >> 2) & 0x1);
        uint8_t spd  = hi ? ((b >> 4) & 0x3) : (b & 0x3);
        s_st.port[i].connected = conn != 0;
        s_st.port[i].speed     = conn ? speed_of(spd) : HUB_SPD_NONE;
        if (!conn) { s_st.port[i].rx_bps = 0; s_st.port[i].tx_bps = 0; }
    }

    s_st.seq++;
    if (out) *out = s_st;
    return ESP_OK;
}

static esp_err_t bsp_hub_poll_rates_locked(void)
{
    if (!s_monitor_on) return ESP_ERR_INVALID_STATE;

    /* 手册 5.7：0xEB 起 32 字节 = 1#~4#（U2 侧）、0xEC 起 24 字节 = 5#~7#、
     * 0xED 起 32 字节 = 1#~4#（U3 侧）、0xEE 起 16 字节 = 5#~6#。
     * 每组 8 字节 = 该口 [下传, 上传]，值是**字节/秒**，不是累计量。
     * 手册的例子：前 4 字节 0x00A00000 表示 1# 口实时下传 10 MB/s。 */

    /* 每个口按当前握手档位只读对应侧的速率块：
     *   LS/FS/HS（USB2 鼠标键盘、U 盘降速） -> 0xEB/0xEC（U2）
     *   SS（5G）                              -> 0xED/0xEE（U3）
     * 不能对同一口把两侧取 max：鼠标是 USB2，U3 块的残值会显示成
     * 2800MB/s 之类的假高值。 */
    bool need_l = false, need_h = false, need_u3_l = false, need_u3_h = false;
    for (int i = 0; i < 4; i++) {
        if (!s_st.port[i].connected) continue;
        if (s_st.port[i].speed == HUB_SPD_SS) need_u3_l = true; else need_l = true;
    }
    for (int i = 4; i < HUB_PORT_NUM; i++) {
        if (!s_st.port[i].connected) continue;
        if (s_st.port[i].speed == HUB_SPD_SS) need_u3_h = true; else need_h = true;
    }

    uint32_t rx[HUB_PORT_NUM] = { 0 }, tx[HUB_PORT_NUM] = { 0 };
    uint32_t rx3[HUB_PORT_NUM] = { 0 }, tx3[HUB_PORT_NUM] = { 0 };
    uint8_t  blk[32];
    bool     ok = true;

    if (need_l) {
        if (smb_block_read(0xEB, blk, 32) >= 32) {
            for (int i = 0; i < 4; i++) parse_rate(blk, i, &rx[i], &tx[i]);
        } else ok = false;
    }
    if (need_h) {
        /* 手册写 24 字节，但 CH637X 实测块读可能返回 32 字节的整包；
         * 按 32 接收，只解析前 3 组。 */
        int n = smb_block_read(0xEC, blk, 32);
        if (n >= 24) {
            for (int i = 0; i < 3; i++) parse_rate(blk, i, &rx[4 + i], &tx[4 + i]);
        } else ok = false;
    }
    if (need_u3_l) {
        if (smb_block_read(0xED, blk, 32) >= 32) {
            for (int i = 0; i < 4; i++) parse_rate(blk, i, &rx3[i], &tx3[i]);
        } else ok = false;
    }
    if (need_u3_h) {
        int n = smb_block_read(0xEE, blk, 32);
        if (n >= 16) {
            for (int i = 0; i < 2; i++) parse_rate(blk, i, &rx3[4 + i], &tx3[4 + i]);
        } else ok = false;
    }

    /* 没连接的口强制归零：芯片对空口的读数可能是上一次的残值。 */
    for (int i = 0; i < HUB_PORT_NUM; i++) {
        bool conn = s_st.port[i].connected;
        bool ss   = s_st.port[i].speed == HUB_SPD_SS;
        s_st.port[i].rx_bps = conn ? (ss ? rx3[i] : rx[i]) : 0;
        s_st.port[i].tx_bps = conn ? (ss ? tx3[i] : tx[i]) : 0;
    }
    s_st.rates_ok = ok;
    return ok ? ESP_OK : ESP_FAIL;
}

const char *bsp_hub_rate_str(uint32_t bytes_per_s, char *buf, size_t n)
{
    if (bytes_per_s >= 1024u * 1024u) {
        snprintf(buf, n, "%.1f MB/s", (double)bytes_per_s / (1024.0 * 1024.0));
    } else if (bytes_per_s >= 1024u) {
        snprintf(buf, n, "%.0f KB/s", (double)bytes_per_s / 1024.0);
    } else {
        snprintf(buf, n, "%u B/s", (unsigned)bytes_per_s);
    }
    return buf;
}

const hub_status_t *bsp_hub_snapshot(void)
{
    return &s_st;
}

void bsp_hub_set_parse_cfg(const hub_parse_cfg_t *cfg)
{
    if (cfg) s_cfg = *cfg;
}

/* 所有 SMBus 公共入口串行化：轮询、速率、恢复、重启前静默不能互相踩总线。 */
esp_err_t bsp_hub_poll(hub_status_t *out)
{
    if (s_suspended || !hub_lock()) return ESP_ERR_INVALID_STATE;
    esp_err_t e = s_suspended ? ESP_ERR_INVALID_STATE : bsp_hub_poll_locked(out);
    hub_unlock();
    return e;
}
esp_err_t bsp_hub_poll_rates(void)
{
    if (s_suspended || !hub_lock()) return ESP_ERR_INVALID_STATE;
    esp_err_t e = s_suspended ? ESP_ERR_INVALID_STATE : bsp_hub_poll_rates_locked();
    hub_unlock();
    return e;
}
esp_err_t bsp_hub_recover(void)
{
    if (s_suspended || !hub_lock()) return ESP_ERR_INVALID_STATE;
    esp_err_t e = s_suspended ? ESP_ERR_INVALID_STATE : bsp_hub_recover_locked();
    hub_unlock();
    return e;
}
esp_err_t bsp_hub_hard_recover(void)
{
    if (s_suspended || !hub_lock()) return ESP_ERR_INVALID_STATE;
    esp_err_t e = s_suspended ? ESP_ERR_INVALID_STATE : bsp_hub_hard_recover_locked();
    hub_unlock();
    return e;
}
void bsp_hub_quiesce(void)
{
    if (!hub_lock()) return;
    s_suspended = true;
    hub_unlock();
}

int bsp_hub_read_cfg(uint8_t reg, uint8_t *buf, int cap)
{
    if (s_suspended || !buf || cap <= 0 || !hub_lock()) return -100;
    int n = s_suspended ? -100 : smb_block_read(reg, buf, cap);
    hub_unlock();
    return n;
}

int bsp_hub_write_cfg(uint8_t reg, const uint8_t *buf, int n)
{
    if (s_suspended || !buf || n <= 0 || !hub_lock()) return -100;
    int r = s_suspended ? -100 : smb_block_write(reg, buf, n);
    hub_unlock();
    return r;
}
