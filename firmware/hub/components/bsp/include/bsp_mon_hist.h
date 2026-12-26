#pragma once
/**
 * @file bsp_mon_hist.h
 * @brief 采样历史环形缓冲（波形页的数据源）
 *
 * 为什么单独一个文件而不是塞进 bsp_board.c：
 *   环形缓冲是**纯数据结构 + 一把锁**，与 INA3221 采集逻辑无关。
 *   独立成文件后，它可以在 host 端单测（不依赖 I2C），
 *   也避免了 bsp_board.c 继续膨胀。
 *
 * 容量取舍：120 点 × 5Hz = 24 秒历史。
 *   **速率也用 5Hz 存**（虽然 CH637 的 bps 是 20Hz 刷新）：
 *     · 20Hz 存 120 点只有 6 秒，看不出趋势
 *     · 5Hz 与电流曲线共用同一时间轴，两条曲线可以叠在一起对比
 *     · 波形页宽 356px，120 点每点 3px，再密也画不出来
 *   波形页宽 300px 左右，120 点已经足够密的曲线（每点 2.5px）；
 *   内存 6 通道 × 120 × 8 字节（电流 float + 电压 float）= 5.76 KB，
 *   放 PSRAM 无压力。
 */

#include <stdbool.h>
#include <stdint.h>

/** 每通道保留的点数（5Hz 采样 → 24 秒） */
#define BSP_HIST_POINTS   120

/**
 * @brief 环形缓冲的**纯逻辑**：把「写入头 + 点数」映射成时间顺序的读取下标。
 *
 * 抽出来单独可测的原因：环形展开是这类代码唯一容易写错的地方，
 * 而且错了的表现是"曲线错位/断裂"，很难靠肉眼在一屏 120 点里看出来。
 * 这个函数不含 FreeRTOS、不含内存分配，可以在 host 端直接单测
 * （见 host/test_hist_ring.c）。
 *
 * @param head   下一次写入的下标
 * @param count  已填充点数（<= points）
 * @param points 容量
 * @param i      第几个（0 = 最老）
 * @return 对应的物理下标
 */
static inline uint16_t bsp_hist_phys(uint16_t head, uint16_t count,
                                     uint16_t points, uint16_t i)
{
    uint16_t start = (uint16_t)((head + points - count) % points);
    return (uint16_t)((start + i) % points);
}

/** 历史缓冲的一路快照 */
typedef struct {
    const float *amp;      /* 电流 mA，长度 BSP_HIST_POINTS */
    const float *volt;     /* 电压 mV，长度 BSP_HIST_POINTS */
    uint16_t     count;    /* 已填充点数，<= BSP_HIST_POINTS */
    uint16_t     head;     /* 下一个写入位置；读取时按环形顺序展开 */
    bool         valid;    /* 该通道是否至少有一帧有效数据 */
} bsp_hist_ch_t;

/** 初始化（申请 PSRAM）。重复调用安全。 */
void bsp_hist_init(void);

/** 采集任务每采到一帧调用一次（6 通道一起写）。 */
void bsp_hist_push(const float *amp_ma, const float *volt_mv, int n, bool *valid);

/**
 * @brief 推一帧速率历史（与 bsp_hist_push 同一时间轴）。
 *
 * 为什么单独一个函数而不是塞进 push：
 *   两者采样节拍不同来源（电压电流来自 INA3221，速率来自 CH637 SMBus），
 *   但它们**都挂在 5Hz 慢通道上**，所以最终写入次数一致、时间轴天然对齐。
 *   分开调用更清楚，也允许将来只更新其中一路。
 *
 * 未连接的口传 0（不是 NAN）：速率 0 是真实的"没有数据流"，
 * 与"读不到传感器"（NAN）语义不同 —— 端口插着但闲着，速率就是 0。
 */
void bsp_hist_push_rates(const uint32_t *rx_bps, const uint32_t *tx_bps, int n);

/**
 * @brief 按**时间顺序**（最老 → 最新）拷贝一路历史到调用方缓冲。
 *
 * 为什么不直接返回内部指针：
 *   内部是环形数组，读取端需要处理"跨过回绕点"的拼接。
 *   让读取端自己拼接容易出错（第一次写这个的人几乎都会漏掉 count<POINTS 的情况），
 *   所以这里统一做展开，返回实际拷贝的点数。
 *
 * @param ch       通道号 0..BSP_MON_CH_NUM-1
 * @param amp_out  电流输出缓冲（mA），容量 >= BSP_HIST_POINTS
 * @param volt_out 电压输出缓冲（mV），容量 >= BSP_HIST_POINTS
 * @return 实际点数（0 表示该通道还没有数据）
 */
uint16_t bsp_hist_copy(int ch, float *amp_out, float *volt_out);

/**
 * @brief 拷贝一路速率历史（单位 KB/s，float）。
 *
 * 存 KB/s 而不是 B/s：波形页 Y 轴要按 100/500/30720/102400 这些档位标刻度，
 * 用 KB/s 量级（0.1~500000）比 B/s（100~5 亿）更适合 int 计算与刻度格式化。
 *
 * 未连接的端口其历史全是 0（不是 NAN），见 bsp_hist_push_rates 的说明。
 *
 * @return 实际点数（0 表示还没有数据）
 */
uint16_t bsp_hist_copy_rates(int ch, float *rx_kbs_out, float *tx_kbs_out);

/** 该通道已有多少点（不拷贝，仅查询，供 UI 判断是否有曲线可画） */
uint16_t bsp_hist_count(int ch);

/** 历史写入代数：每推入一帧电数据 +1。UI 用来判断"这一拍真的有新点"。 */
uint32_t bsp_hist_generation(void);

/** 该通道最大值（用于波形页 Y 轴自适应；无数据时返回 0） */
float bsp_hist_max_amp(int ch);
