/**
 * @file bsp_monitor.c
 * @brief INA3221 ×2（6 通道）电压/电流采集 —— V1.6 定稿驱动 / V1.7 只读化
 *
 * 硬件（V1.6，只测 6 个用户口；V1.7 去掉 AW9523B）：
 *   INA3221 #0 @0x40  CH1/2/3 → ch0/1/2 → 用户口 1#/2#/3#
 *   INA3221 #1 @0x41  CH1/2/3 → ch3/4/5 → 用户口 4#/5#/6#
 *   I2C0 由 bsp_i2c.c 统一创建；V1.9 起这条总线上还有触摸（0x3B），
 *   三个地址互不冲突。本文件只负责加自己的两个 device。
 *
 * 与旧 INA226 + TCA9548A 方案的本质差异：
 *   1. 无 mux：两片靠硬接线地址直挂总线，一轮采样只有 2 次 I2C 事务
 *      （旧方案 6 通道 = 6×mux_select + 12×单寄存器读 = 18 次，8 通道时 24 次）。
 *   2. 0x01~0x06 是连续寄存器，每片 1 次 block read 读回 12 B 即可拿到
 *      3 通道的 shunt + bus，寄存器指针会自动递增。
 *   3. **无 CAL 寄存器、无功率寄存器**：INA3221 只报 shunt/bus 电压，
 *      current_ma / power_mw 全部软件算（见 ina3221_conv.h）。
 *      旧代码的 INA_CAL_VAL=2048 / INA_REG_POWER / SHUNT_LSB_UV=2.5 全部作废。
 *   4. 每通道各有 Critical / Warning 限幅寄存器，可做硬件级过流预警。
 *
 * 【V1.7 零点标定的前提变化】
 * V1.6 时 bsp_board_init() 先调本 init()、再由 MCU 逐口上电，所以 init()
 * 执行时 6 个口的 CH217A EN# 确定全关，总线真正空载。
 * V1.7 起 EN# 交给 CH637X 的 PWREN# 组级直驱，MCU 不再保证启动时端口
 * 无电（若 CH637X 上电即默认使能下游 VBUS、或热重启时口上仍插着设备）。
 * 因此 zero_calibrate() 增加一道保险：**只把确实空载的通道计入零点平均**，
 * 带载通道直接跳过并保持零点为 0，避免把设备电流误标定成偏移。
 * 这是"只读架构"下唯一还能做的补偿；EVT 需实测 CH637X 上电时 PWREN# 的
 * 默认态，并在必要时把标定挪到确认空载的时刻。
 */

#include "bsp_monitor.h"
#include "bsp_i2c.h"
#include "bsp_pins.h"
#include "ina3221_conv.h"

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "bsp_mon";

/* I2C0 由 bsp_i2c.c 统一创建（V1.8 起还要挂触摸），本文件只管器件。 */
#define I2C_HZ          (400 * 1000)
#define I2C_TIMEOUT_MS  100
#define MON_CAL_NS      "usbhub_cal"
#define MON_CAL_KEY     "zero"

/* ---------------- INA3221 寄存器映射 ---------------- */
#define REG_CONFIG          0x00
#define REG_CH1_SHUNT       0x01
#define REG_CH1_BUS         0x02
#define REG_CH2_SHUNT       0x03
#define REG_CH2_BUS         0x04
#define REG_CH3_SHUNT       0x05
#define REG_CH3_BUS         0x06
#define REG_CH1_CRITICAL    0x07
#define REG_CH1_WARNING     0x08
#define REG_CH2_CRITICAL    0x09
#define REG_CH2_WARNING     0x0A
#define REG_CH3_CRITICAL    0x0B
#define REG_CH3_WARNING     0x0C
#define REG_SHUNT_SUM       0x0D
#define REG_SUM_LIMIT       0x0E
#define REG_MASK_ENABLE     0x0F
#define REG_MFG_ID          0xFE
#define REG_DIE_ID          0xFF

#define MFG_ID_TI           0x5449   /* "TI" */
#define DIE_ID_INA3221      0x3220

