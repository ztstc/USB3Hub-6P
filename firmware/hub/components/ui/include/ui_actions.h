#pragma once
/**
 * @file ui_actions.h
 * @brief 界面动作枚举（与 sim/main.c 的 sim_act_t 一一对应）
 *
 * 设计意图（沿用模拟器）：页面只负责画，点击统一派发一个"动作"，
 * 由 ui_actions.c 里的分派器决定"去哪 / 改什么状态 / 重建哪一页"。
 *
 * 这样做的好处：同一套页面代码，模拟器可以接演示后端、
 * 真机接真实硬件后端，页面本身不用改。
 */

#include <stdint.h>

typedef enum {
    ACT_PAGE = 0,        /* arg = 0..5  切主页面 */
    ACT_SUB,             /* arg = 0..5  打开设置子页 */
    ACT_FAULT,           /* 打开「异常提示」页 */
    ACT_WAVE_PORT,       /* arg = 0..5  波形页选口（并从端口总览跳过来） */
    ACT_WAVE_MODE,       /* 波形页底部小框：切换「电压电流 / 上下传速率」 */
    ACT_LANG,            /* arg = 0 中文 / 1 English */
    ACT_RESET_CHARGE,    /* arg = 0..5  长按完成：重置该口累计电量 */
    ACT_RESET_DISARM,    /* 「已清零」提示到时：重建波形页 */
    ACT_WOL_DONE,        /* 长按 1.5s 完成：发 WOL */
    ACT_WIFI_PROV,       /* 进入手机配网说明页 */
    ACT_WIFI_FORGET,     /* 忘记网络（二次确认） */
    ACT_FORGET_DISARM,   /* 「忘记网络」确认态超时：恢复按钮 */
    ACT_UPDATE_ACTION,   /* arg = 0 稍后 / 1 立即更新 / 2 重新检查 */
    ACT_OPEN_UPDATE,     /* 从「关于」进入固件更新页 */
    ACT_TOGGLE_IPAUTO,   /* 天气定位：自动 / 手动 */
    ACT_OPEN_CITY,       /* 进入「选择城市」 */
    ACT_PICK_PROV,       /* arg = 0..10  切换省份 */
    ACT_PICK_CITY,       /* arg = 0..11  选中城市 */
    ACT_SET_OFFSCREEN,   /* arg = 0..3   自动息屏档位 */
    ACT_SET_BRIGHT,      /* arg = 0..7   亮度档 */
    ACT_FACTORY_RESET,   /* 恢复出厂设置（长按完成） */
    ACT_WIFI_SCAN,       /* 重新扫描 WiFi */
    ACT_WIFI_PICK,       /* arg = 0..n   扫描列表选中某项 */
    ACT_MUSIC_PREV,      /* 音乐页：上一首 */
    ACT_MUSIC_PLAY,      /* 音乐页：播放/暂停 */
    ACT_MUSIC_NEXT,      /* 音乐页：下一首 */
    ACT_VOL_DOWN,        /* 音乐页：音量减 */
    ACT_VOL_UP,          /* 音乐页：音量加 */
    ACT_OTA_EXIT,        /* 固件升级模式：退出并返回正常 HID-only 模式 */
    ACT_OVC_RESET,       /* 过流保护页：重置软件锁存，重新检测 */
} ui_act_t;

/** 动作分派总入口（ui_actions.c 实现） */
void ui_do_act(int act, int arg);
