/*
 * LVGL's heap, placed in PSRAM.
 *
 * The panel has 13 MB of PSRAM free and ~25 KiB of internal RAM once Wi-Fi is
 * up. LVGL keeps every widget, style and string on its own heap, and with the
 * default C-library allocator that heap lands in internal RAM: one redesigned
 * screen is ~100 objects, tens of KiB, and the weather poll and the HTTP/OTA
 * server then fail to create their tasks.
 *
 * Selecting LV_USE_CUSTOM_MALLOC routes lv_malloc() here instead. Objects are
 * read while a partial area is redrawn, which PSRAM serves fine (the
 * framebuffers are already there); internal RAM is left to the network stacks.
 * The fallback keeps a board without PSRAM working.
 */
#include "lvgl.h"

#include "esp_heap_caps.h"

#if CONFIG_LV_USE_CUSTOM_MALLOC

void lv_mem_init(void)
{
}

void lv_mem_deinit(void)
{
}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes)
{
    (void)mem;
    (void)bytes;
    return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool)
{
    (void)pool;
}

void *lv_malloc_core(size_t size)
{
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    return p != NULL ? p : heap_caps_malloc(size, MALLOC_CAP_INTERNAL);
}

void *lv_realloc_core(void *p, size_t new_size)
{
    void *q = heap_caps_realloc(p, new_size, MALLOC_CAP_SPIRAM);
    if (q == NULL) {
        q = heap_caps_realloc(p, new_size, MALLOC_CAP_INTERNAL);
    }
    return q;
}

void lv_free_core(void *p)
{
    heap_caps_free(p);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon_p)
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, MALLOC_CAP_SPIRAM);
    mon_p->total_size = info.total_free_bytes + info.total_allocated_bytes;
    mon_p->free_cnt = info.free_blocks;
    mon_p->free_size = info.total_free_bytes;
    mon_p->free_biggest_size = info.largest_free_block;
    mon_p->used_cnt = info.allocated_blocks;
    mon_p->max_used = info.total_allocated_bytes;
    mon_p->used_pct = mon_p->total_size > 0
                          ? (uint8_t)((info.total_allocated_bytes * 100) / mon_p->total_size)
                          : 0;
    mon_p->frag_pct = mon_p->free_size > 0
                          ? (uint8_t)(100 - (info.largest_free_block * 100) / mon_p->free_size)
                          : 0;
}

lv_result_t lv_mem_test_core(void)
{
    return LV_RESULT_OK;
}

#endif /* CONFIG_LV_USE_CUSTOM_MALLOC */
