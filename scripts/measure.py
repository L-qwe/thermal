"""Send one measurement or OTA command. Topic names use the device's point of view."""
import argparse
import json
import math
import os
import queue
import re
import threading
import time
import uuid

import paho.mqtt.client as mqtt


def check_result(req, result):
    area = "x2" in req
    mode = req.get("mode", "all" if area else "point")
    if result.get("mode", "point") != mode:
        raise ValueError("响应模式不匹配，请检查设备是否支持区域测温")
    coords = ("x", "y", "x2", "y2") if area else ("x", "y")
    if any(type(result.get(k)) is not int or result[k] != req[k] for k in coords):
        raise ValueError("响应坐标无效")
    temps = ("temperature_c", "avg_c", "min_c", "max_c") if mode == "all" else ("temperature_c",)
    if any(type(result.get(k)) not in (float, int) or not math.isfinite(result[k]) for k in temps):
        raise ValueError("响应温度无效")
    if area:
        total = (abs(req["x2"] - req["x"]) + 1) * (abs(req["y2"] - req["y"]) + 1)
        if (result.get("total_pixels") != total or type(result.get("valid_pixels")) is not int
                or not 1 <= result["valid_pixels"] <= total):
            raise ValueError("区域像素数量无效")
    if mode == "all":
        if not result["min_c"] <= result["avg_c"] == result["temperature_c"] <= result["max_c"]:
            raise ValueError("区域统计值不一致")
        for key in ("min_x", "min_y", "max_x", "max_y"):
            axis = key[-1]
            low, high = sorted((req[axis], req[axis + "2"]))
            if type(result.get(key)) is not int or not low <= result[key] <= high:
                raise ValueError("极值坐标不在测温区域内")


def expand_topic(pattern, device, mac):
    if pattern is None:
        pattern = "self_device/thermal/{MAC}"
    if "MAC" in pattern:
        if not mac and re.fullmatch(r"thermal-[0-9a-f]{12}", device):
            mac = device[8:]
        if not mac or not re.fullmatch(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}|[0-9a-fA-F]{12}", mac):
            raise ValueError("请用 --mac 指定设备 STA MAC，如 AA:BB:CC:11:22:33")
        compact = mac.upper().replace(":", "")
        address = ":".join(compact[i:i+2] for i in range(0, 12, 2))
        pattern = pattern.replace("{MAC}", address).replace("MAC", compact)
    if not pattern or pattern != pattern.strip(" ") or len(pattern.encode()) > 128 or re.search(r"[+#\x00-\x1f\x7f]", pattern):
        raise ValueError("设备 Topic 不合法或展开后超过 128 字节")
    return pattern


