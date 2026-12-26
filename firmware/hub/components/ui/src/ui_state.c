/**
 * @file ui_state.c
 * @brief 界面跨页状态 + 城市表 + NVS 持久化
 */

#include "ui_state.h"
#include "ui_shell.h"
#include "bsp_display.h"
#include "weather_http.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "uistate";
#define NVS_NS   "uicfg"

static ui_state_t s_st = {
    .sel_port   = 0,
    .wave_mode  = 0,
    .lang       = 0,
    .bright     = 4,
    .off_idx    = 0,
    .ip_auto    = 0,
    .wake_state = 0,
    .prov_on    = 0,
    .forget_arm = 0,
    .reset_done_port = -1,
    .page_mask  = UI_PAGE_MASK_ALL,
    .default_page = 0,
    .page_order = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 },
    .page_order_rev = 0,
    .idle_style = 0,
    .wall_theme = 0,
    .startup_page = -1,
    .startup_delay = 0,
    .shutdown_page = -1,
    .shutdown_delay = 0,
    .telemetry_ms = 2000,
    .remote_shutdown = false,
};

static bool page_order_valid(const uint8_t *o)
{
    if (!o) return false;
    uint32_t seen = 0;
    for (int i = 0; i < UI_SHELL_PAGES; i++) {
        if (o[i] >= UI_SHELL_PAGES || (seen & (1u << o[i]))) return false;
        seen |= (1u << o[i]);
    }
    return seen == ((1u << UI_SHELL_PAGES) - 1u);
}

ui_state_t *ui_state(void) { return &s_st; }

int ui_state_bright_pct(void)
{
    /* 四舍五入而不是截断：5/8 应该显示 63% 而不是 62% */
    return ((s_st.bright + 1) * 100 + 4) / 8;
}

/* ---------------- 城市表 ---------------- */
/* 与 sim/main.c 完全同一份静态数据。
 * 注意：这是**原型数据**，不是真实定位服务的结果。
 * 界面上只在"手动选择城市"时用到；自动定位要接 IP 定位接口（尚未实现）。 */

static const char *const s_regions[UI_REGION_N] = {
    "直辖市",
    "浙江省", "江苏省", "广东省", "四川省", "湖北省",
    "湖南省", "福建省", "山东省", "陕西省", "云南省",
};

static const char *const s_city_of_region[UI_REGION_N][UI_MAX_CITY_OF_REGION] = {
    /* 直辖市：右栏并列 4 个 */
    { "北京", "上海", "天津", "重庆" },
    /* 浙江省 */
    { "杭州", "宁波", "温州", "绍兴", "嘉兴", "金华",
      "台州", "湖州", "衢州", "丽水", "舟山" },
    /* 江苏省 */
    { "南京", "苏州", "无锡", "常州", "徐州", "南通",
      "扬州", "镇江", "盐城", "淮安", "泰州", "宿迁" },
    /* 广东省 */
    { "广州", "深圳", "东莞", "佛山", "珠海", "中山",
      "惠州", "汕头", "江门", "湛江", "肇庆", "清远" },
    /* 四川省 */
    { "成都", "绵阳", "德阳", "宜宾", "泸州", "南充",
      "乐山", "自贡", "内江", "达州" },
    /* 湖北省 */
    { "武汉", "宜昌", "襄阳", "荆州", "黄石", "十堰",
      "孝感", "荆门", "鄂州", "咸宁" },
    /* 湖南省 */
    { "长沙", "株洲", "湘潭", "衡阳", "岳阳", "常德",
      "郴州", "益阳", "永州", "邵阳" },
    /* 福建省 */
    { "福州", "厦门", "泉州", "漳州", "莆田", "龙岩",
      "三明", "南平", "宁德" },
    /* 山东省 */
    { "济南", "青岛", "烟台", "潍坊", "临沂", "淄博",
      "济宁", "泰安", "威海", "德州" },
    /* 陕西省 */
    { "西安", "宝鸡", "咸阳", "渭南", "延安", "汉中",
      "榆林", "安康", "商洛" },
    /* 云南省 */
    { "昆明", "曲靖", "玉溪", "大理", "丽江", "红河",
      "文山", "普洱", "保山" },
};

