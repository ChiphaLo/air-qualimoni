#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

/* ── 时间：窗口模式跟随真实时间，截图模式用脚本推进的虚拟时间 ── */
int64_t sim_uptime_ms(void);
void sim_time_use_virtual(void);
void sim_time_advance(uint32_t ms);
void sim_time_skip(uint32_t ms);  /* 快进（不经过界面循环） */
uint32_t sim_start_epoch(void);

/* ── 后端（sim_backend.c） ── */
/* data_dir 为 NULL 时不模拟存储卡；warp_s 为开机前先快进的秒数，让传感器过完预热 */
void sim_backend_init(const char *data_dir, uint32_t warp_s);
void sim_backend_poll(void);            /* 主循环里反复调用 */
void sim_backend_set_air(int quality);  /* 0 = 按日常曲线，1 = 良，2 = 较差，3 = 很差，4 = SPS30 坏数据 */
int sim_backend_backlight(void);
int sim_backend_restarts(void); /* ui_backend_restart() 被调用的次数 */
/* 假的固件升级：查询 0.8 s、安装 3 s。脚本可以直接改服务器和卡上的版本（空串 = 没有），
 * 或让下一次安装在一半时以 why 失败 */
void sim_backend_ota_set(const char *online_ver, const char *sd_ver, const char *rolled_back);
void sim_backend_ota_fail_next(const char *why);
/* 假装有人在浏览器里上传；没打开上传页时返回 false */
bool sim_backend_ota_lan_upload(void);

/* ── 截图模式（sim_shot.c） ── */
lv_display_t *sim_shot_display_create(int n_fb); /* n_fb：模拟的面板帧缓冲数（2 或 3） */
void sim_shot_set_comp(bool on);                /* false = 不提供合成层（对比旧的图片过渡） */
int sim_shot_run(const char *out_dir);  /* 跑完脚本返回失败的检查数 */
/* 性能测试。k_frame / k_snap = PC→P4 耗时系数（标定程序 calib/ 给出）：前者用于过渡中的每帧（图片搬运，
 * 访存为主），后者用于过渡前的截图（控件渲染）；0 = 只输出 PC 数据。ppa_mpx = PPA 旋转吞吐（Mpx/s） */
int sim_shot_bench(double k_frame, double k_snap, double ppa_mpx);
