/**
 * @file bsp_demo_data.c
 * @brief 演示数据生成（只在 demo 板上编译）
 *
 * 设计要点：
 *   ① 用**固定种子的线性同余**而不是 rand()：同一个上电序列每次相同，
 *      截图对比和问题复现才有意义。真随机会让"我上次看到的现象"无法重现。
 *   ② 数据形态分两层：**缓慢起伏**（正弦，周期十几秒，让波形页看得出
 *      趋势）+ **小幅抖动**（让曲线有毛刺，不至于像一条直线）。
 *   ③ 每个口的基础值不同，模拟"不同设备的功耗档"：SSD 硬盘盒 1.2A、
 *      手机 1.4A、声卡 0.15A、空闲口 0、键鼠 0.05A。这样端口页一眼能
 *      看出差别，版式验证才有意义。
 *   ④ 5# 口故意做成"接近限流"状态（1.48A 贴 1.5A 硬件限流点），
 *      让异常提示页 / 琥珀色状态有内容可看。
 */

#include "bsp_demo_data.h"
#include "bsp_monitor.h"
#include "bsp_hub.h"
#include "bsp_pins.h"

#include "esp_timer.h"
#include "esp_log.h"
#include <string.h>
#include <math.h>

static const char *TAG = "demo";

/* 只为 demo 板编译。真实板上这个文件整套都是空实现，
 * 保证不会有人误把演示数据带进量产固件。 */
#if BSP_BOARD == BSP_BOARD_OSPTEK

/* 每个口的基础电流（mA）与基础电压（mV）。
 * 按"常见设备"配的，不是随便填的数：
 *   1# SSD 硬盘盒（5G 传输中）  1.20A / 5.02V
 *   2# 手机（充电 + 480M 数据） 1.38A / 4.98V
 *   3# USB 声卡（12M）          0.15A / 5.01V
 *   4# 空闲（没插设备）         0.00A / 5.01V
 *   5# 大功率设备（接近限流）   1.48A / 4.62V  ← 电压跌落，符合大电流负载
 *   6# 键鼠（1.5M）             0.05A / 4.99V */
static const float BASE_MA[BSP_MON_CH_NUM]  = { 1200, 1380, 150, 0,   1480, 50   };
static const float BASE_MV[BSP_MON_CH_NUM]  = { 5020, 4980, 5010, 5010, 4620, 4990 };
/* 起伏幅度（基础值的比例） */
static const float AMP_RATIO[BSP_MON_CH_NUM] = { 0.12f, 0.10f, 0.20f, 0.0f, 0.02f, 0.25f };

/* 每个口的握手速率（用于状态栏/波形页「链路」一栏） */
static const hub_speed_t SPEED[BSP_MON_CH_NUM] = {
    HUB_SPD_SS, HUB_SPD_HS, HUB_SPD_FS, HUB_SPD_NONE, HUB_SPD_FS, HUB_SPD_LS
};

/* 每个口的基础下载/上传速率（B/s）。空闲口全 0。 */
static const uint32_t BASE_RX[BSP_MON_CH_NUM] = {
    383u * 1024u,   /* 1# SSD：约 383 KB/s 持续读 */
    36u  * 1024u,   /* 2# 手机：36 KB/s */
    24u  * 1024u,   /* 3# 声卡：24 KB/s（音频流本就很低） */
    0,
    0,              /* 5# 接近限流，数据传输已基本停 */
    1u   * 1024u,   /* 6# 键鼠：1 KB/s */
};
static const uint32_t BASE_TX[BSP_MON_CH_NUM] = {
    41u * 1024u, 6u * 1024u / 10, 900u, 0, 0, 200u,
};

/* 固定种子线性同余。用它而不是 rand() 的理由见文件头 ① */
static uint32_t s_seed = 20261201u;

static float frand(void)                    /* [0,1) */
{
    s_seed = s_seed * 1103515245u + 12345u;
    return (float)((s_seed >> 16) & 0x7FFF) / 32768.0f;
}

static float fsym(void)                     /* [-1,+1) */
{
    return frand() * 2.0f - 1.0f;
}

/* 模拟电量（mAh）：按各口电流从开机起累计，但用固定初值让屏上有差异 */
static uint32_t s_charge_mah[BSP_MON_CH_NUM] = { 2840, 1920, 410, 0, 3270, 1330 };
static int64_t  s_t0_us;

bool bsp_demo_data_active(void) { return true; }