const char *const *ui_state_cities_of(int region)
{
    if (region < 0 || region >= UI_REGION_N) region = 0;
    return s_city_of_region[region];
}

const char *ui_state_region_name(int region)
{
    if (region < 0 || region >= UI_REGION_N) region = 0;
    return s_regions[region];
}

int ui_state_region_count(void) { return UI_REGION_N; }

/* ---------------- 当前城市 ---------------- */
/* 存字符串而不是指针：city 会被 NVS 读出来的内容覆盖，
 * 存指针会让 g_city 指向静态表里的某一项，之后一旦改成"自定义城市"
 * 就会指向临时内存，页面读到时已经是垃圾。 */
static char s_city[24] = "广州";
/* 上次成功写入 NVS 的值：用于 ui_state_save() 只写真正变化的字段，
 * 避免每调一次 save 就把 14 个键全部重写一遍。 */
static ui_state_t s_saved;
static char s_saved_city[24];
static bool s_saved_valid;

const char *ui_state_city(void) { return s_city; }

/* 自动定位开启且已定位成功时，界面显示定位城市；否则显示手动城市。
 * 只影响"显示"，不改 s_city —— 手动选择仍保留，关掉自动后立即回到手动城市。 */
const char *ui_state_display_city(void)
{
    if (s_st.ip_auto) {
        ip_loc_t loc;
        if (weather_get_location(&loc) && loc.shi[0]) {
            static char auto_city[24];
            snprintf(auto_city, sizeof(auto_city), "%s", loc.shi);
            return auto_city;
        }
    }
    return s_city;
}

const char *ui_state_weather_city(void)
{
    /* 显示"用户正在使用的目标城市"而不是上一轮天气数据的城市：
     * 选中杭州后 settings/天气页应立即显示杭州，天气任务随后异步拉数据；
     * 之前继续显示旧数据里的广州，看起来像选择没生效。 */
    return ui_state_display_city();
}

void ui_state_set_city(const char *city)
{
    if (!city || !city[0]) return;
    if (strcmp(s_city, city) == 0) return;   /* 重复点当前城市不写 NVS */
    snprintf(s_city, sizeof(s_city), "%s", city);
    ui_state_save();
}

/* ---------------- NVS ---------------- */

