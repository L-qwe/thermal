"""Local-only MQTT 3.1.1 round trip using the firmware's host-built measurement code."""
import asyncio
import json
import queue
import socket
import sys
import threading
import time
import subprocess
from argparse import Namespace
from pathlib import Path
from amqtt.broker import Broker
import paho.mqtt.client as mqtt

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from measure import check_result, compact_result, expand_topic, query


async def main():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    broker = Broker({"listeners": {"default": {"type": "tcp", "bind": f"127.0.0.1:{port}"}},
                     "plugins": {"amqtt.plugins.authentication.AnonymousAuthPlugin": {"allow_anonymous": True}}})
    await broker.start()
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, protocol=mqtt.MQTTv311)
    ready = threading.Event()
    mac = "AA:BB:CC:11:22:33"
    pub_topic = sub_topic = "self_device/thermal/" + mac
    assert expand_topic("line/MAC", "thermal-aabbcc112233", None) == "line/AABBCC112233"
    echoed = []
    simple = queue.Queue()
    sim = subprocess.Popen([".pio/sim.exe"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    try:
        client.on_connect = lambda c, *_: c.subscribe(sub_topic, qos=1)
        client.on_subscribe = lambda *_: ready.set()

        def message(c, userdata, msg):
            assert msg.topic == sub_topic and msg.qos == 1
            if msg.retain:
                return
            req = json.loads(msg.payload)
            sim.stdin.write(f"{time.time_ns()//1_000_000} {msg.payload.decode()}\n")
            sim.stdin.flush()
            result = sim.stdout.readline()
            if "temp" in req or "avg" in req or "error" in req:
                assert result == "\n"
                simple.put(req)
                return
            if "status" in req or "msg_type" in req:
                assert result == "\n"
                echoed.append(req.get("type", req.get("msg_type")))
                return
            assert req.get("device_id", "thermal-01") == "thermal-01"
            heartbeat = dict(msg_type="heartbeat", dev_mac=mac, AABBCC112233_online=True)
            c.publish(pub_topic, json.dumps(heartbeat), qos=1, retain=True)
            assert json.loads(result).get("request_id") == req.get("request_id")
            if "request_id" in req:
                assert json.loads(result)["type"] == req.get("type", "measure")
            c.publish(pub_topic, result.strip(), qos=1, retain=False)

        client.on_message = message
        client.connect("127.0.0.1", port)
        client.loop_start()
        assert await asyncio.to_thread(ready.wait, 5)
        box = dict(x=0, y=0, x2=1, y2=1)
        # test/sim.c feeds raw Q50 = 1000 + sensor index through the landscape conversion.
        stats = dict(min=34.84, avg=35.09, max=35.34)
        extrema = dict(max_x=0, max_y=0, min_x=1, min_y=1)
        area_reply = {**stats, **extrema}
        cases = [(dict(x=15, y=10), dict(temp=27.94)), (box, area_reply),
                 (dict(box, mode="all"), area_reply), (dict(x=32, y=0), dict(error="OUT_OF_RANGE")),
                 (dict(box, mode="avg"), dict(temp=stats["avg"])),
                 (dict(box, mode="max"), dict(temp=stats["max"], max_x=0, max_y=0)),
                 (dict(box, mode="min"), dict(temp=stats["min"], min_x=1, min_y=1)),
                 (dict(mask="0300000003" + "00" * 91), area_reply)]
        for request, expected in cases:
            client.publish(sub_topic, json.dumps(request), qos=1)
            assert await asyncio.to_thread(simple.get, timeout=5) == expected
        print("PASS: compact MQTT point, area, all modes, errors and no response loop")
        args = Namespace(host="127.0.0.1", port=port, user=None, device="thermal-01",
                         x=15, y=10, ttl=1500, capture_ms=None, mac=mac)
        result = await asyncio.to_thread(query, args)
        assert result["temperature_c"] == 27.94 and result["sample_mode"] == "latest"
        assert compact_result(result) == {"temp": 27.94}
        args.x = 32
        result = await asyncio.to_thread(query, args)
        assert result["temperature_c"] is None and result["error_code"] == "OUT_OF_RANGE"
        assert compact_result(result) == {"error": "OUT_OF_RANGE"}
        args.x = args.y = 0
        args.capture_ms = time.time_ns()//1_000_000
        result = await asyncio.to_thread(query, args)
        assert result["temperature_c"] == 35.34 and result["sample_mode"] == "nearest_capture"
        args.capture_ms = None
        args.x = args.y = 1
        args.to = (0, 0)
        for mode in (None, "avg", "min", "max", "all"):
            expected = stats.get(mode, stats["avg"])
            args.mode = mode
            result = await asyncio.to_thread(query, args)
            assert result["temperature_c"] == expected and result["valid_pixels"] == 4
            assert compact_result(result) == (stats if mode in (None, "all") else {"temp": expected})
            if mode in (None, "all"):
                assert all(result[k] == v for k, v in extrema.items())
                assert all(result[k + "_c"] == v for k, v in stats.items())
            elif mode in ("min", "max"):
                for axis in ("x", "y"):
                    key = f"{mode}_{axis}"
                    assert result[key] == extrema[key]
        args.to = (31, 24)
        result = await asyncio.to_thread(query, args)
        assert result["error_code"] == "OUT_OF_RANGE"
        try:
            check_result(dict(x=1, y=1, x2=0, y2=0), dict(x=1, y=1, temperature_c=20.66))
        except ValueError:
            pass
        else:
            raise AssertionError("legacy point response accepted for an area")
        args.ota_url = "http://fixture.test/app.bin"
        args.size, args.md5 = 4000, "a" * 32
        result = await asyncio.to_thread(query, args)
        assert result["type"] == "ota" and result["status"] == "accepted"
        args.md5 = "bad"
        result = await asyncio.to_thread(query, args)
        assert result["status"] == "error" and result["error_code"] == "BAD_REQUEST"
        await asyncio.sleep(0.2)
        assert set(echoed) == {"heartbeat", "measure", "ota"}
        print("PASS: shared MAC topic, heartbeat and response echoes, point, avg/min/max/all, historical, mock OTA")
    finally:
        client.disconnect()
        await asyncio.to_thread(client.loop_stop)
        sim.stdin.close()
        sim.wait(timeout=5)
        await broker.shutdown()


if __name__ == "__main__":
    asyncio.run(main())