/* 配置寄存器 0x00 位域（reset = 0x7127） */
#define CFG_RST             (1u << 15)
#define CFG_CH_EN_ALL       (0x7u << 12)   /* bit14~12：CH1/2/3 全开 */
#define CFG_AVG(n)          (((uint16_t)(n) & 0x7u) << 9)
#define CFG_VBUS_CT(n)      (((uint16_t)(n) & 0x7u) << 6)
#define CFG_VSH_CT(n)       (((uint16_t)(n) & 0x7u) << 3)
#define CFG_MODE(n)         ((uint16_t)(n) & 0x7u)

/* Mask/Enable 0x0F：CEN(bit10) + WEN(bit11) 让 Critical/Warning 锁存到 flag */
#define ME_CEN              (1u << 10)
#define ME_WEN              (1u << 11)

/* ---------------- Kconfig 取值（sdkconfig 未重生成时给安全兜底） ---------------- */
#ifndef CONFIG_BSP_MON_SHUNT_MOHM
#define MON_SHUNT_MOHM      20.0f
#else
#define MON_SHUNT_MOHM      ((float)CONFIG_BSP_MON_SHUNT_MOHM)
#endif

#ifndef CONFIG_BSP_MON_AVG
#define MON_AVG             1       /* 001 = 4 次平均 */
#else
#define MON_AVG             CONFIG_BSP_MON_AVG
#endif
#ifndef CONFIG_BSP_MON_VSHCT
#define MON_VSHCT           3       /* 011 = 588 µs */
#else
#define MON_VSHCT           CONFIG_BSP_MON_VSHCT
#endif
#ifndef CONFIG_BSP_MON_VBUSCT
#define MON_VBUSCT          3       /* 011 = 588 µs */
#else
#define MON_VBUSCT          CONFIG_BSP_MON_VBUSCT
#endif

#if defined(CONFIG_BSP_MON_ZERO_CAL)
#define MON_DO_ZERO_CAL     1
#else
#define MON_DO_ZERO_CAL     0
#endif
#ifndef CONFIG_BSP_MON_ZERO_CAL_SAMPLES
#define MON_ZERO_SAMPLES    8
#else
#define MON_ZERO_SAMPLES    CONFIG_BSP_MON_ZERO_CAL_SAMPLES
#endif

#if defined(CONFIG_BSP_MON_ALERT_LIMITS)
#define MON_DO_ALERT        1
#else
#define MON_DO_ALERT        0
#endif
#ifndef CONFIG_BSP_MON_CRITICAL_MA
#define MON_CRITICAL_MA     1500.0f /* 与 CH217A 1.5A 限流档对齐 */
#else
#define MON_CRITICAL_MA     ((float)CONFIG_BSP_MON_CRITICAL_MA)
#endif
#ifndef CONFIG_BSP_MON_WARNING_MA
#define MON_WARNING_MA      1200.0f
#else
#define MON_WARNING_MA      ((float)CONFIG_BSP_MON_WARNING_MA)
#endif

/* 默认配置：3 通道全开 / AVG=4 / VBUSCT=588µs / VSHCT=588µs /
 * MODE=111（shunt + bus 连续转换）→ 0x72DF */
#define MON_CONFIG_VAL      (uint16_t)(CFG_CH_EN_ALL | CFG_AVG(MON_AVG) | \
                                       CFG_VBUS_CT(MON_VBUSCT) | \
                                       CFG_VSH_CT(MON_VSHCT) | CFG_MODE(7))

#define DEV_NUM             2
#define CH_PER_DEV          3
#define CH_TOTAL            (DEV_NUM * CH_PER_DEV)   /* = BSP_MON_CH_NUM = 6 */

_Static_assert(BSP_MON_CH_NUM == CH_TOTAL,
               "INA3221 x2 gives exactly 6 channels; keep BSP_MON_CH_NUM in sync");

