"""Day 08 采样源。--dry-run 只使用虚拟总线，不访问 PCAN。"""
import argparse
import math
import struct
import time

import can

PERIOD = 0.010


def message(index):
    phase = index * 20 % 8190
    value = min(phase, 8190 - phase)
    payload = struct.pack("<HHI", index & 0xFFFF, value, index * 10 & 0xFFFFFFFF)
    return can.Message(arbitration_id=0x201, is_extended_id=False, is_fd=False,
                       data=payload, check=True)


def check_frame(frame, index):
    if frame is None or frame.is_extended_id or frame.is_fd or frame.arbitration_id != 0x201:
        raise ValueError(f"Invalid virtual frame at sample {index}")
    seq, value, uptime = struct.unpack("<HHI", frame.data)
    if (seq != index % 65536 or value > 4095 or uptime != (index * 10) % (1 << 32)):
        raise ValueError(f"Invalid sample payload at {index}")


def run(bus, duration, dry_run):
    sent = errors = skipped = index = 0
    max_late = 0.0
    start = next_send = time.perf_counter()
    end = start + duration
    next_log = start + 1
    try:
        while next_send < end:
            wait = next_send - time.perf_counter()
            if wait > 0:
                time.sleep(wait)
            now = time.perf_counter()
            if now >= end:
                break
            max_late = max(max_late, now - next_send)
            # 错过整周期时跳过对应时隙，不突发补发。序号和节点时间同步跳过。
            missed = int((now - next_send) / PERIOD)
            skipped += missed
            index += missed
            next_send += (missed + 1) * PERIOD
            try:
                bus.send(message(index), timeout=0.05)
                sent += 1
                if dry_run:
                    check_frame(bus.recv(timeout=0.05), index)
                else:
                    # 排空板端配置请求，不发送配置应答。
                    for _ in range(32):
                        if bus.recv(timeout=0) is None:
                            break
            except can.CanError as exc:
                errors += 1
                if errors <= 3:
                    print(f"CAN error: {exc}", flush=True)
            index += 1
            if now >= next_log:
                elapsed = now - start
                print(f"Time={elapsed:.1f}s Sent={sent} Rate={sent/elapsed:.2f}Hz "
                      f"Errors={errors} Skipped={skipped}", flush=True)
                next_log += 1
    finally:
        elapsed = time.perf_counter() - start
        print(f"Duration={elapsed:.3f}s Sent={sent} Rate={sent/elapsed:.2f}Hz "
              f"Errors={errors} Skipped={skipped} MaxLate={max_late*1000:.2f}ms")
    return int(errors != 0 or sent == 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--channel", default="PCAN_USBBUS1")
    parser.add_argument("--duration", type=float, help="seconds (PCAN 130, virtual 2)")
    parser.add_argument("--dry-run", action="store_true", help="virtual bus only")
    args = parser.parse_args()
    duration = args.duration if args.duration is not None else (2 if args.dry_run else 130)
    if not math.isfinite(duration) or duration <= 0:
        parser.error("duration must be positive and finite")
    if args.dry_run:
        for i in (0, 1, 204, 205, 409, 65535, 65536, 429496730):
            check_frame(message(i), i)
        print("Virtual CAN self-test, no hardware access")
        bus = can.Bus(interface="virtual", channel="day08", receive_own_messages=True,
                      ignore_config=True)
    else:
        print(f"PCAN {args.channel}, 500 kbit/s, ID 0x201, 100 Hz, {duration}s")
        bus = can.Bus(interface="pcan", channel=args.channel, bitrate=500_000,
                      ignore_config=True)
    with bus:
        return run(bus, duration, args.dry_run)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        raise SystemExit(130)
