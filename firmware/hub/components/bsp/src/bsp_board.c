/**
 * @file bsp_board.c
 * @brief 初始化编排 + 采集任务（V1.7：只读观测架构）
 *
 * 设计原则：
 *   - 只有这里知道"先做什么后做什么"，各外设驱动互不依赖。
 *   - 采集任务按固定节拍跑，UI 只读 bsp_state_t 快照，绝不直接碰总线。
 *   - V1.7 起采集任务不再控制任何端口电源：没有 EN# 写入、没有断电、
 *     没有重试/锁定状态机。唯一的输出是只读的「疑似限流」提示位。
 */

#include "bsp_board.h"
#include "bsp_pins.h"
#include "bsp_mon_hist.h"
#include "bsp_demo_data.h"
#include "bsp_display.h"
#include "bsp_i2c.h"
#include "bsp_touch.h"
#include "current_anomaly.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "bsp";

/* ---- 采集节拍 ----
 * ACQ_BASE_MS 是基准节拍；三种数据各有自己的周期，避免"最慢的那个拖住所有人"：
 *   · 端口实时速率 0xEB..0xEE：默认 20Hz（一次扫描 104 字节 ≈ 11ms@100kHz，占 25% 总线）
 *   · 连接状态 0xE4..0xE8 + INA3221 电压电流：5Hz，够 UI 用
 * 速率周期可调（BSP_HUB_RATE_PERIOD_MS，20~500ms）。注意芯片内部刷新这些
 * 寄存器的周期手册没写，若实测发现 20Hz 与 10Hz 读数完全相同，说明瓶颈在芯片
 * 而不是总线，把周期调回 100ms 即可省一半总线。 */
#ifndef CONFIG_BSP_HUB_RATE_PERIOD_MS
#define CONFIG_BSP_HUB_RATE_PERIOD_MS 50
#endif

#define ACQ_BASE_MS    20                                   /* 50Hz 基准节拍 */
#define ACQ_RATE_TICKS (CONFIG_BSP_HUB_RATE_PERIOD_MS / ACQ_BASE_MS > 0 \
                        ? CONFIG_BSP_HUB_RATE_PERIOD_MS / ACQ_BASE_MS : 1)
#define ACQ_SLOW_TICKS 10                                   /* 200ms → 5Hz */

static bsp_state_t  s_state;
static uint8_t      s_vbus_low_cnt[BSP_MON_CH_NUM];
static bool         s_started;
static anomaly_ctx_t s_anom;

esp_err_t bsp_board_init(void)
{
    memset(&s_state, 0, sizeof(s_state));
    anomaly_reset(&s_anom);

    /* 0) I2C0 主总线：INA3221 ×2（0x40/0x41）+ 触摸（0x3B）。
     * H-13 方案 B 定案后这条总线有 3 个器件，创建收敛到 bsp_i2c，
     * 各驱动只取句柄——否则第二个 init 会撞 i2c_new_master_bus 的
     * "port 已占用"。总线建不起来时后面各器件 init 会各自返回
     * INVALID_STATE，只 WARN 不阻断启动。 */
    esp_err_t err = bsp_i2c0_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "I2C0 创建失败（0x%x），采样与触摸将不可用", err);
    }

    /* 1) 采样：INA3221 ×2（6 通道），挂在 I2C0 上。
     * 失败也不影响其它外设，只 WARN。 */
#if BSP_BOARD_HAS_SENSORS
    err = bsp_monitor_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "电流监测未就绪（0x%x），继续启动", err);
    }
#else
    /* demo 板上没有 INA3221。**必须跳过**而不是让它去探测：
     * 探测会逐个地址尝试并等超时，加起来能拖好几秒开机时间，
     * 而结果注定是全通道 invalid。直接跳过，UI 会显示 "--"，
     * 这比"开机黑屏几秒然后显示全零"要诚实得多。 */
    ESP_LOGW(TAG, "本板无 INA3221（demo 板）→ 改用演示数据（屏上会标「演示数据」）");

    /* 给累计电量一个合理初值：波形页一上电就有像样的数字，
     * 而不是从 0.00Ah 开始（那看着像功能坏了）。
     * 累计仍由 bsp_power_accumulate 负责，这里只播种。 */
    for (int i = 0; i < BSP_MON_CH_NUM; i++) {
        bsp_power_seed_charge(i, bsp_demo_data_charge_init(i));
    }