static const uint8_t s_addr[DEV_NUM] = {
    BSP_ADDR_INA3221_0,
    BSP_ADDR_INA3221_1,
};
#if MON_DO_ALERT
/* 只在开启限幅告警时才需要这两张表；否则 -Werror=unused-const-variable 会报错 */
static const uint8_t s_crit_reg[CH_PER_DEV] = {
    REG_CH1_CRITICAL, REG_CH2_CRITICAL, REG_CH3_CRITICAL,
};
static const uint8_t s_warn_reg[CH_PER_DEV] = {
    REG_CH1_WARNING, REG_CH2_WARNING, REG_CH3_WARNING,
};
#endif

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev[DEV_NUM];
static bool   s_dev_ok[DEV_NUM];        /* ID 校验 + 配置写回通过 */
static float  s_zero[CH_TOTAL];         /* 各通道空载 shunt raw 偏移（raw 单位） */

/* ---------------- 底层寄存器访问 ---------------- */

static esp_err_t reg_write(int dev, uint8_t reg, uint16_t val)
{
    if (dev < 0 || dev >= DEV_NUM || !s_dev[dev]) return ESP_ERR_INVALID_STATE;
    uint8_t b[3] = { reg, (uint8_t)(val >> 8), (uint8_t)(val & 0xFF) };
    return i2c_master_transmit(s_dev[dev], b, sizeof(b), I2C_TIMEOUT_MS);
}

static esp_err_t reg_read(int dev, uint8_t reg, uint16_t *out)
{
    if (dev < 0 || dev >= DEV_NUM || !s_dev[dev]) return ESP_ERR_INVALID_STATE;
    uint8_t b[2] = { 0 };
    esp_err_t err = i2c_master_transmit_receive(s_dev[dev], &reg, 1, b, 2,
                                                I2C_TIMEOUT_MS);
    if (err == ESP_OK) {
        *out = ((uint16_t)b[0] << 8) | b[1];
    }
    return err;
}

/**
 * @brief 逐个读回 0x01~0x06 六个 16 位寄存器
 *
 * raw[0..5] = CH1 shunt / CH1 bus / CH2 shunt / CH2 bus / CH3 shunt / CH3 bus
 * 注意：INA3221 **不会自动递增寄存器指针**；一次连续读 12 字节只会反复读
 * 同一个寄存器（总线电压因此全是 0）。必须每个寄存器单独写指针再读。
 * 低 3 位保留位恒 0，直接按 int16_t 整体解析即可，**不要右移 3 位**。
 */
static esp_err_t read_channels(int dev, int16_t raw[6])
{
    if (dev < 0 || dev >= DEV_NUM || !s_dev_ok[dev]) return ESP_ERR_INVALID_STATE;
    for (int i = 0; i < 6; i++) {
        uint16_t v = 0;
        esp_err_t err = reg_read(dev, (uint8_t)(REG_CH1_SHUNT + i), &v);
        if (err != ESP_OK) return err;
        raw[i] = (int16_t)v;
    }
    /* 实测本板两片 INA 的通道1和通道3在 PCB 上交叉：U23/U2 的
     * CH1 实际接的是端口3/6，CH3 实际接的是端口1/4。这里把每个
     * 器件的 CH1/CH3 的 shunt+bus 对调回逻辑端口顺序，CH2 不动。 */
    {
        int16_t t = raw[0]; raw[0] = raw[4]; raw[4] = t;
        t = raw[1]; raw[1] = raw[5]; raw[5] = t;
    }
    return ESP_OK;
}

/* 旧板只有物理端口1/界面 A4 的 IN+/IN- 反接，用 BSP_INA_PORT1_REVERSED
 * 保留历史补偿；界面 A3（ch3）在旧板和新网表下都是正向，绝不能再取反。
 * 取反后的 -0.0 会在 %+.2f 里显示成 "-0.00A"，顺带把零归一化。 */
static void monitor_fix_port_sign(int ch, ina3221_conv_t *v)
{
    if (BSP_INA_PORT1_REVERSED && ch == 0) {
        v->current_ma = -v->current_ma;
        v->power_mw = -v->power_mw;
    }
    if (v->current_ma > -0.005f && v->current_ma < 0.005f) v->current_ma = 0.0f;
    if (v->power_mw > -0.005f && v->power_mw < 0.005f) v->power_mw = 0.0f;
}

