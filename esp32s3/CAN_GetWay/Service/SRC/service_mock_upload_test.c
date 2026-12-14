#include "service_mock_upload.h"
#include "service_offline_cache.h"
#include "platform_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>

#define BATCH_SIZE       16U
#define NORMAL_MS        15000U
#define PAUSE_MS         30000U
#define OVERFLOW_WRITES  5000U

typedef enum {
    WAIT_DATA, NORMAL, PAUSE, RECOVERY, OVERFLOW, FINAL_DRAIN, DONE, FAILED
} Phase;

static const char *const names[] = {
    "WAIT_DATA", "NORMAL", "PAUSE", "RECOVERY", "OVERFLOW", "FINAL_DRAIN", "DONE", "FAILED"
};

// 仅测试任务访问，上传副本不占用任务栈。
static struct {
    Phase phase;
    uint64_t start, last_log, recovery_ms, final_ms, delayed_id;
    OfflineCacheStats_t base;
    OfflineRecord_t batch[BATCH_SIZE];
    uint64_t batches, sent, removed;
    unsigned timeouts;
    bool multi, duplicate, invalid, expired, wrap;
} test;
static TaskHandle_t handle;

static void report(const char *tag, const OfflineCacheStats_t *s)
{
    char line[224];
    uint64_t now = Platform_GetUptimeMs();
    snprintf(line, sizeof line,
             "State=%s Elapsed=%" PRIu64 "ms Write=%" PRIu64 " ACK=%" PRIu64
             " Count=%zu Peak=%zu Dropped=%zu Timeout=%u",
             names[test.phase], now - test.start, s->write_count, s->ack_count,
             s->count, s->peak_count, s->dropped, test.timeouts);
    Platform_LogInfo(tag, line);
    test.last_log = now;
}

static void enter(Phase phase, const OfflineCacheStats_t *s)
{
    test.phase = phase;
    test.start = Platform_GetUptimeMs();
    test.base = *s;
    report("TEST_STATE", s);
}

static void fail(const char *reason)
{
    test.phase = FAILED;
    Platform_LogInfo("TEST_FAIL", reason);
}

static bool read_stats(OfflineCacheStats_t *s)
{
    ProjectError_t rc = Service_OfflineCache_GetStats(s);
    if (rc == PROJECT_ERR_TIMEOUT) {
        test.timeouts++;
        return false;
    }
    if (rc != PROJECT_OK) {
        fail("GetStats failed");
        return false;
    }
    if (s->write_count != s->ack_count + (uint64_t)s->dropped + s->count ||
        s->count > s->peak_count || s->peak_count > OFFLINE_CACHE_CAPACITY ||
        s->next_record_id != s->write_count + 1U) {
        fail("Cache accounting mismatch");
        return false;
    }
    return true;
}

// 超时只重试同一 ACK，不能再次登记批次。
static ProjectError_t ack(uint64_t id, size_t *removed)
{
    for (unsigned i = 0; i < 5U; ++i) {
        ProjectError_t rc = Service_OfflineCache_Ack(id, removed);
        if (rc != PROJECT_ERR_TIMEOUT) {
            return rc;
        }
        test.timeouts++;
        vTaskDelay(1);
    }
    return PROJECT_ERR_TIMEOUT;
}