void ui_state_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGI(TAG, "无已保存的界面偏好，用默认值");
        return;
    }

    int32_t v = 0;
    if (nvs_get_i32(h, "bright", &v) == ESP_OK && v >= 0 && v <= 7) s_st.bright = (int)v;
    if (nvs_get_i32(h, "offidx", &v) == ESP_OK && v >= 0 && v <= 3) s_st.off_idx = (int)v;
    if (nvs_get_i32(h, "lang",   &v) == ESP_OK && v >= 0 && v <= 1) s_st.lang = (int)v;
    if (nvs_get_i32(h, "ipauto", &v) == ESP_OK && v >= 0 && v <= 1) s_st.ip_auto = (int)v;
    uint32_t uv = 0;
    if (nvs_get_u32(h, "pages", &uv) == ESP_OK && uv != 0 && uv <= UI_PAGE_MASK_ALL) {
        /* 旧固件的“全部页面”位图精确是 0x7F/0x1FF/0x3FF；只对这些旧全集
         * 做补新页迁移。不能写成 <=：新固件用户可以主动隐藏高位页面，例如
         * 303(0x12F)=只保留0..3/5/8，若按 <=0x1FF 处理会强行补上音乐/频谱
         * (bit9/10)变成1839，表现就是重启/重连后隐藏的音乐页又冒出来。 */
        if (uv == 0x7Fu) uv |= (1u << 7) | (1u << 8) | (1u << 9) | (1u << 10);
        else if (uv == 0x1FFu) uv |= (1u << 9) | (1u << 10);
        else if (uv == 0x3FFu) uv |= (1u << 10);
        s_st.page_mask = uv;
    }
    /* 设置页（P5）固定显示，不能通过页面显示设置隐藏。 */
    s_st.page_mask |= (1u << 5);
    if (nvs_get_i32(h, "rshut", &v) == ESP_OK && (v == 0 || v == 1)) s_st.remote_shutdown = v != 0;
    if (nvs_get_i32(h, "uistyle", &v) == ESP_OK && v >= 0 && v <= 2) s_st.idle_style = (int)v;
    if (nvs_get_i32(h, "wallthm", &v) == ESP_OK && v >= 0 && v <= 1) s_st.wall_theme = (int)v;
    if (nvs_get_i32(h, "startpg", &v) == ESP_OK && v >= -1 && v < UI_SHELL_PAGES) s_st.startup_page = (int)v;
    if (nvs_get_i32(h, "telms", &v) == ESP_OK && v >= 200 && v <= 2000) s_st.telemetry_ms = (int)v;
    if (nvs_get_i32(h, "startdl", &v) == ESP_OK && v >= 0 && v <= 300) s_st.startup_delay = (int)v;
    if (nvs_get_i32(h, "shutpg", &v) == ESP_OK && v >= -1 && v < UI_SHELL_PAGES) s_st.shutdown_page = (int)v;
    if (nvs_get_i32(h, "shutdl", &v) == ESP_OK && v >= 0 && v <= 300) s_st.shutdown_delay = (int)v;
    {
        uint8_t order[11];
        size_t olen = sizeof(order);
        size_t loaded_order_len = 0;
    if (nvs_get_blob(h, "order", order, &olen) == ESP_OK) {
            if (olen == sizeof(order) && page_order_valid(order)) {
                memcpy(s_st.page_order, order, sizeof(order));
                loaded_order_len = olen;
            } else if (olen == 10 || olen == 9 || olen == 7) {
                /* 旧版 7/9/10 页顺序迁移：新页面追加到末尾。 */
                uint8_t old[11] = { 0 };
                memcpy(old, order, olen);
                for (int k = (int)olen; k < UI_SHELL_PAGES; k++) old[k] = (uint8_t)k;
                if (page_order_valid(old)) memcpy(s_st.page_order, old, sizeof(old));
            }
        }
        /* 注意：旧顺序长度只用于补全页面顺序，不要再据此强制打开最后页。
         * 否则用户在0.9.32用303隐藏音乐/频谱后，只要NVS里order还是旧长度，
         * 每次重启都会把page10(频谱)重新打开成1327。旧固件的页面可见性
         * 迁移已经由上面 pages 位图的精确0x7F/0x1FF/0x3FF规则完成。 */
    }
    int32_t dp = 0;
    if (nvs_get_i32(h, "defpg", &dp) == ESP_OK && dp >= 0 && dp < UI_SHELL_PAGES)
        s_st.default_page = dp;
    if (!(s_st.page_mask & (1u << s_st.default_page))) {
        s_st.default_page = 0;
        for (int i = 0; i < UI_SHELL_PAGES; i++) {
            int p = s_st.page_order[i];
            if (s_st.page_mask & (1u << p)) { s_st.default_page = p; break; }
        }
    }

    size_t len = sizeof(s_city);
    if (nvs_get_str(h, "city", s_city, &len) != ESP_OK) {
        /* 没有就保留默认 */
    }

    nvs_close(h);

    /* 建立“已持久化”基线；后续 save 只写变化字段。 */
    s_saved = s_st;
    snprintf(s_saved_city, sizeof(s_saved_city), "%s", s_city);
    s_saved_valid = true;

    /* 亮度**先不生效**，只记在状态里。
     * 上电时面板 GRAM 还是随机内容，提前点亮 = 花屏。
     * 真正的开灯在 ui_core.c 首帧刷新之后（见那里的注释）。 */

    ESP_LOGI(TAG, "界面偏好已载入：亮度 %d%% / 息屏 %d / 城市 %s",
             ui_state_bright_pct(), s_st.off_idx, s_city);
}