/* ---------------- 初始化 ---------------- */

#if MON_DO_ALERT
/* V1.7：CRITICAL / WARNING / PV / TC 四个 alert 脚都是 open-drain，
 * 本板全部未接 MCU，也不作为保护路径。
 * 端口保护只由 CH217A 自主完成；CH637X 的 PWREN1#/2# 组级直驱 EN#，
 * FLAG# 开漏线与到 OVCUR1#/2# 上报主机。
 * 这里使能 CEN/WEN 只是让比较器结果锁存到 0x0F 的 flag 位供软件轮询，
 * 不触发中断、不干扰其它 I2C 器件、更不会关断任何端口。
 * 注意 bsp_monitor_get_alert_flags() 读 0x0F 属于「读即清」。 */
static void config_alert_limits(int dev)
{
    uint16_t crit = ina3221_current_limit_raw(MON_CRITICAL_MA, MON_SHUNT_MOHM);
    uint16_t warn = ina3221_current_limit_raw(MON_WARNING_MA, MON_SHUNT_MOHM);
    for (int c = 0; c < CH_PER_DEV; c++) {
        reg_write(dev, s_crit_reg[c], crit);
        reg_write(dev, s_warn_reg[c], warn);
    }
    /* 只锁存到 0x0F，不触发中断；不写任何 EN#，不影响端口电源。 */
    reg_write(dev, REG_MASK_ENABLE, (uint16_t)(ME_CEN | ME_WEN));
    ESP_LOGI(TAG, "0x%02X 限幅 Critical %d mA(0x%04X) / Warning %d mA(0x%04X)",
             s_addr[dev], (int)MON_CRITICAL_MA, crit, (int)MON_WARNING_MA, warn);
}
#endif

#if MON_DO_ZERO_CAL
/* 单次读数电流绝对值超过该值即视为"带载"，不计入零点平均。 */
#define ZERO_CAL_IDLE_MAX_MA   50.0f

static esp_err_t monitor_nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    return err;
}