#endif

    /* 1b) 波形历史环形缓冲：与采样无关，纯内存结构，先建好再启动采集，
     * 否则 acq_task 第一次 push 会撞上空指针（push 里有判空，但会丢首帧）。 */
    bsp_hist_init();

    /* 2) 显示（可选，取决于 CONFIG_BSP_ENABLE_DISPLAY） */
    bsp_lcd_t lcd = { 0 };
    err = bsp_display_init(&lcd);
    if (err == ESP_OK) {
        /* **初始化阶段不要开背光。**
         * 上电花屏的直接原因：面板刚 init 完、GRAM 里还是随机内容，
         * 此时点亮背光就把那堆噪声显示出来了。
         * 正确顺序：全黑 → 等 UI 把第一帧完整写进 GRAM → 再开灯。
         * 开灯动作在 ui_core.c 的首帧刷新之后做。 */
        bsp_display_backlight(false);
    } else {
        ESP_LOGI(TAG, "显示未启用或初始化失败（0x%x）", err);
    }

    /* 3) 触摸（可选，取决于 CONFIG_BSP_ENABLE_TOUCH）。
     * 必须排在显示之后：触摸 RST 与屏同域，屏还没初始化完就放 RST
     * 容易让面板停在复位态。 */
    err = bsp_touch_init();
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "触摸未启用或初始化失败（0x%x）", err);
    }

    /* 3) CH637 SMBus（硬件 I2C1） */
#if BSP_BOARD_HAS_HUB_IC
    /* CH637 的供电轨/内部 POR 比 ESP32 慢，刚上电时立即发起 SMBus 事务容易
     * 撞上芯片尚未稳定或上电初始化，造成 SDA 被锁死。先让电源稳定 2 秒，
     * 期间完全不动 GPIO38/39；之后再创建 I2C1 并发起首次块读。 */
    ESP_LOGI(TAG, "等待 CH637 供电稳定（2 秒）后再开始 SMBus 通信");
    vTaskDelay(pdMS_TO_TICKS(2000));
    err = bsp_hub_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CH637 通信初始化异常");
    }
    bsp_hub_enable_speed_monitor(true);
#else
    /* demo 板上没有 CH637。同样跳过探测：它走 I2C1 且引脚是 -1，
     * 建总线就会失败并刷一串错误日志，对接下来的 GUI 验证毫无帮助。 */
    ESP_LOGW(TAG, "本板无 CH637（demo 板），端口状态与速率跳过");
#endif

    /* V1.7：不再有 bsp_power_init()，也不再逐口上电。
     * 6 路 CH217A 的 EN# 由 CH637X PWREN1#/2# 组级直驱，
     * 上电时序与主机离线行为完全由 CH637X 决定。 */
    ESP_LOGI(TAG, "板级初始化完成（只读观测模式，端口电源由 CH637X 管理）");
    return ESP_OK;
}

esp_err_t bsp_board_reset_charge(void)
{
    bsp_power_reset_charge(-1);
    return ESP_OK;
}

void bsp_board_reset_ovc(void)
{
    /* 重新检测必须依据当前真实 VBUS：如果过流条件仍在（VBUS 仍 <1.5V），
     * 不能因为按下按钮就把提示清掉。只有电压已恢复的端口才真正清提示。 */
    memset(s_vbus_low_cnt, 0, sizeof(s_vbus_low_cnt));
    uint8_t still = 0;
    for (int i = 0; i < BSP_MON_CH_NUM; i++) {
        if (s_state.mon[i].valid && s_state.mon[i].vbus_mv < 1500) {
            s_vbus_low_cnt[i] = 3;
            still |= (1u << i);
        }
    }
    if (still == 0x3F) still = 0;
    s_state.ovc_mask = still;
}

