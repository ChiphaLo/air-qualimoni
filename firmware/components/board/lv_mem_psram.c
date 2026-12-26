/* LVGL 的内存全部从 PSRAM 分配（sdkconfig 里选了 LV_USE_CUSTOM_MALLOC，由这里实现）。
 *
 * 原先用 C 库 malloc：≤ SPIRAM_MALLOC_ALWAYSINTERNAL（4 KB）的小块都进内部 RAM，界面上成千上万个对象、
 * 样式、文字把内部 RAM（在 P4 上同时就是 DMA 内存）吃到只剩十几 KB。HTTPS 握手时硬件 AES 要申请 DMA
 * 描述符和对齐缓冲，申请不到就握手失败，表现为偶发"连不上服务器"；SDIO 收包缓冲也从这里出。
 * LVGL 的对象只被 CPU 访问，走缓存，放 PSRAM 不影响 DMA，也基本不影响绘制速度。 */
#include "lvgl.h"

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM

#include "esp_heap_caps.h"

#define LV_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

void lv_mem_init(void)
{
}

void lv_mem_deinit(void)
{
}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes)
{
    LV_UNUSED(mem);
    LV_UNUSED(bytes);
    return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool)
{
    LV_UNUSED(pool);
}

/* PSRAM 满了才退回内部 RAM */
void *lv_malloc_core(size_t size)
{
    return heap_caps_malloc_prefer(size, 2, LV_CAPS, MALLOC_CAP_DEFAULT);
}

void *lv_realloc_core(void *p, size_t new_size)
{
    return heap_caps_realloc_prefer(p, new_size, 2, LV_CAPS, MALLOC_CAP_DEFAULT);
}

void lv_free_core(void *p)
{
    heap_caps_free(p);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon_p)
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, LV_CAPS);
    lv_memzero(mon_p, sizeof(*mon_p));
    mon_p->total_size = info.total_free_bytes + info.total_allocated_bytes;
    mon_p->free_size = info.total_free_bytes;
    mon_p->free_biggest_size = info.largest_free_block;
    mon_p->free_cnt = info.free_blocks;
    mon_p->used_cnt = info.allocated_blocks;
    mon_p->max_used = mon_p->total_size - info.minimum_free_bytes;
    mon_p->used_pct = mon_p->total_size ? (uint8_t)(100 - 100 * info.total_free_bytes / mon_p->total_size) : 0;
}

lv_result_t lv_mem_test_core(void)
{
    return heap_caps_check_integrity(LV_CAPS, false) ? LV_RESULT_OK : LV_RESULT_INVALID;
}

#endif

