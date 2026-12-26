/**
 * @file ui_page_perf.c
 * @brief 主机性能页（P3）：4 个指标卡
 *
 * 版式照搬 sim/main.c 的 build_perf() / metric()：
 *   x = 12 / 148 / 284 / 420，y0 = 59（内容区 30–160 居中）
 *   组高 72：标签 12 + 数值 24 + 进度条 5 + 副标题 12
 *
 * 数据来源：hostlink_state()（上位机经 USB CDC 上报的真实 metrics）。
 *
 * 硬规则：**上位机没上报时不能画 0%**，要明确写「无数据」。
 * 0% 会被理解成"电脑很闲"，而实际是"没收到数据"，这两种情况完全不同。
 */

#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"

#include "hostlink.h"

#include "lvgl.h"
#include "esp_log.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "pg_perf";

/** 把 "(R)"/"(TM)"/CPU/Processor 这类厂商填充词去掉。 */
static void remove_words(char *s, const char *w)
{
    size_t n = strlen(w);
    char *p;
    while ((p = strstr(s, w)) != NULL) memmove(p, p + n, strlen(p + n) + 1);
}

/** 取能放进 128px 副标题的具体型号：i7-13700K / Ryzen 7 5800X。 */
static void brief_cpu(const char *in, char *out, size_t n)
{
    char t[32];
    strncpy(t, in ? in : "", sizeof(t) - 1);
    t[sizeof(t) - 1] = '\0';
    remove_words(t, "(R)");
    remove_words(t, "(TM)");
    remove_words(t, "CPU");
    remove_words(t, "Processor");

    char *r = strstr(t, "Ryzen");
    bool ryzen = r != NULL;
    if (!r) r = strstr(t, "Core");
    if (r) {
        if (!strncmp(r, "Core", 4)) {
            r += 4;
            while (*r == ' ') r++;
        }
        char *cut = strstr(r, "-Core");
        if (!cut) cut = strstr(r, " with ");
        if (!cut) cut = strstr(r, " w/");
        if (!cut) cut = strstr(r, " @");
        if (!cut) cut = strchr(r, '@');
        if (cut) {
            if (cut > r) {
                char *sp = cut;
                while (sp > r && sp[-1] == ' ') sp--;
                if (cut == strchr(r, '@')) *cut = '\0';
                else *sp = '\0';
            }
        }
        if (ryzen) {
            /* Ryzen 7 7745HX → R7 7745HX，给 128px 副标题留空间。 */
            char *p = r + 5;
            while (*p == ' ') p++;
            char tier = *p;
            char *last = strrchr(r, ' ');
            if (tier >= '1' && tier <= '9' && last && last[1])
                snprintf(out, n, "R%c %.*s", tier, (int)(n - 5), last + 1);
            else
                snprintf(out, n, "%.*s", (int)(n - 1), r);
        } else {
            snprintf(out, n, "%.*s", (int)(n - 1), r);
        }
    } else {
        char *last = strrchr(t, ' ');
        snprintf(out, n, "%.*s", (int)(n - 1), last && last[1] ? last + 1 : (t[0] ? t : "CPU"));
    }
}

/** GPU 名字去掉 "NVIDIA GeForce"/"AMD Radeon" 前缀，保留 RTX 4060 这种型号。 */
static void brief_gpu(const char *in, char *out, size_t n)
{
    const char *s = in ? in : "";
    static const char *const prefixes[] = {
        "NVIDIA GeForce ", "NVIDIA ", "AMD Radeon ", "AMD ", "Intel(R) ", "Intel "
    };
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
        size_t l = strlen(prefixes[i]);
        if (!strncmp(s, prefixes[i], l)) { s += l; break; }
    }
    snprintf(out, n, "%.*s", (int)(n - 1), s);
}

/* ---------------- 指标卡与平滑进度条 ---------------- */

#define PERF_CARD_N 4
#define PERF_BAR_W  128

typedef struct {
    lv_obj_t *val;
    lv_obj_t *unit;
    lv_obj_t *fill;
    lv_obj_t *sub;
    int x, y0;
    uint32_t accent;
} perf_card_t;

typedef struct {
    char val[24];
    char unit[8];
    char sub[64];
    int pct;
} perf_text_t;