static void upload(const OfflineCacheStats_t *s, unsigned delay_ms, bool hold)
{
    size_t n = 0, removed = 0;
    size_t limit = BATCH_SIZE;
    // 若整批恰好对齐数组末尾，留一条给下一批，确保实际跨尾复制。
    if (!test.wrap && s->count > BATCH_SIZE &&
        s->read_pos + BATCH_SIZE == OFFLINE_CACHE_CAPACITY) {
        limit--;
    }
    ProjectError_t rc = Service_OfflineCache_BeginBatch(test.batch, limit, &n);
    if (rc == PROJECT_ERR_TIMEOUT) {
        test.timeouts++;
        return;
    }
    if (rc == PROJECT_ERR_NO_DATA) {
        return;
    }
    if (rc != PROJECT_OK || n == 0 || n > limit) {
        fail("BeginBatch failed");
        return;
    }

    uint64_t first = test.batch[0].record_id;
    uint64_t last = test.batch[n - 1U].record_id;
    for (size_t i = 0; i < n; ++i) {
        if (test.batch[i].record_id != first + i) {
            fail("Non-contiguous batch");
            return;
        }
    }
    if (!test.wrap && (first - 1U) % OFFLINE_CACHE_CAPACITY + n > OFFLINE_CACHE_CAPACITY) {
        test.wrap = true;
        Platform_LogInfo("TEST_CHECK", "Cross-boundary batch OK");
    }
    if (!test.invalid) {
        if (ack(last + 1U, &removed) != PROJECT_ERR_INVALID_ARG || removed != 0) {
            fail("Out-of-range ACK");
            return;
        }
        test.invalid = true;
    }
    test.sent += n;
    if (hold) {
        test.delayed_id = last;
        Platform_LogInfo("TEST_CHECK", "Holding ACK until batch is overwritten");
        return;
    }

    // BeginBatch 已释放互斥锁。等待期间 DataTask 可以继续追加记录。
    if (delay_ms) {
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
    if (ack(last, &removed) != PROJECT_OK || removed > n ||
        (test.phase != FINAL_DRAIN && removed != n)) {
        fail("ACK removal mismatch");
        return;
    }
    test.batches++;
    test.removed += removed;
    if (n > 1U && removed == n) {
        test.multi = true;
    }
    if (!test.duplicate) {
        if (ack(last, &removed) != PROJECT_ERR_NO_DATA || removed != 0) {
            fail("Duplicate ACK");
            return;
        }
        test.duplicate = true;
    }
}

static void overflow(const OfflineCacheStats_t *s)
{
    if (s->ack_count != test.base.ack_count) {
        fail("Unexpected ACK during overflow");
        return;
    }
    if (!test.delayed_id && s->count >= BATCH_SIZE) {
        upload(s, 0, true);
        return;
    }
    uint64_t added = s->write_count - test.base.write_count;
    if (added < OVERFLOW_WRITES) {
        return;
    }
    if (s->count != OFFLINE_CACHE_CAPACITY ||
        s->dropped - test.base.dropped != added + test.base.count - s->count) {
        fail("Overflow accounting mismatch");
        return;
    }

    // 用前后两次统计夹住 Peek，允许生产者在两个接口调用之间写入。
    OfflineRecord_t oldest;
    size_t copied = 0, removed = 0;
    ProjectError_t rc = Service_OfflineCache_PeekBatch(&oldest, 1U, &copied);
    if (rc == PROJECT_ERR_TIMEOUT) {
        test.timeouts++;
        return;
    }
    if (rc != PROJECT_OK || copied != 1U) {
        fail("Cannot peek oldest record");
        return;
    }
    OfflineCacheStats_t after;
    if (!read_stats(&after)) {
        return;
    }
    if (oldest.record_id < s->next_record_id - s->count ||
        oldest.record_id > after.next_record_id - after.count ||
        oldest.record_id <= test.delayed_id) {
        fail("Oldest ID mismatch");
        return;
    }
    if (ack(test.delayed_id, &removed) != PROJECT_OK || removed != 0U) {
        fail("Expired ACK mismatch");
        return;
    }
    test.expired = true;
    test.batches++;
    char line[160];
    snprintf(line, sizeof line, "Added=%" PRIu64 " Covered=%zu Oldest=%" PRIu64
             " ExpiredACK=%" PRIu64 " Removed=0", added,
             s->dropped - test.base.dropped, oldest.record_id, test.delayed_id);
    Platform_LogInfo("TEST_CHECK", line);
    enter(FINAL_DRAIN, &after);
}

static void result(const OfflineCacheStats_t *s)
{
    char line[224];
    snprintf(line, sizeof line, "Recovery=%" PRIu64 "ms FinalDrain=%" PRIu64
             "ms Peak=%zu Dropped=%zu Batch=%" PRIu64 " Sent=%" PRIu64
             " Removed=%" PRIu64, test.recovery_ms, test.final_ms,
             s->peak_count, s->dropped, test.batches, test.sent, test.removed);
    Platform_LogInfo("TEST_RESULT", line);
    snprintf(line, sizeof line, "MultiACK=%d DuplicateACK=%d InvalidACK=%d "
             "ExpiredACK=%d Wrap=%d Timeout=%u Error=%d",
             test.multi, test.duplicate, test.invalid, test.expired, test.wrap,
             test.timeouts, test.phase == FAILED);
    Platform_LogInfo("TEST_RESULT", line);
}

static void drain(const OfflineCacheStats_t *before)
{
    // 最后一小批立即确认，避免 10ms 等待期间新到样本导致无法观察到空缓存。
    if (before->count) {
        upload(before, before->count <= BATCH_SIZE ? 0U : 10U, false);
    }
    OfflineCacheStats_t after;
    if (test.phase == FAILED || !read_stats(&after)) {
        return;
    }
    if (test.phase == RECOVERY && after.dropped != 0U) {
        fail("Unexpected loss during recovery");
        return;
    }
    if (after.count != 0U) {
        return;
    }
    uint64_t elapsed = Platform_GetUptimeMs() - test.start;
    if (test.phase == RECOVERY) {
        test.recovery_ms = elapsed;
        enter(OVERFLOW, &after);
    } else {
        test.final_ms = elapsed;
        if (!test.multi || !test.invalid || !test.duplicate || !test.expired ||
            !test.wrap || test.removed != after.ack_count) {
            fail("Incomplete test coverage or ACK mismatch");
        } else {
            enter(DONE, &after);
        }
        result(&after);
    }
}

static void step(const OfflineCacheStats_t *s)
{
    uint64_t elapsed = Platform_GetUptimeMs() - test.start;
    switch (test.phase) {
    case WAIT_DATA:
        if (s->write_count) {
            enter(NORMAL, s);
        }
        break;
    case NORMAL:
        if (s->dropped) {
            fail("Unexpected normal drop");
        } else if (elapsed >= NORMAL_MS) {
            enter(PAUSE, s);
        } else {
            upload(s, 20U, false);
        }
        break;
    case PAUSE:
        if (s->ack_count != test.base.ack_count || s->dropped) {
            fail("ACK or overwrite during pause");
        } else if (elapsed >= PAUSE_MS) {
            if (s->write_count == test.base.write_count) {
                fail("No samples during pause");
                break;
            }
            char line[128];
            snprintf(line, sizeof line, "Pause=%" PRIu64 "ms Added=%" PRIu64
                     " Count=%zu", elapsed, s->write_count - test.base.write_count, s->count);
            Platform_LogInfo("TEST_CHECK", line);
            enter(RECOVERY, s);
        }
        break;
    case RECOVERY:
    case FINAL_DRAIN:
        drain(s);
        break;
    case OVERFLOW:
        overflow(s);
        break;
    case DONE:
        upload(s, 20U, false);
        break;
    case FAILED:
        break;
    }
}

static void MockUploadTestTask(void *arg)
{
    (void)arg;
    Platform_LogCurrentTaskInfo();
    OfflineCacheStats_t s = {0};
    enter(WAIT_DATA, &s);
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        Phase prev = test.phase;
        if (test.phase != FAILED && read_stats(&s)) {
            if (Platform_GetUptimeMs() - test.last_log >= 1000U) {
                report("CACHE_TEST", &s);
            }
            step(&s);
        }
        if (prev != test.phase) {
            wake = xTaskGetTickCount();
            continue;
        }
        unsigned period_ms = 10U;
        if (test.phase == NORMAL || test.phase == DONE) {
            period_ms = 100U;
        } else if (test.phase == RECOVERY || test.phase == FINAL_DRAIN) {
            period_ms = 20U;
        } else if (test.phase == FAILED) {
            period_ms = 1000U;
        }
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(period_ms));
    }
}

ProjectError_t Service_MockUpload_Start(void)
{
    if (handle != NULL) {
        return PROJECT_ERR_BUSY;
    }
    if (xTaskCreatePinnedToCore(MockUploadTestTask, "MockUploadTest",
                                4096U, NULL, 5U, &handle, 0) != pdPASS) {
        handle = NULL;
        Platform_LogInfo("APP", "MockUploadTest creation failed");
        return PROJECT_ERR_UNAVAILABLE;
    }
    Platform_LogInfo("APP", "MockUploadTest created");
    return PROJECT_OK;
}
