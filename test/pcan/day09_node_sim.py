"""F103 模拟节点。默认虚拟自检，--pcan 才访问实物总线。"""
import argparse
import struct
import time

import can

from day08_sample_sender import message


# 10 ms 采样和上报，三角波，采集开启。
QUERY_VALUES = {0x81: 10, 0x82: 10, 0x83: 0, 0x84: 1}
CASES = ("normal", "wrong", "duplicate", "retry", "late", "silent")
TOUCH_CASES = ("reject", "delay")
DELAY_MS = 800  # 单轮超时 1000 ms，四项连续查询留出约 3.2 s 切页时间。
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
        target = 20 if self.scenario == "fault" or self.scenario in TOUCH_CASES else 10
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
                if self.scenario == "delay":
                    self.report_ms = value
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
            delay = DELAY_MS if self.scenario == "delay" else 20
            schedule(delay, result=2 if value != 0 else 0)
        elif self.scenario == "reject":
            # 仅拒绝上报周期设置，返回原生效值，查询仍正常响应。
            schedule(200, result=0x03, applied=self.report_ms)
        elif self.scenario == "delay":
            schedule(DELAY_MS)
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
        for scenario in ("cycle", "states", "fault") + TOUCH_CASES:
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
            elif scenario in TOUCH_CASES:
                # 先查询四项，再改上报周期并回读，覆盖序号回绕。
                delayed = scenario == "delay"
                for i, effective in enumerate((10, 10, 0, 1)):
                    start = i * 900
                    seq = 65532 + i
                    requests[start] = (seq, 0x81 + i, 0)
                    expected.append((start + (800 if delayed else 20),
                                     (seq, 0x81 + i, 0, effective)))
                requests[3600] = (0, 2, 20)
                requests[4500] = (1, 0x82, 0)
                if delayed:
                    expected.extend([(4400, (0, 2, 0, 20)), (5300, (1, 0x82, 0, 20))])
                else:
                    expected.extend([(3800, (0, 2, 3, 10)), (4520, (1, 0x82, 0, 10))])
            else:
                for i, effective in enumerate((10, 10, 0, 1)):
                    t = 6010 + 40 * i
                    requests[t] = (i + 1, 0x81 + i, 0)
                    expected.append((t + 20, (i + 1, 0x81 + i, 0, effective)))
                requests[6200] = (5, 0x84, 1)
                expected.append((6220, (5, 0x84, 2, 1)))
            end = {"cycle": 36000, "states": 8000, "fault": 66000,
                   "reject": 6000, "delay": 6000}[scenario]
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
            expected_samples = [t for t in range(0, end, 20 if scenario == "fault" else 10)
                                if scenario != "states" or not 1500 <= t < 2000]
            if scenario == "delay":
                expected_samples = list(range(0, 3600, 10)) + list(range(3600, end, 20))
            if samples != expected_samples:
                raise ValueError("Sample timing mismatch")
            print(f"PASS {scenario}: samples={len(samples)} HB={len(beats)} replies={len(replies)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--dry-run", action="store_true", help="虚拟总线自检（默认）")
    mode.add_argument("--pcan", action="store_true", help="连接 PCAN 并发送模拟帧")
    parser.add_argument("--channel", default="PCAN_USBBUS1")
    parser.add_argument("--scenario", choices=("cycle", "states", "fault") + CASES + TOUCH_CASES,
                        default="cycle",
                        help="cycle 轮换六种应答，states 注入采样和心跳中断，fault 执行 D01～D11，"
                             "reject 拒绝设置上报周期 20 ms，delay 延迟 800 ms 应答查询和上报周期 20 ms 设置")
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