/**
 * 只读异常推断：把 6 路 INA3221 采样喂给纯函数层，得到「疑似限流」位。
 * 不做任何断电、重试、锁定动作——CH217A 会自己恒流限流并自恢复。
 */
static void update_anomaly(const mon_sample_t m[BSP_MON_CH_NUM])
{
    anomaly_sample_t s[ANOMALY_PORT_NUM];
    for (int i = 0; i < ANOMALY_PORT_NUM; i++) {
        s[i].current_ma = m[i].current_ma;
        s[i].vbus_mv    = m[i].vbus_mv;
        /* 失联片对应 3 个通道 valid=false，必须不参与基准也不报警 */
        s[i].valid      = m[i].valid;
    }

    uint8_t mask = anomaly_eval(&s_anom, s);
    s_state.anomaly_mask = mask;
    s_state.anomaly_vbus_ref_mv = s_anom.vbus_ref_mv;
    for (int i = 0; i < BSP_MON_CH_NUM; i++) {
        s_state.anomaly_peak_ma[i] = s_anom.peak_ma[i];
    }

    /* 只在**状态变化**时打日志，不要每帧刷。
     *
     * 为什么必须这样：这个函数跑在 5Hz 的采集循环里。若 mask 非零就打印，
     * 只要有任意一个口处于限流态，就会每 200ms 刷一条 W 级日志 ——
     * 上板实测一天刷 40 万行，把真正有价值的日志全冲走，
     * 而且 LOGW 走 UART 是会阻塞的，白白吃 CPU。
     *
     * 打印时机：
     *   · 出现新的限流口（mask 变大 / 从 0 变非 0）
     *   · 全部恢复（mask 归 0）
     * 中间持续态静默，UI 上的琥珀色标识足以表达"正在限流"。 */
    static uint8_t last_mask;
    if (mask != last_mask) {
        if (mask) {
            ESP_LOGW(TAG, "疑似限流 0x%02X（新增/变化，基准 %umV；端口电源未改动）",
                     (unsigned)mask, (unsigned)s_anom.vbus_ref_mv);
        } else {
            ESP_LOGI(TAG, "限流提示已恢复（全部端口正常）");
        }
        last_mask = mask;
    }
}

/* 慢通道（5Hz）：连接状态 + 电压电流 + 疑似限流推断。
 * 抽成函数是为了让 acq_task 只剩节拍控制，不必为嵌套再加缩进。 */
static int64_t s_last_mon_us;
static int s_hub_fail_cnt;          /* CH637 连续轮询失败次数 */
static int64_t s_last_hub_recover_us;

/* 端口显示顺序映射（显示口 → 物理口索引）：
 * 当前显示 1..6 = 物理 6,5,4,1,2,3。
 * 这是上一版 1↔4/2↔5/3↔6 后再交换当前显示 1# 与 3# 的结果。
 * hub 的 speed/connected/rx/tx 与 monitor 的 vbus/current/power 必须用
 * 同一张映射表；否则端口号换了、数据没换，会串口串量。 */
static const uint8_t s_display_phys[BSP_MON_CH_NUM] = { 5, 4, 3, 0, 1, 2 };

static void hub_remap_ports(hub_status_t *h)
{
    hub_port_t t[BSP_MON_CH_NUM];
    for (int i = 0; i < BSP_MON_CH_NUM; i++) t[i] = h->port[s_display_phys[i]];
    for (int i = 0; i < BSP_MON_CH_NUM; i++) h->port[i] = t[i];
}

static void mon_remap_ports(mon_sample_t m[BSP_MON_CH_NUM])
{
    mon_sample_t t[BSP_MON_CH_NUM];
    for (int i = 0; i < BSP_MON_CH_NUM; i++) t[i] = m[s_display_phys[i]];
    for (int i = 0; i < BSP_MON_CH_NUM; i++) m[i] = t[i];
}

