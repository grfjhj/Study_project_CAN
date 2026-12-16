# D 组异常应答与超时重试代码及流程

2026-12-16 · 任务 3 · ESP32-S3 与 PCAN 模拟节点 · ELF 哈希前缀 f0afc4180

**D01～D11 的配置处理结果均符合预期。** 11 个独立请求中 9 个成功，D09、D11 按设计超时。额外重试 8 次，共发送 19 帧。实物 STM32 已退出总线，本组验证 S3 的应答处理，不能代替实物节点的采样性能测试。

依据为 [S3 本轮原始日志](../../esp32s3/CAN_GetWay/log.CAN_GetWay.20261216210020.txt)、用户提供的 Python 终端汇总及 [CAN 通信协议 D 组](../CAN通信协议.md)。原始串口文件包含复位前片段，统计从 D 组启动标识开始。没有本轮 PCAN 逐帧抓包，异常帧内容由脚本和接收日志交叉判断。

## 1. 结果与计数

时间单位为毫秒，取 S3 方括号中的本地记录时间。表中起点取首次 TX accepted 日志，终点取最终结果日志。协议示例序号 17 在实测中换成实际序号 1～11。

| 用例 | 序号 | 发送 / 重试 | 首次接受 → 结束 | 终态 | 核验依据 |
|---|---:|---:|---|---|---|
| D01 | 1 | 1 / 0 | 3180 → 3203 | SUCCESS | 正常应答，生效 20 ms |
| D02 | 2 | 1 / 0 | 9189 → 9392 | SUCCESS | 错序 3 被忽略，等待序号 2 |
| D03 | 3 | 1 / 0 | 15203 → 15407 | SUCCESS | 拒绝参数 0x01 |
| D04 | 4 | 1 / 0 | 21208 → 21411 | SUCCESS | Unknown 从 0 增至 1，随后正确应答完成请求 |
| D05 | 5 | 1 / 0 | 27231 → 27427 | SUCCESS | 拒绝查询编号 0x82 |
| D06 | 6 | 1 / 0 | 33241 → 33437 | SUCCESS | 拒绝错误生效值 50 ms |
| D07 | 7 | 1 / 0 | 39240 → 39437 | SUCCESS | 拒绝未定义结果码 0xFF |
| D08 | 8 | 1 / 0 | 45241 → 45257 | SUCCESS | 45257 ms 成功，45356 ms 识别重复应答 |
| D09 | 9 | 4 / 3 | 51251 → 55296 | TIMEOUT | 55395 ms 识别迟到帧，未再次完成 |
| D10 | 10 | 3 / 2 | 57266 → 59494 | SUCCESS | 第二次重试后确认 20 ms |
| D11 | 11 | 4 / 3 | 63273 → 67297 | TIMEOUT | 四轮均无应答，未继续发送 |

Python 端原始汇总

```text
Samples=4525 Skipped=1 HB=90 Requests=11 Responses=17 Pending=0
D01-D11 observed attempts=[1, 1, 1, 1, 1, 1, 1, 1, 4, 3, 4]
```

- Requests 按不同请求内容计数，重试计入 attempts。S3 的 Submit=19 与数组求和一致。CAN_TX_STAT 的 Timeout=0 统计发送接口超时，配置应答超时另看 CONFIG 日志。
- D01 发 1 帧，D02～D07 各发 2 帧，D08 发 2 帧，D09 和 D10 各发 1 帧，D11 没有应答，共 17 帧。S3 的 Config=16，加上 D04 时段的 Unknown=1，合计 17。0x102 在报文分发层被过滤，配置任务无需打印节点不匹配。
- S3 的 4632 帧接收数等于 4525 个有效采样、90 个心跳、16 个配置应答和 1 个未知 ID。最终控制器错误和缓冲区拒绝计数均为 0。

## 2. 沿一次请求读懂函数调用

### S3 发起请求

1. ConfigTask 等待启动延迟和可用节点状态。每隔 6000 ms 尝试提交一条设置上报周期为 20 ms 的请求。恢复查询优先，只有 D 组提交成功才增加测试编号。提交第 11 项后停止产生新测试请求，正式任务继续运行。
2. Service_Config_Submit 校验输入并占用单请求入口。Config_StartRequest 取出请求、分配序号、编码并保存 current_request_frame。Config_SendCurrentRequest 将帧提交至发送路径。
3. Config_HandleTxResult 收到发送反馈后进入 WAIT_RESPONSE。每轮以驱动接受发送时记录的 tx_time_ms 计时。串口日志打印稍晚，不能用两条打印时间差精确替代驱动计时。

### Python 决定如何应答

1. run 循环读取单调时钟，反复调用 Node.tick 和 Node.receive。tick 在等待应答时仍按时发送心跳和采样。默认虚拟自检不会打开硬件。
2. receive 只接收符合条件的 0x081 标准数据帧。新请求内容推进场景，相同的完整请求增加 attempt。四项恢复查询单独应答，不占用 D 组编号。
3. 内部 schedule 把截止时间、CAN ID、数据和场景写入 pending。tick 到期发送。D02～D07 先在约 20 ms 注入单个错误字段，约 200 ms 时补发正确应答。D08 分别在约 20 和 120 ms 发相同内容。D09～D11 由 attempt 决定是否应答。

### S3 匹配、重试与结束