/** 上电只读取上一次由设置页按钮保存的零点，不再自动做空载校准。 */
static void zero_load_nvs(void)
{
    memset(s_zero, 0, sizeof(s_zero));
    if (monitor_nvs_init() != ESP_OK) {
        ESP_LOGW(TAG, "NVS 不可用，零点保持 0（未自动校准）");
        return;
    }
    nvs_handle_t h;
    if (nvs_open(MON_CAL_NS, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGI(TAG, "NVS 无零点记录，零点保持 0（不会自动校准）");
        return;
    }
    size_t len = sizeof(s_zero);
    esp_err_t err = nvs_get_blob(h, MON_CAL_KEY, s_zero, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(s_zero)) {
        memset(s_zero, 0, sizeof(s_zero));
        ESP_LOGW(TAG, "NVS 零点读取失败(%s, %u B)，零点保持 0", esp_err_to_name(err),
                 (unsigned)len);
        return;
    }
    ESP_LOGI(TAG, "NVS 零点已加载 %d %d %d / %d %d %d",
             (int)s_zero[0], (int)s_zero[1], (int)s_zero[2],
             (int)s_zero[3], (int)s_zero[4], (int)s_zero[5]);
}

static esp_err_t zero_save_nvs(const float zero[CH_TOTAL])
{
    esp_err_t err = monitor_nvs_init();
    if (err != ESP_OK) return err;
    nvs_handle_t h;
    err = nvs_open(MON_CAL_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, MON_CAL_KEY, zero, sizeof(float) * CH_TOTAL);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

/**
 * @brief 手动空载零点校准（设置 → 端口状态 → 电流校准）。
 *
 * 取 N 次 shunt raw 的算术平均；只要有一个通道没有采到<50mA的空载样本就
 * 整体失败，不覆盖已有 NVS / 内存零点。成功后写入 NVS 才更新 s_zero。
 */
esp_err_t bsp_monitor_zero_calibrate(void)
{
    if (!s_dev_ok[0] || !s_dev_ok[1]) return ESP_ERR_INVALID_STATE;
    float acc[CH_TOTAL] = { 0 };
    int   cnt[CH_TOTAL] = { 0 };

    vTaskDelay(pdMS_TO_TICKS(25));
    for (int s = 0; s < MON_ZERO_SAMPLES; s++) {
        for (int d = 0; d < DEV_NUM; d++) {
            if (!s_dev_ok[d]) continue;
            int16_t raw[6];
            if (read_channels(d, raw) != ESP_OK) continue;
            for (int c = 0; c < CH_PER_DEV; c++) {
                int idx = d * CH_PER_DEV + c;
                float ma = (float)raw[2 * c] * INA3221_SHUNT_UV_PER_LSB / MON_SHUNT_MOHM;
                if (ma > ZERO_CAL_IDLE_MAX_MA || ma < -ZERO_CAL_IDLE_MAX_MA) continue;
                acc[idx] += (float)raw[2 * c];
                cnt[idx]++;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }

    for (int i = 0; i < CH_TOTAL; i++) {
        if (cnt[i] == 0) {
            ESP_LOGW(TAG, "零点校准中止：通道%d仍有>50mA负载或读不到（有效样本 %d）",
                     i + 1, cnt[i]);
            return ESP_ERR_INVALID_STATE;
        }
    }

    float new_zero[CH_TOTAL];
    for (int i = 0; i < CH_TOTAL; i++) new_zero[i] = acc[i] / (float)cnt[i];
    esp_err_t err = zero_save_nvs(new_zero);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "零点写入 NVS 失败: %s", esp_err_to_name(err));
        return err;
    }
    memcpy(s_zero, new_zero, sizeof(s_zero));
    ESP_LOGI(TAG, "零点校准完成并保存 NVS(raw): %d %d %d / %d %d %d，样本 %d %d %d / %d %d %d",
             (int)s_zero[0], (int)s_zero[1], (int)s_zero[2],
             (int)s_zero[3], (int)s_zero[4], (int)s_zero[5],
             cnt[0], cnt[1], cnt[2], cnt[3], cnt[4], cnt[5]);
    return ESP_OK;
}
#endif

esp_err_t bsp_monitor_init(void)
{
    memset(s_zero, 0, sizeof(s_zero));
    memset(s_dev_ok, 0, sizeof(s_dev_ok));

    /* V1.7：I2C0 上只剩两片 INA3221（0x40 / 0x41），AW9523B 已删除。
     * V1.8（H-13 方案 B）：这条总线现在**还要挂触摸（0x3B）**，所以总线不再
     * 由本文件创建，改为向 bsp_i2c 取句柄；创建动作收敛到 bsp_board_init()。
     * 器件级失败仍不能提前 return：任何一片失败只标记 s_dev_ok=false，
     * 另一片和触摸照常工作。 */
    ESP_RETURN_ON_ERROR(bsp_i2c0_handle(&s_bus), TAG, "I2C0 未初始化");

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .scl_speed_hz = I2C_HZ,
    };

    int ok = 0;
    for (int d = 0; d < DEV_NUM; d++) {
        dev_cfg.device_address = s_addr[d];
        esp_err_t e = i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev[d]);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "0x%02X 添加设备失败: %s", s_addr[d], esp_err_to_name(e));
            continue;
        }

        /* 型号识别：MFG ID 必须是 TI。DIE ID 只做提示不作为准入条件，
         * 避免批次/文档差异把好板子判死；真焊错型号时读数会明显异常，
         * EVT 阶段用日志即可定位。 */
        uint16_t mfg = 0, die = 0;
        if (reg_read(d, REG_MFG_ID, &mfg) != ESP_OK ||
            reg_read(d, REG_DIE_ID, &die) != ESP_OK) {
            ESP_LOGW(TAG, "0x%02X 无应答（未焊或总线异常）", s_addr[d]);
            continue;
        }
        if (mfg != MFG_ID_TI) {
            ESP_LOGE(TAG, "0x%02X 厂商 ID 不符: 0x%04X（期望 0x%04X）",
                     s_addr[d], mfg, MFG_ID_TI);
            continue;
        }
        if (die != DIE_ID_INA3221) {
            ESP_LOGW(TAG, "0x%02X DIE ID 0x%04X 与 INA3221(0x%04X) 不符，仍继续",
                     s_addr[d], die, DIE_ID_INA3221);
        }

        if (reg_write(d, REG_CONFIG, MON_CONFIG_VAL) != ESP_OK) {
            ESP_LOGW(TAG, "0x%02X 写配置失败", s_addr[d]);
            continue;
        }
        /* 回读确认，防止写了没生效却一路「假装在线」 */
        uint16_t rb = 0;
        if (reg_read(d, REG_CONFIG, &rb) != ESP_OK || rb != MON_CONFIG_VAL) {
            ESP_LOGW(TAG, "0x%02X 配置回读 0x%04X != 0x%04X",
                     s_addr[d], rb, MON_CONFIG_VAL);
            continue;
        }

        s_dev_ok[d] = true;
        ok++;
        ESP_LOGI(TAG, "INA3221 @0x%02X 就绪  MFG 0x%04X / DIE 0x%04X / CFG 0x%04X",
                 s_addr[d], mfg, die, MON_CONFIG_VAL);