static perf_card_t s_pc[PERF_CARD_N];
static lv_obj_t *s_perf_root;

static void bar_width_cb(void *var, int32_t v)
{
    lv_obj_set_width((lv_obj_t *)var, v);
}

static void metric(lv_obj_t *p, int idx, int x, int y0,
                   const char *label, const char *val, const char *unit,
                   const char *sub, int pct, uint32_t accent)
{
    uiw_text(p, label, x, y0, &font_12, C_T3);

    lv_obj_t *v = uiw_text(p, val, x, y0 + 18, &fontb_24, 0xFFFFFF);
    lv_obj_t *u = uiw_text(p, unit ? unit : "", x, y0 + 34, &font_12, C_T3);
    lv_obj_update_layout(p);
    lv_obj_set_x(u, x + lv_obj_get_width(v) + 3);

    uiw_box(p, x, y0 + 70, PERF_BAR_W, 5, 0x20242B, 3);
    int w = 0;
    if (pct > 0) {
        w = PERF_BAR_W * pct / 100;
        if (w > PERF_BAR_W) w = PERF_BAR_W;
    }
    lv_obj_t *fill = uiw_box(p, x, y0 + 70, w, 5, accent, 3);

    lv_obj_t *sub_lbl = uiw_text(p, sub, x, y0 + 84, &font_12, C_T3);

    s_pc[idx].val = v;
    s_pc[idx].unit = u;
    s_pc[idx].fill = fill;
    s_pc[idx].sub = sub_lbl;
    s_pc[idx].x = x;
    s_pc[idx].y0 = y0;
    s_pc[idx].accent = accent;
}

/** 只更新数字和文字；百分比数字立即显示新值，不插值，保证可读。 */
static void perf_apply_card(int idx, const perf_text_t *t)
{
    perf_card_t *c = &s_pc[idx];
    if (!c->val || !c->fill) return;

    if (strcmp(lv_label_get_text(c->val), t->val) != 0)
        lv_label_set_text(c->val, t->val);
    if (strcmp(lv_label_get_text(c->unit), t->unit) != 0)
        lv_label_set_text(c->unit, t->unit);
    if (c->sub && strcmp(lv_label_get_text(c->sub), t->sub) != 0)
        lv_label_set_text(c->sub, t->sub);

    if (s_perf_root) lv_obj_update_layout(s_perf_root);
    lv_obj_set_x(c->unit, c->x + lv_obj_get_width(c->val) + 3);

    /* 横条占比用 650ms 缓出动画平滑过渡；数字仍是上面刚更新的真实百分比。 */
    int target = 0;
    if (t->pct > 0) {
        target = PERF_BAR_W * t->pct / 100;
        if (target > PERF_BAR_W) target = PERF_BAR_W;
    }
    lv_anim_delete(c->fill, bar_width_cb);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, c->fill);
    lv_anim_set_values(&a, lv_obj_get_width(c->fill), target);
    lv_anim_set_time(&a, 650);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, bar_width_cb);
    lv_anim_start(&a);
}