void ui_state_save(void)
{
    if (!s_saved_valid) {
        memset(&s_saved, 0, sizeof(s_saved));
        s_saved_city[0] = '\0';
        s_saved_valid = true;
    }

    bool changed = false;
    bool order_changed = page_order_valid(s_st.page_order) &&
                         memcmp(s_saved.page_order, s_st.page_order, UI_SHELL_PAGES) != 0;
    bool city_changed = strcmp(s_saved_city, s_city) != 0;
    if (s_saved.bright != s_st.bright ||
        s_saved.off_idx != s_st.off_idx ||
        s_saved.lang != s_st.lang ||
        s_saved.ip_auto != s_st.ip_auto ||
        s_saved.page_mask != s_st.page_mask ||
        s_saved.default_page != s_st.default_page ||
        order_changed ||
        s_saved.remote_shutdown != s_st.remote_shutdown ||
        s_saved.idle_style != s_st.idle_style ||
        s_saved.wall_theme != s_st.wall_theme ||
        s_saved.startup_page != s_st.startup_page ||
        s_saved.startup_delay != s_st.startup_delay ||
        s_saved.shutdown_page != s_st.shutdown_page ||
        s_saved.shutdown_delay != s_st.shutdown_delay ||
        s_saved.telemetry_ms != s_st.telemetry_ms ||
        city_changed) {
        changed = true;
    }
    if (!changed) return;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "NVS 打开失败，偏好未保存");
        return;
    }

    if (s_saved.bright != s_st.bright) nvs_set_i32(h, "bright", s_st.bright);
    if (s_saved.off_idx != s_st.off_idx) nvs_set_i32(h, "offidx", s_st.off_idx);
    if (s_saved.lang != s_st.lang) nvs_set_i32(h, "lang", s_st.lang);
    if (s_saved.ip_auto != s_st.ip_auto) nvs_set_i32(h, "ipauto", s_st.ip_auto);
    if (s_saved.page_mask != s_st.page_mask) nvs_set_u32(h, "pages", s_st.page_mask);
    if (s_saved.default_page != s_st.default_page) nvs_set_i32(h, "defpg", (int32_t)s_st.default_page);
    if (order_changed) nvs_set_blob(h, "order", s_st.page_order, UI_SHELL_PAGES);
    if (s_saved.remote_shutdown != s_st.remote_shutdown)
        nvs_set_i32(h, "rshut", s_st.remote_shutdown ? 1 : 0);
    if (s_saved.idle_style != s_st.idle_style) nvs_set_i32(h, "uistyle", s_st.idle_style);
    if (s_saved.wall_theme != s_st.wall_theme) nvs_set_i32(h, "wallthm", s_st.wall_theme);
    if (s_saved.startup_page != s_st.startup_page) nvs_set_i32(h, "startpg", s_st.startup_page);
    if (s_saved.startup_delay != s_st.startup_delay) nvs_set_i32(h, "startdl", s_st.startup_delay);
    if (s_saved.shutdown_page != s_st.shutdown_page) nvs_set_i32(h, "shutpg", s_st.shutdown_page);
    if (s_saved.shutdown_delay != s_st.shutdown_delay) nvs_set_i32(h, "shutdl", s_st.shutdown_delay);
    if (s_saved.telemetry_ms != s_st.telemetry_ms) nvs_set_i32(h, "telms", s_st.telemetry_ms);
    if (city_changed) nvs_set_str(h, "city", s_city);
    nvs_commit(h);
    nvs_close(h);
    s_saved = s_st;
    snprintf(s_saved_city, sizeof(s_saved_city), "%s", s_city);
}
