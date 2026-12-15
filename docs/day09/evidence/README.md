# Day09 CAN 实测记录

2026-12-15，ESP32-S3 与 PCAN 模拟节点，500 kbit/s。按串口日志文件名末尾的时分秒索引。

| 日志 | 用途与结果 |
|---|---|
| 193045 | 修改前的配置服务测试。Seq 2 错序、3 重复、4 重试两次成功、5 超时后迟到、6 持续无应答、7 正常成功。 |
| 193637 | 修复前缺少恢复查询，未能退出 RECOVERING。 |
| 195046 | 验证采样恢复，仍缺少四项查询。 |
| 195352 | 网关收帧为零，无效测试，保留排障记录。 |
| 195857 | 修复后的 states 实测通过。日志为运行中快照，覆盖完整测试和退出后的离线过程。 |

## 最终实测

恢复耗时 105 ms。Seq 2～5 依次确认采样周期 10 ms、上报周期 10 ms、三角波和采集开启。8 条请求全部首次成功。

用户提供的 PCAN 输出摘要

    Samples=1950 Skipped=0 HB=17 Requests=8 Responses=8 Pending=0

网关接收 1975 帧，含 1950 个样本、17 条心跳和 8 条配置应答。暂停上报 500 ms 对应一次 50 帧缺口。BusError、RX_Missed、RX_Overrun、TX_Failed 和缓存丢弃均为零。

最终实测使用测试固件。关闭测试开关后的板端运行尚未验证。异常应答记录来自前一版固件，未在最终固件上重复全部异常场景。

## 最终串口日志摘录

    [0;32mI (4694) NODE: [3982 ms] UNKNOWN -> ONLINE Reason=FirstHeartbeat Time=3982ms[0m
    [0;32mI (4720) CONFIG: [4009 ms] SUCCESS Node=1 Seq=1 Param=0x02 Result=0x00 Effective=10 Retry=0[0m
    [0;32mI (6215) NODE: [5503 ms] ONLINE -> STALE Reason=SampleTimeout Time=5503ms[0m
    [0;32mI (6695) NODE: [5983 ms] STALE -> ONLINE Reason=SampleRecovered Time=5983ms[0m
    [0;32mI (9695) NODE: [8983 ms] ONLINE -> OFFLINE Reason=HeartbeatTimeout Time=8983ms[0m
    [0;32mI (10695) NODE: [9983 ms] OFFLINE -> RECOVERING Reason=HeartbeatRecovered Time=9983ms[0m
    [0;32mI (10720) CONFIG: [10008 ms] SUCCESS Node=1 Seq=2 Param=0x81 Result=0x00 Effective=10 Retry=0[0m
    [0;32mI (10743) CONFIG: [10031 ms] SUCCESS Node=1 Seq=3 Param=0x82 Result=0x00 Effective=10 Retry=0[0m
    [0;32mI (10767) CONFIG: [10056 ms] SUCCESS Node=1 Seq=4 Param=0x83 Result=0x00 Effective=0 Retry=0[0m
    [0;32mI (10790) CONFIG: [10078 ms] SUCCESS Node=1 Seq=5 Param=0x84 Result=0x00 Effective=1 Retry=0[0m
    [0;32mI (10800) NODE: [10088 ms] RECOVERING -> ONLINE Reason=RecoveryComplete Time=10088ms[0m
    [0;32mI (10800) DATA: [10089 ms] Config applied Version=6 Sample=10ms Report=10ms Source=0 Sampling=1[0m
    [0;32mI (10827) CONFIG: [10115 ms] SUCCESS Node=1 Seq=6 Param=0x02 Result=0x00 Effective=10 Retry=0[0m
    [0;32mI (16834) CONFIG: [16123 ms] SUCCESS Node=1 Seq=7 Param=0x02 Result=0x00 Effective=10 Retry=0[0m
    [0;32mI (22839) CONFIG: [22127 ms] SUCCESS Node=1 Seq=8 Param=0x02 Result=0x00 Effective=10 Retry=0[0m
    [0;32mI (24715) NODE: [24003 ms] ONLINE -> STALE Reason=SampleTimeout Time=24003ms[0m
    [0;32mI (26695) NODE: [25983 ms] STALE -> OFFLINE Reason=HeartbeatTimeout Time=25983ms[0m