#if MON_DO_ALERT
        config_alert_limits(d);
#endif
    }

#if MON_DO_ZERO_CAL
    /* 只在设置页手动校准并保存 NVS；上电不再自动校准。 */
    zero_load_nvs();
#endif

    ESP_LOGI(TAG, "INA3221 就绪 %d/%d 片，%d 通道；分流 %.0f mΩ；零点使用 NVS，不自动校准",
             ok, DEV_NUM, ok * CH_PER_DEV, (double)MON_SHUNT_MOHM);
    return ok ? ESP_OK : ESP_FAIL;
}

esp_err_t bsp_monitor_get_bus(void **bus)
{
    if (!bus) return ESP_ERR_INVALID_ARG;
    return bsp_i2c0_handle((i2c_master_bus_handle_t *)bus);
}

bool bsp_monitor_dev_present(int dev)
{
    return (dev >= 0 && dev < DEV_NUM) ? s_dev_ok[dev] : false;
}

float bsp_monitor_zero_offset(int ch)
{
    return (ch >= 0 && ch < CH_TOTAL) ? s_zero[ch] : 0.0f;
}

/** 读 Mask/Enable(0x0F)。注意：读该寄存器本身会清除已锁存的告警 flag。 */
esp_err_t bsp_monitor_get_alert_flags(int dev, uint16_t *flags)
{
    if (!flags) return ESP_ERR_INVALID_ARG;
    if (dev < 0 || dev >= DEV_NUM || !s_dev_ok[dev]) return ESP_ERR_INVALID_STATE;
    return reg_read(dev, REG_MASK_ENABLE, flags);
}

/* ---------------- 采样 ---------------- */

/** 通道 → (片, 片内通道) */
static inline int ch_dev(int ch)   { return ch / CH_PER_DEV; }
static inline int ch_local(int ch) { return ch % CH_PER_DEV; }

esp_err_t bsp_monitor_read_raw(int ch, int16_t *shunt_raw, int16_t *bus_raw)
{
    if (ch < 0 || ch >= BSP_MON_CH_NUM) return ESP_ERR_INVALID_ARG;
    if (!shunt_raw || !bus_raw)         return ESP_ERR_INVALID_ARG;

    int16_t raw[6];
    ESP_RETURN_ON_ERROR(read_channels(ch_dev(ch), raw), TAG, "block read");
    int c = ch_local(ch);
    *shunt_raw = raw[2 * c];       /* 未扣零点，供校准/调试 */
    *bus_raw   = raw[2 * c + 1];
    return ESP_OK;
}