/** 从当前 hostlink 快照生成四张卡的显示内容。 */
static void perf_values(const hostlink_state_t *h, bool ok, perf_text_t out[PERF_CARD_N])
{
    memset(out, 0, sizeof(perf_text_t) * PERF_CARD_N);
    for (int i = 0; i < PERF_CARD_N; i++) out[i].pct = -1;

    if (!ok) {
        for (int i = 0; i < PERF_CARD_N; i++) {
            snprintf(out[i].val, sizeof(out[i].val), "--");
        snprintf(out[i].sub, sizeof(out[i].sub), "等待电脑连接");

        }
        return;
    }

    /* CPU */
    int pct = (int)h->cpu.usage;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    snprintf(out[0].val, sizeof(out[0].val), "%d", pct);
    snprintf(out[0].unit, sizeof(out[0].unit), "%%");
    out[0].pct = pct;
    char model[32];
    brief_cpu(h->cpu_model, model, sizeof(model));
    if (h->cpu.temp > 0)
        snprintf(out[0].sub, sizeof(out[0].sub), "%s·%d°C", model, h->cpu.temp);
    else if (h->cpu.freq_mhz > 0.0f)
        snprintf(out[0].sub, sizeof(out[0].sub), "%s·%.1fGHz", model, (double)(h->cpu.freq_mhz / 1000.0f));
    else
        snprintf(out[0].sub, sizeof(out[0].sub), "%s", model);

    /* GPU */
    if (h->gpu.present) {
        pct = (int)h->gpu.usage;
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        snprintf(out[1].val, sizeof(out[1].val), "%d", pct);
        snprintf(out[1].unit, sizeof(out[1].unit), "%%");
        out[1].pct = pct;
        brief_gpu(h->gpu_model, model, sizeof(model));
        if (!model[0]) snprintf(model, sizeof(model), "独立显卡");
        if (h->gpu.temp > 0) snprintf(out[1].sub, sizeof(out[1].sub), "%s·%d°C", model, h->gpu.temp);
        else                 snprintf(out[1].sub, sizeof(out[1].sub), "%s", model);
    } else {
        snprintf(out[1].val, sizeof(out[1].val), "--");
        snprintf(out[1].sub, sizeof(out[1].sub), "暂无 GPU 数据");
    }

    /* 内存 */
    pct = (int)h->ram.percent;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    snprintf(out[2].val, sizeof(out[2].val), "%d", pct);
    snprintf(out[2].unit, sizeof(out[2].unit), "%%");
    out[2].pct = pct;
    snprintf(out[2].sub, sizeof(out[2].sub), "%.1f / %dGB",
             (double)h->ram.used_gb, (int)h->ram.total_gb);

    /* 网络 */
    double total = (double)(h->net.up_mbps + h->net.down_mbps);
    snprintf(out[3].val, sizeof(out[3].val), "%.1f", total);
    snprintf(out[3].unit, sizeof(out[3].unit), "MB/s");
    snprintf(out[3].sub, sizeof(out[3].sub), "↑%.1f · ↓%.1f",
             (double)h->net.up_mbps, (double)h->net.down_mbps);
    pct = total > 100.0 ? 100 : (int)total;
    if (pct < 0) pct = 0;
    out[3].pct = pct;
}

lv_obj_t *ui_page_build_perf(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);
    s_perf_root = s;

    const hostlink_state_t *h = hostlink_state();
    /* 不只判断“曾经收到过 metrics”，还要判断心跳是否仍在有效期内。
     * 超过 HOSTLINK_OFFLINE_TIMEOUT_MS（默认 6 秒）没有新消息就当作未连接。 */
    bool ok = h && hostlink_is_online();
    perf_text_t vals[PERF_CARD_N];
    perf_values(h, ok, vals);

    metric(s, 0, 12, 44, "CPU", vals[0].val, vals[0].unit, vals[0].sub, vals[0].pct, 0x6FA8DC);
    metric(s, 1, 148, 44, "GPU", vals[1].val, vals[1].unit, vals[1].sub, vals[1].pct, C_GREEN);
    metric(s, 2, 284, 44, "内存", vals[2].val, vals[2].unit, vals[2].sub, vals[2].pct, C_AMBER);
    metric(s, 3, 420, 44, "网络", vals[3].val, vals[3].unit, vals[3].sub, vals[3].pct, 0x9B8CFF);

    return s;
}

/* 上位机每秒上报新 metrics：不重建整页，只原地更新文字并让进度条
 * 从当前宽度平滑过渡到新占比。数字立即更新，避免插值导致读数模糊。 */
void ui_page_perf_tick(void)
{
    const hostlink_state_t *h = hostlink_state();
    static uint32_t last_seq = UINT32_MAX;
    static bool last_ok = false;
    /* has_metrics 只是“曾经收到过”，会一直为 true；这里必须用带超时的
     * hostlink_is_online()，否则断开后性能页会一直停在最后一帧旧数据。 */
    bool ok = h && hostlink_is_online();
    uint32_t seq = h ? h->seq : 0;
    if (ok != last_ok || (ok && seq != last_seq)) {
        last_ok = ok;
        last_seq = seq;
        if (ui_shell_cur_page() == UI_PG_PERF && !ui_shell_in_sub()) {
            perf_text_t vals[PERF_CARD_N];
            perf_values(h, ok, vals);
            for (int i = 0; i < PERF_CARD_N; i++) perf_apply_card(i, &vals[i]);
        }
    }
}