void bsp_demo_data_frame(void *mon_out, uint32_t *rx_bps, uint32_t *tx_bps,
                         uint8_t *anomaly_mask, uint16_t *peak_ma)
{
    mon_sample_t *mon = (mon_sample_t *)mon_out;
    if (!mon) return;

    if (s_t0_us == 0) s_t0_us = esp_timer_get_time();

    /* 全局时间相位：让所有口的起伏不完全同步，看起来更自然 */
    float t = (float)(esp_timer_get_time() - s_t0_us) / 1000000.0f;

    for (int i = 0; i < BSP_MON_CH_NUM; i++) {
        if (BASE_MA[i] == 0.0f) {
            /* 空闲口：电压正常、电流为 0，valid 仍为 true（口是好的，只是没设备）。
             * 注意这与"读不到传感器"（valid=false）不同 —— 这里确实测到了 0。 */
            mon[i].vbus_mv    = BASE_MV[i] + fsym() * 3.0f;
            mon[i].current_ma = fabsf(fsym()) * 8.0f;     /* 0~8mA 的底噪，像真实空口 */
            mon[i].valid      = true;
        } else {
            /* 缓慢起伏：每个口给不同的相位偏移与周期，避免曲线整齐划一 */
            float phase = (float)i * 1.3f;
            float per   = 14.0f + (float)i * 1.7f;        /* 周期 14~22 秒 */
            float wave  = sinf(t * 2.0f * (float)M_PI / per + phase);

            float amp = BASE_MA[i] * (1.0f + AMP_RATIO[i] * wave + 0.03f * fsym());

            /* 5# 口偶尔冲到限流点。
             *
             * 尖峰必须**短促且稀疏**，否则「疑似限流」会常亮 ——
             * 那既不符合"偶发"的语义，也让看屏的人以为 5# 口一直有问题。
             * sin 阈值取 0.985 时，23 秒周期里只有约 1.7 秒处于尖峰
             * （每 23 秒闪一次），琥珀色是一闪而过的提示。
             *
             * （最初取 0.93 导致约 4.6 秒都在尖峰，加上采集是 5Hz，
             *   日志和 UI 看起来都像"常亮"，实测才发现。） */
            if (i == 4) {
                float spike = sinf(t * 2.0f * (float)M_PI / 23.0f);
                if (spike > 0.985f) amp = 1520.0f + fsym() * 15.0f;
            }

            mon[i].current_ma = amp;
            /* 大电流时电压会掉：用电流对基础电压做比例补偿，
             * 这样波形页能看出"电流上去、电压下来"的真实关系 */
            mon[i].vbus_mv = BASE_MV[i] - (amp - BASE_MA[i]) * 0.35f + fsym() * 4.0f;
            mon[i].valid   = true;
        }

        mon[i].power_mw = mon[i].vbus_mv * mon[i].current_ma / 1000.0f;

        /* 速率：基础值上下浮动 ±30%，空闲口保持 0 */
        if (BASE_RX[i]) {
            float k = 1.0f + 0.30f * sinf(t * 2.0f * (float)M_PI / 9.0f + (float)i);
            rx_bps[i] = (uint32_t)(BASE_RX[i] * k);
            tx_bps[i] = (uint32_t)(BASE_TX[i] * (1.0f + 0.2f * fsym()));
        } else {
            rx_bps[i] = 0;
            tx_bps[i] = 0;
        }
    }

    /* 疑似限流：5# 口电流过 1.5A 时置位，其余口永远不置。
     * 只置这一位是有意的 —— 异常页只有一条内容时版式最好验证。 */
    uint8_t mask = 0;
    uint16_t peak[BSP_MON_CH_NUM] = { 0 };
    for (int i = 0; i < BSP_MON_CH_NUM; i++) {
        peak[i] = (uint16_t)mon[i].current_ma;
        if (i == 4 && mon[i].current_ma >= 1500.0f) mask |= (1u << i);
    }

    if (anomaly_mask) *anomaly_mask = mask;
    if (peak_ma)      memcpy(peak_ma, peak, sizeof(peak));

    /* 电量**不在这里累计**：bsp_power_accumulate() 已经在做，
     * 两边都加会重复计算（数值翻倍且看不出来）。这里只负责给初值。 */
}

/* 初始电量（mAh）：让波形页一上电就有像样的数字，
 * 而不是从 0.00 开始累计（那看起来像功能坏了）。
 * 这些值对应"设备已经插了一段时间"的合理状态。 */
const uint32_t DEMO_CHARGE_INIT[BSP_MON_CH_NUM] = { 2840, 1920, 410, 0, 2690, 1330 };

uint32_t bsp_demo_data_charge_init(int port)
{
    if (port < 0 || port >= BSP_MON_CH_NUM) return 0;
    return DEMO_CHARGE_INIT[port];
}

int bsp_demo_data_upstream_speed(void)
{
    /* 上行按 5G 报（demo 板其实没接 CH637，但状态栏要显示一个合理值） */
    return (int)HUB_SPD_SS;
}

int bsp_demo_data_port_speed(int port)
{
    if (port < 0 || port >= BSP_MON_CH_NUM) return (int)HUB_SPD_NONE;
    return (int)SPEED[port];
}

#else  /* ============ 真实板：全套空实现 ============ */

bool bsp_demo_data_active(void) { return false; }

void bsp_demo_data_frame(void *mon_out, uint32_t *rx_bps, uint32_t *tx_bps,
                         uint8_t *anomaly_mask, uint16_t *peak_ma)
{
    (void)mon_out; (void)rx_bps; (void)tx_bps;
    (void)anomaly_mask; (void)peak_ma;
}

uint32_t bsp_demo_data_charge_init(int port) { (void)port; return 0; }
int bsp_demo_data_upstream_speed(void) { return 0; }
int bsp_demo_data_port_speed(int port) { (void)port; return 0; }

#endif