static void acq_slow(void)
{
    /* 连接状态与速率分开读：速率要快（20Hz），状态 5Hz 就够。
     * demo 板没有 CH637，这里必须**跳过轮询**：
     * 否则 bsp_hub_poll 会失败并把刚设好的演示 hub 状态清掉
     * （表现是端口页速率全变空、状态栏速率消失）。 */
#if BSP_BOARD_HAS_HUB_IC
    {
        static bool s_up_was_connected;
        hub_status_t h;
        if (bsp_hub_poll(&h) == ESP_OK) {
            bool up_now = h.upstream_u2 || h.upstream_u3;
            if (!up_now) {
                /* 0xE4 可读但上行位全空：可能是 CH637 SMBus 事务错位后的假全零。
                 * 强制清总线并重初始化，最多 10 秒一次；真未接主机时也等价于轮询。 */
                static int64_t s_last_up_rst_us;
                int64_t now_us = esp_timer_get_time();
                if (now_us - s_last_up_rst_us > 10000000) {
                    s_last_up_rst_us = now_us;
                    ESP_LOGW(TAG, "CH637 上行状态全空，强制重建 SMBus 后重读");
                    if (bsp_hub_hard_recover() == ESP_OK && bsp_hub_poll(&h) == ESP_OK)
                        up_now = h.upstream_u2 || h.upstream_u3;
                }
            }
            if (up_now && !s_up_was_connected) {
                ESP_LOGI(TAG, "检测到 USB 上行接入，重新启用 CH637 状态/速率监控");
                if (bsp_hub_recover() == ESP_OK && bsp_hub_poll(&h) == ESP_OK) {
                    ESP_LOGI(TAG, "CH637 上行接入恢复完成");
                }
            }
            s_up_was_connected = up_now;
            s_hub_fail_cnt = 0;
            hub_remap_ports(&h);
            s_state.hub = h;
        } else {
            /* CH637 读不到时不要继续展示最后一次的成功快照：
             * 否则电脑关机后状态栏仍显示 USB 5G，重新开机后又因连接位
             * 残留 true 不再触发恢复，端口看起来一直空闲。
             * 连续 3 次（约 600ms）失败后清空上行/端口状态；随后由下方
             * 恢复逻辑每 5 秒重试总线并重新读取。 */
            if (s_hub_fail_cnt < 1000) s_hub_fail_cnt++;
            if (s_hub_fail_cnt >= 3) {
                s_state.hub.upstream_u2 = false;
                s_state.hub.upstream_u3 = false;
                s_state.hub.upstream_speed = HUB_SPD_NONE;
                s_state.hub.rates_ok = false;
                for (int i = 0; i < HUB_PORT_NUM; i++) {
                    s_state.hub.port[i].connected = false;
                    s_state.hub.port[i].speed = HUB_SPD_NONE;
                    s_state.hub.port[i].rx_bps = 0;
                    s_state.hub.port[i].tx_bps = 0;
                }
            }
        }
    }
#endif

    mon_sample_t m[BSP_MON_CH_NUM];
    bool got = false;

#if BSP_BOARD_HAS_SENSORS
    got = (bsp_monitor_read_all(m) == ESP_OK);
#else
    /* demo 板没有 INA3221：用演示数据填满同样的一帧。
     *
     * 关键设计：**走的是同一条下游流程**。填完 m[] 之后，历史缓冲、
     * 电量累计、功率汇总、异常推断全部照常执行 ——
     * 这样波形页的曲线、端口页的数字、状态栏的功率都是"真的流过管道的值"，
     * 而不是 UI 层另外糊一套假数据。UI 代码一行都不用改。 */
    {
        uint32_t rx[BSP_MON_CH_NUM], tx[BSP_MON_CH_NUM];
        uint8_t  mask = 0;
        uint16_t peak[BSP_MON_CH_NUM];
        bsp_demo_data_frame(m, rx, tx, &mask, peak);

        /* 把这帧的速率直接写进 hub 状态（真实板上是 bsp_hub_poll_rates 干的事） */
        for (int i = 0; i < BSP_MON_CH_NUM; i++) {
            s_state.hub.port[i].connected = (m[i].current_ma > 50.0f) ||
                                            (rx[i] > 0);
            s_state.hub.port[i].speed     = (hub_speed_t)bsp_demo_data_port_speed(i);
            s_state.hub.port[i].rx_bps    = rx[i];
            s_state.hub.port[i].tx_bps    = tx[i];
        }
        s_state.hub.upstream_u3 = true;
        s_state.hub.upstream_u2 = true;
        s_state.hub.upstream_speed = (hub_speed_t)bsp_demo_data_upstream_speed();
        s_state.hub.rates_ok = true;
        hub_remap_ports(&s_state.hub);

        /* 异常位**不手工设**：acq_slow 末尾的 update_anomaly() 会用同一套
         * 真实阈值去推算。让它算比我手工给一个 mask 更可信 ——
         * 演示数据里 5# 口会真的冲到 1.52A，评估器自然会判出来。 */
        (void)mask; (void)peak;

        got = true;
    }
#endif

    if (got) {
        /* 电压/电流/功率与 hub 使用同样的 1↔4、2↔5、3↔6 显示顺序；
         * 后面的历史、电量累计、异常推断都基于这张映射后的 m[]。 */
        mon_remap_ports(m);
        memcpy(s_state.mon, m, sizeof(m));

        /* 过流提示只反映当前 VBUS，绝不锁存：主机 USB 重插时 VBUS 会暂时
         * 掉零，若锁存，重新接上后就一直误报。电压恢复后提示必须立即消失。
         * 六个口同时掉零通常是主机/供电断开而非单口过流，也全部不报。 */
        {
            uint8_t low_mask = 0;
            for (int i = 0; i < BSP_MON_CH_NUM; i++) {
                if (m[i].valid && m[i].vbus_mv < 1500) {
                    if (s_vbus_low_cnt[i] < 10) s_vbus_low_cnt[i]++;
                    if (s_vbus_low_cnt[i] >= 3) low_mask |= (1u << i);
                } else if (m[i].valid && m[i].vbus_mv > 1500) {
                    s_vbus_low_cnt[i] = 0;
                }
            }
            if (low_mask == 0x3F) low_mask = 0;
            s_state.ovc_mask = low_mask;
        }

#if BSP_BOARD_HAS_HUB_IC
        /* 辅助供电先上电、USB host 后接入时，CH637 的开机初始化可能早于
         * CH637 就绪，导致 0xE4 状态一直全空但 INA 明明有设备电流。检测到
         * “有负载 + 0 个端口已连接”就重试 CH637 初始化/速率监控使能，最多 5 秒一次。 */
        bool mon_loaded = false, hub_seen = false;
        for (int i = 0; i < BSP_MON_CH_NUM; i++) {
            if (m[i].valid && m[i].current_ma > 5.0f) mon_loaded = true;
            if (s_state.hub.port[i].connected) hub_seen = true;
        }
        if ((mon_loaded && !hub_seen) || s_hub_fail_cnt >= 3) {
            int64_t now_us = esp_timer_get_time();
            if (now_us - s_last_hub_recover_us > 5000000) {
                s_last_hub_recover_us = now_us;
                ESP_LOGW(TAG, "CH637 状态全空/轮询失败（%d 次），尝试清总线并重新初始化 HUB",
                         s_hub_fail_cnt);
                if (bsp_hub_recover() == ESP_OK) {
                    hub_status_t hr;
                    if (bsp_hub_poll(&hr) == ESP_OK) {
                        hub_remap_ports(&hr);
                        s_state.hub = hr;
                        s_hub_fail_cnt = 0;
                        ESP_LOGI(TAG, "CH637 恢复后首轮轮询完成");
                    }
                }
            }
        }
#endif

        /* 推一帧进波形历史（5Hz）。
         * 只推用户口（BSP_MON_PORT_CH = 6），波形页只画这 6 路。 */
        {
            float a[BSP_MON_CH_NUM], v[BSP_MON_CH_NUM];
            bool  ok[BSP_MON_CH_NUM];
            for (int i = 0; i < BSP_MON_CH_NUM; i++) {
                a[i]  = m[i].current_ma;
                v[i]  = m[i].vbus_mv;
                ok[i] = m[i].valid;
            }
            bsp_hist_push(a, v, BSP_MON_CH_NUM, ok);

            /* 速率历史：紧跟在电数据之后推，回填到同一格（见 bsp_hist_push_rates）。
             * 速率是 20Hz 刷新，但这里按 5Hz 采样 —— 波形页画不出更密的点，
             * 而 20Hz 存 120 点只有 6 秒，看不出趋势。 */
            uint32_t rx[BSP_MON_CH_NUM], tx[BSP_MON_CH_NUM];
            for (int i = 0; i < BSP_MON_CH_NUM; i++) {
                rx[i] = s_state.hub.port[i].rx_bps;
                tx[i] = s_state.hub.port[i].tx_bps;
            }
            bsp_hist_push_rates(rx, tx, BSP_MON_CH_NUM);
        }

        float port_w = 0, port_a = 0;
        float cur[BSP_PWR_PORT_ALL] = { 0 };
        for (int i = 0; i < BSP_MON_PORT_CH; i++) {
            port_w += m[i].power_mw / 1000.0f;
            port_a += m[i].current_ma / 1000.0f;
            cur[i]  = m[i].current_ma;
        }
        s_state.port_w  = port_w;
        s_state.total_w = port_w;   /* V1.6：6 口设备合计，不含系统自耗估算 */

        int64_t now = esp_timer_get_time();
        uint32_t dt_ms = (uint32_t)((now - s_last_mon_us) / 1000);
        s_last_mon_us = now;
        bsp_power_accumulate(cur, dt_ms);

        /* 只读估算告警：6 口求和 + 系统自耗估算 > 5.5A。
         * V1.7 起纯展示，不再触发延迟上电/降额。 */
        float sys_a = BSP_SYS_BASE_W / 5.0f;
        s_state.budget_alarm = (port_a + sys_a) > BSP_INPUT_BUDGET_A;

        /* 只读「疑似限流」推断，取代旧的 over_current_policy() */
        update_anomaly(m);
    }
}