1. 数据层先按 ID 分发。Config_HandleResponse 依次检查等待状态、节点、序号、参数、接收时间、结果码和生效值。错误分支直接返回，不刷新本轮发送时间。此点由源码核对，200 ms 内补发成功本身不能证明计时未刷新。
2. 合法成功应答会调用 Config_UpdateConfirmed 和 Config_FinishRequest。后者保存最终结果并释放请求入口。D08 第二帧到达时已无在途请求，Config_LogIgnoredResponse 将其归为重复，避免再次应用配置。
3. Config_CheckTimeout 每轮等待 1000 ms，最多重试 3 次。重试复用原始帧，保持序号不变。第四轮仍无有效应答则结束为 TIMEOUT。超时后的迟到帧不会把结果改为成功。

## 3. 三条关键时间线

| 用例 | TX accepted 各轮打印时间（ms） | 最终事件 |
|---|---|---|
| D09 | 51251、52281、53291、54292 | 55296 超时，55395 识别迟到应答，日志相差 99 ms |
| D10 | 57266、58291、59292 | 59494 成功，距第三次接受日志约 202 ms |
| D11 | 63273、64291、65292、66303 | 67297 最终超时，距首次接受日志约 4024 ms |

D09 的模拟端看不到 S3 内部超时事件，因此从收到第四帧起安排 1100 ms 延迟。实测接近协议目标 100 ms。D10 从收到第三帧起延迟 200 ms。以上是实测近似时序，未独立量测每轮驱动时间或同序号请求的逐字节内容。

## 4. 留给任务 4 的节点状态问题

- 运行中出现 10 次 ONLINE → STALE → ONLINE。按状态日志记录时间，最长约 12 ms。最后一次进入 STALE 在 92694 ms，94675 ms 因心跳超时离线，符合脚本结束后停止发送的时序，单独统计。
- 本轮直接从 UNKNOWN 上线，只确认上报周期 20 ms。按协议，未确认采样周期用默认 10 ms，过期阈值应为 60 ms。[service_data.c](../../esp32s3/CAN_GetWay/Service/SRC/service_data.c) 目前等待四项齐全才向节点同步配置，[service_node.c](../../esp32s3/CAN_GetWay/Service/SRC/service_node.c) 启动时用两个 10 ms 默认值计算 30 ms。较短的阈值可能使节点对调度抖动更敏感。需在任务 4 对照实际阈值与相邻接收时间复核，当前日志无法确认每次迁移的原因。
- Gap=4475、DownsampleGap=0。模拟端以 10 ms 生成序号，切换至 20 ms 上报后序号通常加 2。当前分类要求两个周期均已确认。本轮所有发出的采样均被接收，不能把 4475 当成 CAN 丢帧。Skipped=1 表示模拟端错过一个调度时隙。

## 5. 代码原文

以下为实测后工作区源码摘录，依赖原工程。日常关闭 DAY10_CONFIG_FAULT_TEST 即可停用 D 组入口，保留正式校验、应答匹配和超时逻辑。测试模式互斥。此前 A、B 组另见 [双板自动化参数测试](双板自动化参数测试代码与实测讲解.md)。

### 构建选项与互斥检查

```cmake
# Service/CMakeLists.txt

option(DAY08_CACHE_TEST "Run the Day 08 offline cache test" OFF)
option(DAY09_CONFIG_TEST "Submit periodic Day 09 configuration requests" OFF)
option(DAY10_CONFIG_TEST "Run the Day 10 dual-board configuration test" OFF)
option(DAY10_CONFIG_FAULT_TEST "Run the Day 10 configuration response and retry tests" OFF)

# 三种配置测试共用同一请求入口，最多启用一种。
if((DAY09_CONFIG_TEST AND DAY10_CONFIG_TEST) OR
   (DAY09_CONFIG_TEST AND DAY10_CONFIG_FAULT_TEST) OR
   (DAY10_CONFIG_TEST AND DAY10_CONFIG_FAULT_TEST))
    message(FATAL_ERROR
        "Enable at most one of DAY09_CONFIG_TEST, DAY10_CONFIG_TEST and DAY10_CONFIG_FAULT_TEST"
    )
endif()

if(DAY08_CACHE_TEST)
    set(upload_source "SRC/service_mock_upload_test.c")
else()
    set(upload_source "SRC/service_mock_upload.c")
endif()

idf_component_register(
    SRCS
        "SRC/service_can.c"
        "SRC/service_can_buffer.c"
        "SRC/service_data.c"
        "SRC/service_snapshot.c"
        "SRC/service_memory.c"
        "SRC/service_config.c"
        "SRC/service_monitor.c"
        "SRC/service_mock_ui.c"
        "SRC/service_offline_cache.c"
        "SRC/service_node.c"
        "${upload_source}"
    INCLUDE_DIRS "INC"
    REQUIRES common
    PRIV_REQUIRES BSP Platform freertos
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    DAY09_CONFIG_TEST=$<BOOL:${DAY09_CONFIG_TEST}>
    DAY10_CONFIG_TEST=$<BOOL:${DAY10_CONFIG_TEST}>
    DAY10_CONFIG_FAULT_TEST=$<BOOL:${DAY10_CONFIG_FAULT_TEST}>
)
```

### S3 测试宏与 ConfigTask 完整接入

