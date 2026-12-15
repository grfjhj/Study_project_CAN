"""Day 09 F103 模拟节点。默认虚拟自检，--pcan 才访问实物总线。"""
import argparse
import struct
import time

import can

from day08_sample_sender import message


# 10 ms 采样和上报，三角波，采集开启。
QUERY_VALUES = {0x81: 10, 0x82: 10, 0x83: 0, 0x84: 1}
CASES = ("normal", "wrong", "duplicate", "retry", "late", "silent")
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

    def receive(self, msg, now):
        if (msg.arbitration_id != 0x081 or msg.is_extended_id or msg.is_fd
                or msg.is_remote_frame or msg.is_error_frame
                or msg.dlc != 5 or len(msg.data) != 5):
            return
        seq, param, value = REQUEST.unpack(msg.data)
        query = param in QUERY_VALUES
        if not query and (param, value) != (2, 10):
            print(f"{now}ms ignore unsupported request {msg.data.hex(' ')}", flush=True)
            return
        if msg.data != self.last_request:
            self.last_request = bytes(msg.data)
            if query:
                self.case = "query"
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
        def schedule(delay, reply_seq=seq):
            result = 2 if query and value != 0 else 0
            payload = RESPONSE.pack(reply_seq, param, result, QUERY_VALUES.get(param, value))
            self.pending.append((now + delay, payload))

        if self.case == "wrong":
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
            self.skipped += index - self.next_sample // 10
            self.next_sample = (index + 1) * 10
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
        for due, payload in self.pending[:]:
            if now >= due:
                self.bus.send(frame(0x101, payload), timeout=0.05)
                self.pending.remove((due, payload))
                self.responses += 1
                print(f"{now}ms TX 101 {payload.hex(' ')}", flush=True)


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
    if not node.requests and scenario != "states":
        raise SystemExit("未收到测试请求，请检查 S3 测试开关、启动时间和 CAN 连接。")


def dry_run():
    """两个虚拟端点按模拟毫秒时间推进，校验模拟节点的输出。"""
    options = dict(interface="virtual", channel="day09", ignore_config=True)
    with can.Bus(**options) as bus, can.Bus(**options) as gateway:
        for scenario in ("cycle", "states"):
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
            else:
                for i, effective in enumerate((10, 10, 0, 1)):
                    t = 6010 + 40 * i
                    requests[t] = (i + 1, 0x81 + i, 0)
                    expected.append((t + 20, (i + 1, 0x81 + i, 0, effective)))
                requests[6200] = (5, 0x84, 1)
                expected.append((6220, (5, 0x84, 2, 1)))
            end = 36000 if scenario == "cycle" else 8000
            for now in range(0, end, 10):
                if now in requests:
                    gateway.send(frame(0x081, REQUEST.pack(*requests[now])))
                    node.receive(bus.recv(timeout=0.05), now)
                node.tick(now)
                while (msg := gateway.recv(timeout=0)) is not None:
                    if msg.is_extended_id or msg.is_fd:
                        raise ValueError("Expected classic standard frame")
                    if msg.arbitration_id == 0x101:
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
            if beats != [(t, 1) for t in range(0, end, 1000)
                         if scenario == "cycle" or not 3000 <= t < 6000]:
                raise ValueError("Heartbeat timing mismatch")
            if samples != [t for t in range(0, end, 10)
                           if scenario == "cycle" or not 1500 <= t < 2000]:
                raise ValueError("Sample timing mismatch")
            print(f"PASS {scenario}: samples={len(samples)} HB={len(beats)} replies={len(replies)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--dry-run", action="store_true", help="虚拟总线自检（默认）")
    mode.add_argument("--pcan", action="store_true", help="连接 PCAN 并发送模拟帧")
    parser.add_argument("--channel", default="PCAN_USBBUS1")
    parser.add_argument("--scenario", choices=("cycle", "states") + CASES, default="cycle",
                        help="实物模式下 cycle 按请求轮换六种应答，states 注入采样和心跳中断")
    parser.add_argument("--duration", type=int, default=45, help="实物模式运行秒数")
    args = parser.parse_args()
    if args.duration <= 0:
        parser.error("--duration must be positive")
    if args.pcan:
        with can.Bus(interface="pcan", channel=args.channel, bitrate=500_000,
                     ignore_config=True) as bus:
            run(bus, args.scenario, args.duration)
    else:
        dry_run()