static void acq_task(void *arg)
{
    (void)arg;
    uint32_t tick = 0;
    s_last_mon_us = esp_timer_get_time();

    while (1) {
#if BSP_BOARD_HAS_HUB_IC
        /* 实时速率（0xEB..0xEE 四个块读，共 104 字节）：默认 20Hz。
         * 100kHz 下一次扫描约 11ms，20Hz 约占 25% 总线；周期见
         * BSP_HUB_RATE_PERIOD_MS。芯片内部刷新率手册未给，EVT 需实测。 */
        if ((tick % ACQ_RATE_TICKS) == 0) {
            bsp_hub_poll_rates();
        }
#endif

        /* 5Hz：连接状态 + 电压电流。
         * demo 板也走这里 —— 函数内部会改用演示数据填帧（见 acq_slow）。
         * 不要在外部按板型跳过，否则演示数据根本不会被生成。 */
        if ((tick % ACQ_SLOW_TICKS) == 0) {
            acq_slow();
        }

        /* uptime 两板都要维护（状态栏/关于页要用） */
        s_state.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
        tick++;
        vTaskDelay(pdMS_TO_TICKS(ACQ_BASE_MS));
    }
}

esp_err_t bsp_board_start(void)
{
    if (s_started) return ESP_OK;
    if (xTaskCreatePinnedToCore(acq_task, "bsp_acq", 4096, NULL, 6, NULL, 1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_started = true;
    return ESP_OK;
}

const bsp_state_t *bsp_board_state(void)
{
    return &s_state;
}
