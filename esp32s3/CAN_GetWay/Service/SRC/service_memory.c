#include "service_monitor.h"
#include "service_data.h"
#include "service_offline_cache.h"
#include "platform_log.h"

#include "esp_heap_caps.h"
#include <stdio.h>

#define DATA_MEMORY_DEBUG       1U
#define DATA_MEMORY_LOG_SIZE    160U

void Service_Monitor_LogMemoryInfo(void)
{
#if DATA_MEMORY_DEBUG
    char log_buffer[DATA_MEMORY_LOG_SIZE];

    int written;

    /* ---------- 1. 获取结构体实际大小 ---------- */

    size_t sample_size = sizeof(CanSample_t);

    size_t record_size = sizeof(DataSampleRecord_t);

    size_t snapshot_size = sizeof(DataSnapshot_t);

    /* ---------- 2. 计算采样记录存储空间 ---------- */

    size_t storage_size =
        record_size * OFFLINE_CACHE_CAPACITY;

    /* ---------- 3. 获取内部 RAM 信息 ---------- */

    size_t internal_free = heap_caps_get_free_size(
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT
    );

    size_t internal_largest = heap_caps_get_largest_free_block(
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT
    );

    /* ---------- 4. 获取外部 PSRAM 信息 ---------- */

    size_t psram_free = heap_caps_get_free_size(
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );

    size_t psram_largest = heap_caps_get_largest_free_block(
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
    );

    /* ---------- 5. 输出结构体大小 ---------- */

    written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Sample=%zu B Record=%zu B Snapshot=%zu B",
        sample_size,
        record_size,
        snapshot_size
    );

    if (written > 0 && (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("MEMORY", log_buffer);
    }

    /* ---------- 6. 输出预计存储空间 ---------- */

    written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Capacity=%u Storage=%zu B (%zu KiB)",
        (unsigned int)OFFLINE_CACHE_CAPACITY,
        storage_size,
        storage_size / 1024U
    );

    if (written > 0 && (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("MEMORY", log_buffer);
    }

    /* ---------- 7. 输出内部 RAM 信息 ---------- */

    written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Internal RAM: Free=%zu B (%zu KiB) "
        "Largest=%zu B (%zu KiB)",
        internal_free,
        internal_free / 1024U,
        internal_largest,
        internal_largest / 1024U
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("MEMORY", log_buffer);
    }

    /* ---------- 8. 输出 PSRAM 信息 ---------- */

    written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "PSRAM: Free=%zu B (%zu KiB) "
        "Largest=%zu B (%zu KiB)",
        psram_free,
        psram_free / 1024U,
        psram_largest,
        psram_largest / 1024U
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("MEMORY", log_buffer);
    }

    Service_OfflineCache_LogMemoryInfo();
#endif
}


/* ==================== 运行期间堆内存统计 ==================== */

void Service_Monitor_LogHeapStats(void)
{
    char log_buffer[DATA_MEMORY_LOG_SIZE];

    int written;

    /* ---------- 1. 内部 RAM 统计 ---------- */

    const uint32_t internal_caps =
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;

    size_t internal_free =
        heap_caps_get_free_size(internal_caps);

    size_t internal_min =
        heap_caps_get_minimum_free_size(internal_caps);

    size_t internal_largest =
        heap_caps_get_largest_free_block(internal_caps);

    /* ---------- 2. 外部 PSRAM 统计 ---------- */

    const uint32_t psram_caps =
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

    size_t psram_free =
        heap_caps_get_free_size(psram_caps);

    size_t psram_min =
        heap_caps_get_minimum_free_size(psram_caps);

    size_t psram_largest =
        heap_caps_get_largest_free_block(psram_caps);

    /* ---------- 3. 输出内部 RAM 统计 ---------- */

    written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "Internal Free=%zu Min=%zu Largest=%zu B",
        internal_free,
        internal_min,
        internal_largest
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("SYS_HEAP", log_buffer);
    }
    else
    {
        Platform_LogInfo(
            "SYS_HEAP",
            "Internal RAM formatting failed"
        );
    }

    /* ---------- 4. 输出外部 PSRAM 统计 ---------- */

    written = snprintf(
        log_buffer,
        sizeof(log_buffer),
        "PSRAM Free=%zu Min=%zu Largest=%zu B",
        psram_free,
        psram_min,
        psram_largest
    );

    if (written > 0 &&
        (size_t)written < sizeof(log_buffer))
    {
        Platform_LogInfo("SYS_HEAP", log_buffer);
    }
    else
    {
        Platform_LogInfo(
            "SYS_HEAP",
            "PSRAM formatting failed"
        );
    }
}