def query(args):
    mac = getattr(args, "mac", None)
    pub_topic = expand_topic(getattr(args, "pub_topic", None), args.device, mac)
    sub_topic = expand_topic(getattr(args, "sub_topic", None), args.device, mac)
    kind = "ota" if getattr(args, "ota_url", None) else "measure"
    ready = threading.Event()
    replies = queue.Queue()
    request_id = uuid.uuid4().hex
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, protocol=mqtt.MQTTv311)

    def connected(c, userdata, flags, reason, props):
        if reason.is_failure:
            replies.put(RuntimeError(str(reason)))
            ready.set()
        else:
            c.subscribe(pub_topic, qos=1)

    def subscribed(c, userdata, mid, codes, props):
        if not codes or codes[0].value != 1:
            replies.put(RuntimeError("Broker 未授予 QoS 1 订阅"))
        ready.set()

    def receive(c, userdata, msg):
        if msg.retain:
            return
        try:
            obj = json.loads(msg.payload)
        except (ValueError, UnicodeError):
            return
        if (isinstance(obj, dict) and obj.get("device_id") == args.device and obj.get("type") == kind
                and obj.get("request_id") == request_id and "status" in obj):
            replies.put(obj)

    client.on_connect = connected
    client.on_subscribe = subscribed
    client.on_message = receive
    if args.user:
        client.username_pw_set(args.user, os.getenv("THERMAL_MQTT_PASSWORD"))
    client.connect(args.host, args.port or 1883, keepalive=30)
    client.loop_start()
    try:
        if not ready.wait(8):
            raise TimeoutError("订阅响应主题超时")
        if not replies.empty():
            raise replies.get()
        start = time.monotonic()
        req = dict(device_id=args.device, request_id=request_id, ttl_ms=args.ttl)
        if kind == "ota":
            req.update(v=1, type=kind, sent_at_ms=time.time_ns() // 1_000_000, url=args.ota_url)
            if args.md5:
                req["md5"] = args.md5
            if args.size is not None:
                req["size"] = args.size
        else:
            req.update(x=args.x, y=args.y)
            if getattr(args, "to", None) is not None:
                req["x2"], req["y2"] = args.to
            if getattr(args, "mode", None) is not None:
                req["mode"] = args.mode
            if args.capture_ms is not None:
                req["capture_ts_ms"] = args.capture_ms
        body = json.dumps(req, separators=(",", ":"), ensure_ascii=False)
        if len(body.encode()) > 512:
            raise ValueError("指令超过 512 字节")
        for end in [min(0.35, args.ttl/2000), args.ttl/1000]:
            client.publish(sub_topic, body, qos=1, retain=False)
            try:
                result = replies.get(timeout=max(0, start + end - time.monotonic()))
            except queue.Empty:
                continue
            if isinstance(result, Exception):
                raise result
            if time.monotonic() - start >= args.ttl/1000:
                break
            statuses = ("accepted", "progress", "restarting", "error") if kind == "ota" else ("ok", "error")
            if result.get("v") != 1 or result.get("status") not in statuses:
                raise ValueError("响应格式错误")
            if result["status"] == "ok":
                check_result(req, result)
            return result
        raise TimeoutError("指令超时，请确认设备、Topic、时钟和 Broker 状态")
    finally:
        client.disconnect()
        client.loop_stop()


def compact_result(result):
    if result["status"] == "error":
        return {"error": result["error_code"]}
    if result.get("mode") == "all":
        return {key: result[key + "_c"] for key in ("avg", "min", "max")}
    return {"temp": result["temperature_c"]}


def main():
    parser = argparse.ArgumentParser(description="热成像终端单点测温、区域测温或 OTA 升级")
    parser.add_argument("host")
    parser.add_argument("device")
    parser.add_argument("x", type=int, nargs="?")
    parser.add_argument("y", type=int, nargs="?")
    parser.add_argument("--mac", help="Wi-Fi STA MAC，可带冒号。默认设备 ID 可自动推算")
    parser.add_argument("--pub-topic", help="设备发布 Topic，客户端在这里接收结果")
    parser.add_argument("--sub-topic", help="设备订阅 Topic，客户端在这里发送指令")
    parser.add_argument("--ota-url", help="发起 OTA 升级的 HTTP 应用镜像地址，仅等待受理回执")
    parser.add_argument("--size", type=int, help="OTA 应用大小，单位字节")
    parser.add_argument("--md5", help="OTA 应用 MD5")
    parser.add_argument("--to", nargs=2, type=int, metavar=("X2", "Y2"), help="矩形的另一对角点，含边界")
    parser.add_argument("--mode", choices=("point", "avg", "min", "max", "all"),
                        help="单点默认 point，矩形默认 all")
    parser.add_argument("--port", type=int, help="默认 1883")
    parser.add_argument("--plain", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--user", help="密码取自环境变量 THERMAL_MQTT_PASSWORD")
    parser.add_argument("--ttl", type=int, default=800)
    parser.add_argument("--capture-ms", type=int)
    parser.add_argument("--detail", action="store_true", help="显示带请求编号的完整测温回包")
    args = parser.parse_args()
    if args.ota_url:
        if any(v is not None for v in (args.x, args.y, args.to, args.mode, args.capture_ms)):
            parser.error("OTA 与坐标测量参数不能混用")
    elif args.x is None or args.y is None or args.size is not None or args.md5 is not None:
        parser.error("测温需提供 x 和 y，OTA 需使用 --ota-url")
    if args.mode and (args.mode == "point") != (args.to is None):
        parser.error("point 只接受一个点，avg/min/max/all 需要 --to X2 Y2")
    if not re.fullmatch(r"[a-z0-9-]{1,32}", args.device) or not 100 <= args.ttl <= 2000:
        parser.error("设备 ID 或 TTL 无效")
    try:
        result = query(args)
    except (ValueError, RuntimeError, OSError) as error:
        parser.exit(2, f"{error}\n")
    if args.ota_url or args.detail:
        print(json.dumps(result, ensure_ascii=False, indent=2))
    else:
        print(json.dumps(compact_result(result), ensure_ascii=False, separators=(",", ":")))
    return 1 if result["status"] == "error" else 0


if __name__ == "__main__":
    raise SystemExit(main())