```c
// 调试日志开关
#define CONFIG_PERIODIC_TEST            (DAY09_CONFIG_TEST || DAY10_CONFIG_FAULT_TEST)
#define CONFIG_DEBUG_LOG_ENABLE         (CONFIG_PERIODIC_TEST || DAY10_CONFIG_TEST)

#if CONFIG_DEBUG_LOG_ENABLE
#define CONFIG_TEST_START_DELAY_MS      3000U
#endif

#if CONFIG_PERIODIC_TEST
#define CONFIG_TEST_INTERVAL_MS         6000U
#endif

#if DAY10_CONFIG_FAULT_TEST
#define CONFIG_FAULT_CASE_COUNT         11U
#endif

static void ConfigTask(void *arg)
{
    ConfigRequest_t request = {0};

    ConfigTxResult_t tx_result = {0};

    ConfigResponseRecord_t response_record = {0};

    (void)arg;

    TickType_t wait_ticks =
        pdMS_TO_TICKS(CONFIG_CHECK_PERIOD_MS);

    if (wait_ticks == 0U)
    {
        wait_ticks = 1U;
    }

    Platform_LogCurrentTaskInfo();

#if DAY10_CONFIG_TEST
    ConfigTestContext_t day10_test = {
        .next_time_ms = Platform_GetUptimeMs() + CONFIG_TEST_START_DELAY_MS
    };
    Config_Log("CONFIG_TEST DAY10 enabled Total=%zu", CONFIG_TEST_CASE_COUNT);
#endif

#if CONFIG_PERIODIC_TEST
    const ConfigRequest_t test_request = {
        .node_id = CAN_ID_F103_NODE,
        .parameter_id = CAN_CONFIG_PARAM_REPORT_PERIOD,
#if DAY10_CONFIG_FAULT_TEST
        .value = 20U
#else
        .value = 10U
#endif
    };
    uint64_t next_test_ms = Platform_GetUptimeMs() + CONFIG_TEST_START_DELAY_MS;
#if DAY10_CONFIG_FAULT_TEST
    unsigned int fault_case = 0U;
    Config_Log("DAY10_CONFIG_FAULT_TEST enabled: D01-D11 report=20ms interval=6000ms");
#else
    Config_Log("DAY09_CONFIG_TEST enabled: report=10ms interval=6000ms");
#endif
#endif

    for(;;)
    {
        // 1. 处理节点离线事件
        if (Config_HasInvalidateEvent())
        {
#if DAY10_CONFIG_TEST
            if (day10_test.started && !day10_test.finished)
            {
                ConfigTest_Finish(&day10_test, "NodeOfflineOrRestarted");
            }
#endif
            Config_InvalidateConfirmed();

            // 离线时原有在途配置失去确认基础
            if (config_context.busy)
            {
                Config_FinishRequest(
                    CONFIG_STATE_FAILED,
                    PROJECT_ERR_UNAVAILABLE,
                    NULL
                );
            }
            recovery_query = CAN_CONFIG_QUERY_SAMPLE_PERIOD;
        }
        // 2. 处理 CAN 发送结果
        while (xQueueReceive(
                   tx_result_queue,
                   &tx_result,
                   0U
               ) == pdPASS)
        {
            Config_HandleTxResult(&tx_result);
        }
        // 3. 优先处理已收到的配置应答
        // WAIT_TX 期间暂时保留应答，等待发送反馈
        if (config_context.state != CONFIG_STATE_WAIT_TX)
        {
            for (uint32_t i = 0U;
                 i < CONFIG_RESPONSE_QUEUE_SIZE;
                 i++)
            {
                if (xQueueReceive(
                        response_queue,
                        &response_record,
                        0U
                    ) != pdPASS)
                {
                    break;
                }

                Config_HandleResponse(&response_record);
            }
        }
        // 4. 检查发送超时及应答超时
        uint64_t now_ms = Platform_GetUptimeMs();

        Config_CheckTimeout(now_ms);

        // 心跳恢复后逐项确认，沿用正式请求的互斥、匹配与超时机制。
        NodeSnapshot_t node = {0};
        bool need_snapshot = recovery_query != 0U && !config_context.busy;
#if CONFIG_PERIODIC_TEST
        need_snapshot = need_snapshot || now_ms >= next_test_ms;
#endif
        if (need_snapshot && Service_Node_GetSnapshot(&node) == PROJECT_OK &&
            node.state == NODE_STATE_RECOVERING && recovery_query != 0U &&
            !config_context.busy)
        {
            const ConfigRequest_t query = {
                .node_id = CAN_ID_F103_NODE,
                .parameter_id = recovery_query,
                .value = 0U
            };
            (void)Service_Config_Submit(&query);
        }

#if CONFIG_PERIODIC_TEST
        // 无有效心跳或正在恢复时，不发送周期测试请求。
        if (now_ms >= next_test_ms &&
            (node.state == NODE_STATE_ONLINE || node.state == NODE_STATE_STALE))
        {
            next_test_ms = now_ms + CONFIG_TEST_INTERVAL_MS;
            ProjectError_t ret = Service_Config_Submit(&test_request);
            if (ret != PROJECT_OK)
            {
                Config_Log("Periodic request skipped Error=%d", (int)ret);
            }
#if DAY10_CONFIG_FAULT_TEST
            else
            {
                // 仅计新请求。重试由正式配置服务处理，保持原序号。
                fault_case++;
                Config_Log("CONFIG_FAULT D%02u Seq=%u", fault_case,
                           (unsigned int)next_request_sequence);
                if (fault_case == CONFIG_FAULT_CASE_COUNT)
                {
                    next_test_ms = UINT64_MAX;
                }
            }
#endif
        }
#endif

#if DAY10_CONFIG_TEST
        ConfigTest_Process(&day10_test, now_ms);
#endif

        // 5. 当前没有正在处理的请求
        if (!config_context.busy)
        {
            if (xQueueReceive(
                    request_queue,
                    &request,
                    0U
                ) == pdPASS)
            {
                Config_StartRequest(&request);
            }
        }

        // 6. 等待事件通知或周期检查
        ulTaskNotifyTake(
            pdTRUE,
            wait_ticks
        );
    }
}
```