esp_err_t bsp_monitor_read_one(int ch, mon_sample_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    /* 失败时也必须清零：调用方常把 mon_sample_t 放栈上，只置 valid=false
     * 会把未初始化的 vbus/current/power 留给 UI 与累计电量。 */
    memset(out, 0, sizeof(*out));
    int16_t shunt = 0, bus = 0;
    esp_err_t err = bsp_monitor_read_raw(ch, &shunt, &bus);
    if (err != ESP_OK) {
        return err;
    }
    ina3221_conv_t v = ina3221_convert(shunt, bus, MON_SHUNT_MOHM, s_zero[ch]);
    monitor_fix_port_sign(ch, &v);
    out->vbus_mv    = v.vbus_mv;
    out->current_ma = v.current_ma;
    out->power_mw   = v.power_mw;
    out->valid      = true;
    return ESP_OK;
}

/**
 * @brief 读全部 6 通道：每片 1 次 block read，共 2 次 I2C 事务
 *
 * 不复用 bsp_monitor_read_one() 循环——那样会对同一片重复读 3 次，
 * 把「2 次事务」的优势丢掉。单片失效只影响它那 3 个通道，
 * 另一片继续出数，UI 用 valid=false 显示 `--` 而不是 0.00A。
 */
/* 单片刻度异常时重试并重写配置：I2C 偶发 NACK / 芯片状态异常时，
 * 之前会连续保持 valid=false，卡片就显示成“12M -- --”。 */
static esp_err_t monitor_read_dev_retry(int dev, int16_t raw[6])
{
    esp_err_t err = read_channels(dev, raw);
    if (err == ESP_OK) return ESP_OK;
    for (int attempt = 1; attempt <= 2; attempt++) {
        vTaskDelay(pdMS_TO_TICKS(2));
        err = read_channels(dev, raw);
        if (err == ESP_OK) {
            ESP_LOGW(TAG, "INA @0x%02X 读取失败后重试成功（第%d次）",
                     s_addr[dev], attempt);
            return ESP_OK;
        }
    }
    if (reg_write(dev, REG_CONFIG, MON_CONFIG_VAL) == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(20));
        err = read_channels(dev, raw);
        if (err == ESP_OK) {
            ESP_LOGW(TAG, "INA @0x%02X 重写配置后读取恢复", s_addr[dev]);
            return ESP_OK;
        }
    }
    ESP_LOGW(TAG, "INA @0x%02X 连续读取失败: %s", s_addr[dev], esp_err_to_name(err));
    return err;
}

esp_err_t bsp_monitor_read_all(mon_sample_t out[BSP_MON_CH_NUM])
{
    if (!out) return ESP_ERR_INVALID_ARG;
    /* 先把 6 个槽全部清零。bsp_board.c 的 m[] 是未初始化栈数组，且它会把整个
     * 数组 memcpy 进快照、并直接拿 current_ma 去累加电量；某片失效时若只写
     * valid=false，栈垃圾会变成「幽灵电流」。清零后失效通道至少是干净的 0。 */
    memset(out, 0, sizeof(mon_sample_t) * BSP_MON_CH_NUM);

    int good = 0;
    for (int d = 0; d < DEV_NUM; d++) {
        int16_t raw[6] = { 0 };
        esp_err_t err = monitor_read_dev_retry(d, raw);
        for (int c = 0; c < CH_PER_DEV; c++) {
            int ch = d * CH_PER_DEV + c;
            if (err != ESP_OK) {
                out[ch].valid = false;
                continue;
            }
            ina3221_conv_t v = ina3221_convert(raw[2 * c], raw[2 * c + 1],
                                               MON_SHUNT_MOHM, s_zero[ch]);
            monitor_fix_port_sign(ch, &v);
            out[ch].vbus_mv    = v.vbus_mv;
            out[ch].current_ma = v.current_ma;
            out[ch].power_mw   = v.power_mw;
            out[ch].valid      = true;
            good++;
        }
    }
    return good ? ESP_OK : ESP_FAIL;
}