### 模拟节点与虚拟总线自检

```python
"""F103 模拟节点。默认虚拟自检，--pcan 才访问实物总线。"""
import argparse
import struct
import time

import can

from day08_sample_sender import message


# 10 ms 采样和上报，三角波，采集开启。
QUERY_VALUES = {0x81: 10, 0x82: 10, 0x83: 0, 0x84: 1}
CASES = ("normal", "wrong", "duplicate", "retry", "late", "silent")
# D01～D11 每项预期收到的请求帧数（包含首次发送）。
FAULT_ATTEMPTS = (1, 1, 1, 1, 1, 1, 1, 1, 4, 3, 4)
REQUEST = struct.Struct("<HBH")
RESPONSE = struct.Struct("<HBBH")


def frame(can_id, data):
    return can.Message(arbitration_id=can_id, is_extended_id=False,
                       data=data, check=True)


class Node:
    def __init__(self, bus, scenario):
        self.bus = bus
        self.scenario = scenario
        self.case = scenario
        self.last_request = None
        self.requests = self.attempt = self.settings = 0
        self.next_sample = self.next_heartbeat = 0
        self.skipped = self.samples = self.heartbeats = self.responses = 0
        self.pending = []
        self.report_ms = 10
        self.fault_attempts = []

    def receive(self, msg, now):
        if (msg.arbitration_id != 0x081 or msg.is_extended_id or msg.is_fd
                or msg.is_remote_frame or msg.is_error_frame
                or msg.dlc != 5 or len(msg.data) != 5):
            return
        seq, param, value = REQUEST.unpack(msg.data)
        query = param in QUERY_VALUES
        target = 20 if self.scenario == "fault" else 10
        if not query and (param, value) != (2, target):
            print(f"{now}ms ignore unsupported request {msg.data.hex(' ')}", flush=True)
            return
        if msg.data != self.last_request:
            self.last_request = bytes(msg.data)
            if query:
                self.case = "query"
            elif self.scenario == "fault":
                if self.settings >= len(FAULT_ATTEMPTS):
                    raise ValueError("收到超出 D11 的请求，请检查网关是否重新启动")
                self.settings += 1
                self.case = f"D{self.settings:02d}"
                self.fault_attempts.append(0)
                self.report_ms = value
            else:
                self.case = (CASES[self.settings % len(CASES)]
                             if self.scenario == "cycle" else self.scenario)
                self.settings += 1
            self.requests += 1
            self.attempt = 0
        self.attempt += 1
        print(f"{now}ms RX 081 {msg.data.hex(' ')} case={self.case} "
              f"seq={seq} attempt={self.attempt}", flush=True)

        # 用截止时间安排应答，等待期间仍可收请求、发心跳和采样。
        effective = self.report_ms if param == 0x82 else QUERY_VALUES.get(param, value)

        def schedule(delay, reply_seq=seq, *, can_id=0x101, parameter=param,
                     result=0, applied=effective):
            payload = RESPONSE.pack(reply_seq, parameter, result, applied)
            self.pending.append((now + delay, can_id, payload, self.case))

        if query:
            schedule(20, result=2 if value != 0 else 0)
        elif self.scenario == "fault":
            self.fault_attempts[-1] += 1
            if self.case == "D09":
                # PCAN 以第四帧到达为基准，实测需对照 S3 的最终 TIMEOUT 时间。
                if self.attempt == 4:
                    schedule(1100)
            elif self.case == "D10":
                if self.attempt == 3:
                    schedule(200)
            elif self.case == "D11":
                return
            elif self.attempt == 1:
                if self.case == "D01":
                    schedule(20)
                elif self.case == "D08":
                    schedule(20)
                    schedule(120)
                else:
                    # 每项仅破坏一个字段，再在同一应答窗口内注入正确应答。
                    if self.case == "D02":
                        schedule(20, (seq + 1) & 0xFFFF)
                    elif self.case == "D03":
                        schedule(20, parameter=1)
                    elif self.case == "D04":
                        schedule(20, can_id=0x102)
                    elif self.case == "D05":
                        schedule(20, parameter=0x82)
                    elif self.case == "D06":
                        schedule(20, applied=50)
                    elif self.case == "D07":
                        schedule(20, result=0xFF)
                    schedule(200)
        elif self.case == "wrong":
            schedule(20, (seq + 1) & 0xFFFF)
            schedule(200)
        elif self.case == "duplicate":
            schedule(20)
            schedule(120)
        elif self.case == "retry":
            if self.attempt == 3:
                schedule(200)
        elif self.case == "late":
            # 第四次发送后再等 1.3 s，留出调度余量。
            if self.attempt == 4:
                schedule(1300)
        elif self.case != "silent":
            schedule(20)

    def tick(self, now):
        if now >= self.next_sample:
            index = now // 10
            missed = (now - self.next_sample) // self.report_ms
            self.skipped += missed
            self.next_sample += (missed + 1) * self.report_ms
            # 只暂停上报，模拟样本丢失，序号和运行时间继续推进。
            if self.scenario != "states" or not 1500 <= now < 2000:
                self.bus.send(message(index), timeout=0.05)
                self.samples += 1
        if now >= self.next_heartbeat:
            self.next_heartbeat = (now // 1000 + 1) * 1000
            if self.scenario != "states" or not 3000 <= now < 6000:
                self.bus.send(frame(0x181, struct.pack("<IB", now & 0xFFFFFFFF, 1)),
                              timeout=0.05)
                self.heartbeats += 1
                print(f"{now}ms TX 181 heartbeat", flush=True)
        for item in self.pending[:]:
            due, can_id, payload, case = item
            if now >= due:
                self.bus.send(frame(can_id, payload), timeout=0.05)
                self.pending.remove(item)
                self.responses += 1
                print(f"{now}ms TX {can_id:03X} {payload.hex(' ')} case={case} due={due}ms", flush=True)


def run(bus, scenario, duration):
    node = Node(bus, scenario)
    start = time.perf_counter_ns()
    try:
        while True:
            now = (time.perf_counter_ns() - start) // 1_000_000
            if now >= duration * 1000:
                break
            node.tick(now)
            # 使用高分辨率计时，避免低分辨率时钟跳过 10 ms 时隙。
            msg = bus.recv(timeout=0)
            if msg is None:
                time.sleep(0.001)
            else:
                node.receive(msg, (time.perf_counter_ns() - start) // 1_000_000)
    finally:
        print(f"Samples={node.samples} Skipped={node.skipped} HB={node.heartbeats} "
              f"Requests={node.requests} Responses={node.responses} Pending={len(node.pending)}")
    if scenario == "fault":
        print(f"D01-D11 observed attempts={node.fault_attempts}")
        if tuple(node.fault_attempts) != FAULT_ATTEMPTS or node.pending:
            raise SystemExit("D组请求次数或待发帧异常，请核对抓包与 S3 日志。")
    if not node.requests and scenario != "states":
        raise SystemExit("未收到测试请求，请检查 S3 测试开关、启动时间和 CAN 连接。")


def dry_run():
    """两个虚拟端点按模拟毫秒时间推进，校验模拟节点的输出。"""
    options = dict(interface="virtual", channel="day09", ignore_config=True)
    with can.Bus(**options) as bus, can.Bus(**options) as gateway:
        for scenario in ("cycle", "states", "fault"):
            node = Node(bus, scenario)
            replies, beats, samples = [], [], []
            expected = []
            requests = {}
            if scenario == "cycle":
                for i, case in enumerate(CASES):
                    seq = (65534 + i) & 0xFFFF
                    start = i * 6000
                    attempts = {"retry": 3, "late": 4, "silent": 4}.get(case, 1)
                    for n in range(attempts):
                        requests[start + n * 1000] = (seq, 2, 10)
                expected = [(20, 65534), (6020, 0), (6200, 65535),
                            (12020, 0), (12120, 0), (20200, 1), (28300, 2)]
                expected = [(t, (seq, 2, 0, 10)) for t, seq in expected]
            elif scenario == "fault":
                # 首个请求使用协议示例序号 17。重试使用同一完整请求。
                for i, count in enumerate(FAULT_ATTEMPTS):
                    for attempt in range(count):
                        requests[i * 6000 + attempt * 1000] = (17 + i, 2, 20)
                expected = [
                    (20, 0x101, (17, 2, 0, 20)),
                    (6020, 0x101, (19, 2, 0, 20)),
                    (12020, 0x101, (19, 1, 0, 20)),
                    (18020, 0x102, (20, 2, 0, 20)),
                    (24020, 0x101, (21, 0x82, 0, 20)),
                    (30020, 0x101, (22, 2, 0, 50)),
                    (36020, 0x101, (23, 2, 0xFF, 20)),
                    (42020, 0x101, (24, 2, 0, 20)),
                    (42120, 0x101, (24, 2, 0, 20)),
                    (52100, 0x101, (25, 2, 0, 20)),
                    (56200, 0x101, (26, 2, 0, 20)),
                ]
                expected.extend((i * 6000 + 200, 0x101, (17 + i, 2, 0, 20))
                                for i in range(1, 7))
                expected.sort()
            else:
                for i, effective in enumerate((10, 10, 0, 1)):
                    t = 6010 + 40 * i
                    requests[t] = (i + 1, 0x81 + i, 0)
                    expected.append((t + 20, (i + 1, 0x81 + i, 0, effective)))
                requests[6200] = (5, 0x84, 1)
                expected.append((6220, (5, 0x84, 2, 1)))
            end = {"cycle": 36000, "states": 8000, "fault": 66000}[scenario]
            for now in range(0, end, 10):
                if now in requests:
                    gateway.send(frame(0x081, REQUEST.pack(*requests[now])))
                    node.receive(bus.recv(timeout=0.05), now)
                node.tick(now)
                while (msg := gateway.recv(timeout=0)) is not None:
                    if msg.is_extended_id or msg.is_fd:
                        raise ValueError("Expected classic standard frame")
                    if scenario == "fault" and msg.arbitration_id in (0x101, 0x102):
                        replies.append((now, msg.arbitration_id, RESPONSE.unpack(msg.data)))
                    elif msg.arbitration_id == 0x101:
                        replies.append((now, RESPONSE.unpack(msg.data)))
                    elif msg.arbitration_id == 0x181:
                        beats.append(struct.unpack("<IB", msg.data))
                    elif msg.arbitration_id == 0x201:
                        seq, value, uptime = struct.unpack("<HHI", msg.data)
                        if seq != now // 10 or value > 4095 or uptime != now:
                            raise ValueError(f"Invalid sample at {now}ms")
                        samples.append(now)
                    else:
                        raise ValueError("Unexpected CAN ID")
            if replies != expected or node.pending:
                raise ValueError(f"Unexpected replies: {replies}")
            if scenario == "fault" and tuple(node.fault_attempts) != FAULT_ATTEMPTS:
                raise ValueError("D01-D11 attempt counts mismatch")
            if beats != [(t, 1) for t in range(0, end, 1000)
                         if scenario != "states" or not 3000 <= t < 6000]:
                raise ValueError("Heartbeat timing mismatch")
            if samples != [t for t in range(0, end, 20 if scenario == "fault" else 10)
                           if scenario != "states" or not 1500 <= t < 2000]:
                raise ValueError("Sample timing mismatch")
            print(f"PASS {scenario}: samples={len(samples)} HB={len(beats)} replies={len(replies)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--dry-run", action="store_true", help="虚拟总线自检（默认）")
    mode.add_argument("--pcan", action="store_true", help="连接 PCAN 并发送模拟帧")
    parser.add_argument("--channel", default="PCAN_USBBUS1")
    parser.add_argument("--scenario", choices=("cycle", "states", "fault") + CASES, default="cycle",
                        help="cycle 轮换六种应答，states 注入采样和心跳中断，fault 执行 D01～D11")
    parser.add_argument("--duration", type=int, help="实物模式运行秒数，fault 默认 90，其余 45")
    args = parser.parse_args()
    if args.duration is None:
        args.duration = 90 if args.scenario == "fault" else 45
    if args.duration <= 0:
        parser.error("--duration must be positive")
    if args.pcan:
        with can.Bus(interface="pcan", channel=args.channel, bitrate=500_000,
                     ignore_config=True) as bus:
            run(bus, args.scenario, args.duration)
    else:
        dry_run()
```

### 正式服务的请求、应答及重试函数

```c
static void Config_FinishRequest(
    ConfigState_t final_state,
    ProjectError_t error_code,
    const ConfigResponseRecord_t *record
)
{
    ConfigResult_t result = {0};

    // 保存请求基本信息
    result.valid = true;

    result.node_id =
        config_context.request.node_id;

    result.request_sequence =
        config_context.request_sequence;

    result.parameter_id =
        config_context.request.parameter_id;

    result.requested_value =
        config_context.request.value;

    result.retry_count =
        config_context.retry_count;

    result.state = final_state;

    result.error_code = error_code;

    result.complete_time_ms = Platform_GetUptimeMs();

    // 如果存在有效匹配应答，保存节点返回结果
    if (record != NULL)
    {
        result.response_valid = true;

        result.result_code =
            record->response.result_code;

        result.effective_value =
            record->response.effective_period_ms;
    }

    // 更新运行上下文
    config_context.state = final_state;

    config_context.busy = false;

    config_context.last_result = result;

    // 失败即结束本轮，不能用新序号绕过重试上限。
    if (recovery_query != 0U && result.parameter_id == recovery_query)
    {
        if (final_state != CONFIG_STATE_SUCCESS ||
            recovery_query == CAN_CONFIG_QUERY_ENABLED)
        {
            recovery_query = 0U;
        }
        else
        {
            recovery_query++;
        }
    }

    // 同时发布结果并释放请求入口
    if (xSemaphoreTake(config_mutex, portMAX_DELAY)
        == pdTRUE)
    {
        config_snapshot = config_context;

        request_reserved = false;

        xSemaphoreGive(config_mutex);
    }

    // 在互斥锁外输出日志
    if (result.response_valid)
    {
        Config_Log(
            "%s Node=%u Seq=%u Param=0x%02X"
            " Result=0x%02X Effective=%u Retry=%u",
            Service_Config_StateToString(final_state),
            (unsigned int)result.node_id,
            (unsigned int)result.request_sequence,
            (unsigned int)result.parameter_id,
            (unsigned int)result.result_code,
            (unsigned int)result.effective_value,
            (unsigned int)result.retry_count
        );
    }
    else
    {
        Config_Log(
            "%s Node=%u Seq=%u Param=0x%02X"
            " Error=%d Retry=%u",
            Service_Config_StateToString(final_state),
            (unsigned int)result.node_id,
            (unsigned int)result.request_sequence,
            (unsigned int)result.parameter_id,
            (int)result.error_code,
            (unsigned int)result.retry_count
        );
    }
}

//配置请求发送
static void Config_SendCurrentRequest(void)
{
    // 保存本次提交时间
    tx_wait_start_ms = Platform_GetUptimeMs();

    // 进入等待发送结果状态
    config_context.state = CONFIG_STATE_WAIT_TX;

    Config_PublishSnapshot();

    // 提交已经编码完成的请求帧
    ProjectError_t ret = Service_CAN_PushTx(
        &current_request_frame
    );

    // TX 环形缓冲区提交失败
    if (ret != PROJECT_OK)
    {
        Config_Log(
            "TX enqueue failed Seq=%u Error=%d",
            (unsigned int)config_context.request_sequence,
            (int)ret
        );

        Config_FinishRequest(
            CONFIG_STATE_FAILED,
            ret,
            NULL
        );

        return;
    }

    Config_Log(
        "Submit Node=%u Seq=%u Param=0x%02X"
        " Value=%u Retry=%u",
        (unsigned int)config_context.request.node_id,
        (unsigned int)config_context.request_sequence,
        (unsigned int)config_context.request.parameter_id,
        (unsigned int)config_context.request.value,
        (unsigned int)config_context.retry_count
    );
}


//新请求处理
static void Config_StartRequest(const ConfigRequest_t *request)
{
    CanConfigRequest_t protocol_request = {0};

    // 1. 保存当前请求内容
    config_context.request = *request;

    config_context.busy = true;

    config_context.state = CONFIG_STATE_WAIT_TX;

    // 2. 分配 16 位请求序号
    config_context.request_sequence =
        next_request_sequence;

    // uint16_t 自然回绕
    next_request_sequence++;

    // 3. 清除本次请求的重试记录
    config_context.retry_count = 0U;

    // 4. 保存首次提交时间
    config_context.submit_time_ms =
        Platform_GetUptimeMs();

    config_context.last_tx_time_ms = 0U;

    // 5. 构造公共协议请求结构
    protocol_request.request_sequence =
        config_context.request_sequence;

    protocol_request.parameter_id =
        request->parameter_id;

    protocol_request.period_ms =
        request->value;

    // 6. 编码配置请求
    ProjectError_t ret =
        can_protocol_encode_config_request(
            &protocol_request,
            &current_request_frame
        );

    if (ret != PROJECT_OK)
    {
        Config_FinishRequest(
            CONFIG_STATE_FAILED,
            ret,
            NULL
        );

        return;
    }

    // 7. 发送首次请求
    Config_SendCurrentRequest();

}

//发送结果处理
static void Config_HandleTxResult(const ConfigTxResult_t *result)
{
    // 当前没有等待发送结果的请求
    if (config_context.state != CONFIG_STATE_WAIT_TX)
    {
        CONFIG_DEBUG_LOG(
            "Unexpected TX result Seq=%u",
            (unsigned int)result->request_sequence
        );

        return;
    }
    // 校验节点号、请求序号及参数编号
    if (result->node_id !=
            config_context.request.node_id ||
        result->request_sequence !=
            config_context.request_sequence ||
        result->parameter_id !=
            config_context.request.parameter_id)
    {
        CONFIG_DEBUG_LOG(
            "TX result mismatch Seq=%u",
            (unsigned int)result->request_sequence
        );

        return;
    }

    // 拒绝早于本轮提交时间的旧发送反馈
    if (result->tx_time_ms < tx_wait_start_ms)
    {
        return;
    }
    // 发送接口提交失败
    if (result->result != PROJECT_OK)
    {
        Config_FinishRequest(
            CONFIG_STATE_FAILED,
            result->result,
            NULL
        );

        return;
    }

    // 保存发送接口提交成功时间
    config_context.last_tx_time_ms =
        result->tx_time_ms;

    // 进入等待应答状态
    config_context.state =
        CONFIG_STATE_WAIT_RESPONSE;

    Config_PublishSnapshot();

    Config_Log(
        "TX accepted Seq=%u Retry=%u",
        (unsigned int)config_context.request_sequence,
        (unsigned int)config_context.retry_count
    );
}

//历史应答判断
static bool Config_IsLastResultResponse(const ConfigResponseRecord_t *record)
{
    const ConfigResult_t *last =
        &config_context.last_result;

    if (!last->valid)
    {
        return false;
    }

    return record->node_id == last->node_id &&
           record->response.request_sequence ==
               last->request_sequence &&
           record->response.parameter_id ==
               last->parameter_id;
}

//处理重复或迟到应答
static void Config_LogIgnoredResponse(const ConfigResponseRecord_t *record)
{
    if (Config_IsLastResultResponse(record))
    {
        if (config_context.last_result.response_valid)
        {
            CONFIG_DEBUG_LOG(
                "Duplicate response Seq=%u",
                (unsigned int)
                    record->response.request_sequence
            );
        }
        else
        {
            CONFIG_DEBUG_LOG(
                "Late response Seq=%u",
                (unsigned int)
                    record->response.request_sequence
            );
        }
    }
    else
    {
        CONFIG_DEBUG_LOG(
            "Unmatched response Seq=%u",
            (unsigned int)
                record->response.request_sequence
        );
    }
}


// 查询的请求值固定为零，应答按参数范围校验。
static bool Config_IsValidEffectiveValue(const CanConfigResponse_t *response)
{
    uint16_t value = response->effective_period_ms;
    switch (response->parameter_id)
    {
        case CAN_CONFIG_QUERY_SAMPLE_PERIOD:
            return value >= 1U && value <= 1000U;
        case CAN_CONFIG_QUERY_REPORT_PERIOD:
            return value >= 1U && value <= 10000U;
        case CAN_CONFIG_QUERY_SOURCE:
            return value <= 4U;
        case CAN_CONFIG_QUERY_ENABLED:
            return value <= 1U;
        default:
            return value == config_context.request.value;
    }
}

//配置应答处理
static void Config_HandleResponse(const ConfigResponseRecord_t *record)
{
     const CanConfigResponse_t *response =
        &record->response;

    // 1. 当前没有等待应答的请求
    if (config_context.state !=
        CONFIG_STATE_WAIT_RESPONSE)
    {
        Config_LogIgnoredResponse(record);

        return;
    }

    // 2. 匹配节点号
    if (record->node_id !=
        config_context.request.node_id)
    {
        CONFIG_DEBUG_LOG(
            "Node mismatch Expected=%u Received=%u",
            (unsigned int)config_context.request.node_id,
            (unsigned int)record->node_id
        );

        return;
    }

    // 3. 匹配请求序号
    if (response->request_sequence !=
        config_context.request_sequence)
    {
        Config_LogIgnoredResponse(record);

        return;
    }

    // 4. 匹配参数编号
    if (response->parameter_id !=
        config_context.request.parameter_id)
    {
        CONFIG_DEBUG_LOG(
            "Parameter mismatch Expected=0x%02X"
            " Received=0x%02X",
            (unsigned int)
                config_context.request.parameter_id,
            (unsigned int)
                response->parameter_id
        );

        return;
    }

    // 5. 拒绝早于本轮发送时间的应答
    if (record->rx_time_ms <
        config_context.last_tx_time_ms)
    {
        CONFIG_DEBUG_LOG(
            "Old response Seq=%u",
            (unsigned int)response->request_sequence
        );

        return;
    }

    // 6. 判断应答是否超出有效等待窗口
    uint64_t elapsed_ms =
        record->rx_time_ms -
        config_context.last_tx_time_ms;

    if (elapsed_ms >= CONFIG_RESPONSE_TIMEOUT_MS)
    {
        CONFIG_DEBUG_LOG(
            "Late response Seq=%u Age=%" PRIu64 "ms",
            (unsigned int)response->request_sequence,
            elapsed_ms
        );

        return;
    }

    // 7. 检查节点返回的协议结果码
    switch (response->result_code)
    {
        case CAN_CONFIG_RESULT_OK:

            if (!Config_IsValidEffectiveValue(response))
            {
                Config_Log(
                    "Invalid effective value"
                    " Seq=%u Param=0x%02X Received=%u",
                    (unsigned int)
                        response->request_sequence,
                    (unsigned int)
                        config_context.request.parameter_id,
                    (unsigned int)
                        response->effective_period_ms
                );

                return;
            }

            // 更新已确认配置
            Config_UpdateConfirmed(response);

            // 结束本次请求
            Config_FinishRequest(
                CONFIG_STATE_SUCCESS,
                PROJECT_OK,
                record
            );

            break;

        case CAN_CONFIG_RESULT_UNKNOWN_PARAM:

            // 未知参数应答的生效值应为 0
            if (response->effective_period_ms != 0U)
            {
                CONFIG_DEBUG_LOG(
                    "Invalid unknown-param response"
                );

                return;
            }

            Config_FinishRequest(
                CONFIG_STATE_FAILED,
                PROJECT_OK,
                record
            );

            break;

        case CAN_CONFIG_RESULT_UNAVAILABLE:
        case CAN_CONFIG_RESULT_PERIOD_RANGE:

            // 明确拒绝配置，不进行超时重试
            Config_FinishRequest(
                CONFIG_STATE_FAILED,
                PROJECT_OK,
                record
            );

            break;

        default:

            // 未定义结果码不能完成当前请求
            Config_Log(
                "Invalid result code Seq=%u Code=0x%02X",
                (unsigned int)
                    response->request_sequence,
                (unsigned int)
                    response->result_code
            );

            break;
    }
}

//超时与重试处理
static void Config_CheckTimeout(uint64_t now_ms)
{
    // 当前没有在途请求
    if (!config_context.busy)
    {
        return;
    }
    // 1. 等待 CAN 发送结果超时
    if (config_context.state == CONFIG_STATE_WAIT_TX)
    {
        if (now_ms >= tx_wait_start_ms &&
            now_ms - tx_wait_start_ms >=
                CONFIG_TX_WAIT_TIMEOUT_MS)
        {
            Config_Log(
                "TX feedback timeout Seq=%u",
                (unsigned int)
                    config_context.request_sequence
            );

            Config_FinishRequest(
                CONFIG_STATE_FAILED,
                PROJECT_ERR_TIMEOUT,
                NULL
            );
        }

        return;
    }

    // 2. 当前未处于等待应答状态
    if (config_context.state !=
        CONFIG_STATE_WAIT_RESPONSE)
    {
        return;
    }

    // 3. 防止时间差下溢
    if (now_ms < config_context.last_tx_time_ms)
    {
        return;
    }

    uint64_t elapsed_ms =
        now_ms - config_context.last_tx_time_ms;

    // 4. 尚未达到应答超时时间
    if (elapsed_ms < CONFIG_RESPONSE_TIMEOUT_MS)
    {
        return;
    }

    // 5. 尚未耗尽重试次数
    if (config_context.retry_count <
        CONFIG_MAX_RETRY_COUNT)
    {
        config_context.retry_count++;

        Config_Log(
            "Response timeout Seq=%u Retry=%u/%u",
            (unsigned int)
                config_context.request_sequence,
            (unsigned int)
                config_context.retry_count,
            (unsigned int)
                CONFIG_MAX_RETRY_COUNT
        );

        // 复用原始请求帧，保持请求序号不变
        Config_SendCurrentRequest();

        return;
    }

    // 6. 重试次数已经耗尽
    Config_FinishRequest(
        CONFIG_STATE_TIMEOUT,
        PROJECT_ERR_TIMEOUT,
        NULL
    );
}
```
