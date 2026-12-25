# 热成像终端 MQTT 接口手册

适用固件 **v1.7.4** · 协议 **v1** · 设备支持测温和 OTA 升级两类下行指令。示例使用模拟数据，温度单位为 °C。

## 01　连接与测温速查

在设备网页「系统配置 → MQTT 服务器」填写 Broker 地址、端口和凭据，保存重启。用 MQTTX 等客户端连接同一 Broker，选择 **MQTT 3.1.1 / TCP**，默认端口 **1883**。客户端 ID 请避开设备使用的 `th-<device_id>`。

| 客户端操作 | 对应网页配置 | 默认路径示例 |
| --- | --- | --- |
| 先订阅，接收回复和上报 | 设备的发布 Topic | `self_device/thermal/AA:BB:CC:11:22:33` |
| 再发布，发送指令 | 设备的订阅 Topic | `self_device/thermal/AA:BB:CC:11:22:33` |

用网页预览的实际路径替换示例。模板 `{MAC}` 展开为带冒号的大写 Wi-Fi STA MAC，`MAC` 展开为无冒号的大写地址。收发路径可分别设置。修改设备 ID 不会改变默认路径。

**下发设置**　QoS 1，Retain 关闭，每次发一个 UTF-8 JSON 对象，最多 512 字节。默认收发同名，客户端可能收到自己发送的请求。请按回复字段判断结果。

### 五种测温模式

先发送第一行的单点请求。收到 `temp` 即表示本次测温成功。下表每行都可独立发送，无需校时。

| 查询 | 发送 JSON | 成功回复示例 |
| --- | --- | --- |
| 单点 point | `{"x":15,"y":10}` | `{"temp":26.70}` |
| 平均 avg | `{"x":10,"y":6,"x2":20,"y2":14,"mode":"avg"}` | `{"temp":26.70}` |
| 最低 min | `{"x":10,"y":6,"x2":20,"y2":14,"mode":"min"}` | `{"temp":24.04,"min_x":10,"min_y":6}` |
| 最高 max | `{"x":10,"y":6,"x2":20,"y2":14,"mode":"max"}` | `{"temp":29.36,"max_x":20,"max_y":14}` |
| 三项 all | `{"x":10,"y":6,"x2":20,"y2":14}` | `{"avg":26.70,"min":24.04,"max":29.36,"max_x":20,"max_y":14,"min_x":10,"min_y":6}` |
| 全图最高 | `{"x":0,"y":0,"x2":31,"y2":23,"mode":"max"}` | `{"temp":35.34,"max_x":31,"max_y":23}` |
| 越界测试 | `{"x":32,"y":10}` | `{"error":"OUT_OF_RANGE"}` |

### 坐标怎么算

- 使用相机对齐的 **32 × 24 横屏**逻辑坐标。左上角为 (0,0)，向右 x 增至 31，向下 y 增至 23。网页、LCD、HTTP、MQTT、`mask` 和 `/api/frame` 共用重采样后的坐标。修改镜像设置后需要重新核对方向。网页缩放和插帧不改变 MQTT 坐标或温度。
- 单点只传 `x,y`，默认 `point`。矩形再传 `x2,y2`，默认 `all`。两个对角点顺序不限，边界计入统计。示例区域共 11 × 9 = 99 点，坏点不参与统计。
- 不规则区域可用 `mask` 替代所有坐标字段。按行排列 768 位，每字节低位在前，用 192 个十六进制字符表示 96 字节。第 `y*32+x` 位为 1 表示选中该点。例如首字节为 `03`，后面跟 95 个 `00`，选中 (0,0) 和 (1,0)。全零掩膜无效。模式可选 `avg`、`min`、`max` 或默认的 `all`。
- 掩膜的详细回复包含 `"region":"mask"`。坐标字段表示外接矩形，`total_pixels` 只统计掩膜选中的点。
- 精简回复不含请求编号，请逐条等待回复。需要并发或追溯时，见第 02 节。

## 02　详细回复与热点定位

加上 **`request_id`** 后，设备返回详细 JSON。后端按 `device_id`、`type`、`request_id` 匹配，并检查 `status`。多台设备共用下行路径时，请指定目标 `device_id`。示例设备已配置为 `thermal-01`。

### 单点测温

```json
{"request_id":"p-01","x":15,"y":10}
```

成功回复中，读取 `temperature_c` 获取温度。

```json
{
  "v":1,"type":"measure","device_id":"thermal-01","boot_id":"0123456789abcdef",
  "request_id":"p-01","status":"ok","coord_space":"thermal_px","mode":"point",
  "x":15,"y":10,"temperature_c":26.70,"frame_seq":1,"frame_ts_ms":1796956800100,
  "frame_age_ms":0,"sync_error_ms":null,"sample_mode":"latest"
}
```

### 全图查找最高温和最低温的位置

使用 `all` 可同时取得最高温和最低温坐标。`max` 和 `min` 只返回所选极值的坐标。加上请求编号还能取得区域点数和采样时间。

```json
{
  "v":1,"type":"measure","device_id":"thermal-01","request_id":"map-01",
  "mode":"all","x":0,"y":0,"x2":31,"y2":23
}
```

下例最热点在 **(31,23)**，温度 **35.34 °C**。最低温为 20.00 °C，平均温度为 27.67 °C。

```json
{
  "v":1,"type":"measure","device_id":"thermal-01","boot_id":"0123456789abcdef",
  "request_id":"map-01","status":"ok","coord_space":"thermal_px","mode":"all",
  "x":0,"y":0,"x2":31,"y2":23,"valid_pixels":768,"total_pixels":768,
  "temperature_c":27.67,"avg_c":27.67,"min_c":20.00,"max_c":35.34,
  "min_x":0,"min_y":0,"max_x":31,"max_y":23,
  "frame_seq":3,"frame_ts_ms":1796956800100,"frame_age_ms":0,
  "sync_error_ms":null,"sample_mode":"latest"
}
```

| 字段 | 如何使用 |
| --- | --- |
| `temperature_c` | 单点或指定统计量的温度。`all` 时等于 `avg_c`。 |
| `valid_pixels` / `total_pixels` | 区域内参与统计的有效点数和总点数。 |
| `min_x,min_y` / `max_x,max_y` | 热图绝对坐标。温度并列时取从上到下、从左到右遇到的首个点。 |
| `boot_id` / `frame_seq` | 启动编号和帧号，组合使用可区分重启前后的帧。 |
| `frame_ts_ms` / `frame_age_ms` | 采样的 UTC 毫秒时间戳和测量时的帧龄。时钟无效时前者为 `null`。 |

## 03　时间、重试与错误处理

### 测温请求的可选字段

| 字段 | 规则 |
| --- | --- |
| `v` / `type` / `coord_space` | 默认分别为 `1`、`"measure"`、`"thermal_px"`。数字用整数，字段名区分大小写。 |
| `device_id` | 网页中的设备 ID。默认是 `thermal-` 加 12 位无冒号小写 STA MAC。 |
| `request_id` | 1～64 个英文字母、数字、下划线或短横线。每笔新请求使用新编号。 |
| `ttl_ms` | 100～2000 ms，默认 800 ms。从接收首个分片开始计时，传了 `sent_at_ms` 时从发送时刻计时。 |
| `sent_at_ms` | 发送时刻，UTC Unix 毫秒。发送时刻最多比设备当前时间超前 100 ms。 |
| `capture_ts_ms` | 相机拍摄时刻，UTC Unix 毫秒。最多比发送时刻超前 100 ms，未传发送时刻时以设备当前时间为准。 |

默认取最新完整帧，帧龄上限 250 ms。任一时间戳都要求设备已校时。按拍摄时刻查温时，将下例时间替换成实际值。设备从 16 帧中选最近帧，等距选较新帧，最多等 180 ms，允许偏差 ±150 ms。

```json
{"request_id":"cam-01","x":15,"y":10,"capture_ts_ms":1796956800080}
```

详细回复的 `sample_mode` 为 `nearest_capture`，`sync_error_ms` 等于帧时间减拍摄时间。若帧时间为 1796956800100，则偏差为 +20 ms。普通最新帧查询对应 `latest` 和 `null`。

### 失败回复

发送 `{"request_id":"p-02","x":32,"y":10}`，设备回复如下。省略请求编号时只返回 `{"error":"OUT_OF_RANGE"}`。

```json
{
  "v":1,"type":"measure","device_id":"thermal-01","boot_id":"0123456789abcdef",
  "request_id":"p-02","status":"error","error_code":"OUT_OF_RANGE","temperature_c":null
}
```

| 错误码 | 原因与处理 |
| --- | --- |
| `BAD_REQUEST` / `OUT_OF_RANGE` | 检查必填字段、整数格式、模式与坐标是否匹配、时间和坐标范围。 |
| `UNSUPPORTED_VERSION` / `UNSUPPORTED_TYPE` | 使用 v1 和支持的指令类型。未知类型带有效编号时回复的 `type` 为 `error`。 |
| `UNSUPPORTED_COORD` / `UNSUPPORTED_MODE` | 使用 `thermal_px` 和第 01 节列出的模式。 |
| `INVALID_PIXEL` / `NO_VALID_PIXELS` | 单点无效或矩形内没有有效点。换点或扩大区域。 |
| `NO_FRAME` / `STALE_FRAME` | 暂无可选帧或最新帧过旧。等新帧后再查。 |
| `SENSOR_OFFLINE` / `BUSY` | 探头故障或设备忙。检查探头状态、升级进度和请求频率。 |
| `CLOCK_UNSYNCED` / `FRAME_OUT_OF_WINDOW` | 检查校时、时间单位和拍摄延迟，确认时间窗口内有可匹配帧。 |
| `EXPIRED` / `REQUEST_ID_CONFLICT` | 已超时或同一编号对应不同请求。新测量请换编号并更新时间。 |
| `OTA_UNAVAILABLE` | 升级任务未能启动。检查 Wi-Fi、分区和可用内存。 |

## 04　主动上报与联调

### 心跳与离线遗嘱

订阅成功后设备立即上报心跳，随后约每 60 秒上报。在线字段名由无冒号大写 MAC 加 `_online` 组成。时间为 UTC+8。未校时时 `ntp_ok` 为 `false`，时间显示为 `1970-01-01 00:00:00`。

```json
{
  "AABBCC112233_online":true,"msg_type":"heartbeat","dev_mac":"AA:BB:CC:11:22:33",
  "device_name":"热成像终端","version":"v1.5.0","ip":"192.168.1.88",
  "rssi":-55,"uptime_s":360,"time":"2026-12-23 10:15:00","ntp_ok":true,"free_heap":98120
}
```

设备异常断开时，Broker 发布离线遗嘱。心跳和遗嘱均为保留消息，新订阅时可能先收到上次的值。建议同时检查最近心跳的接收时间。

```json
{"AABBCC112233_online":false,"msg_type":"heartbeat","dev_mac":"AA:BB:CC:11:22:33"}
```

### 设备状态

设备连接并订阅成功、探头状态或校时状态变化时上报。状态和指令回复均不保留。后加入的客户端可能只收到心跳。

```json
{
  "v":1,"type":"status","device_id":"thermal-01","boot_id":"0123456789abcdef",
  "fw_version":"1.5.0","online":true,"sensor_state":"ready","clock_synced":true,
  "sample_hz":8,"measure_modes":["point","avg","min","max","all"]
}
```

`ready` 表示可测温，`warming_up` 表示正在准备，`fault` 表示故障，`paused` 表示暂停。当前 MQTT 不支持主动查询状态、获取全部 768 点数据、修改配置或单独重启。如需完整原始热帧，可从设备 HTTP 接口 `GET /api/frame` 获取。

### 超时或收不到回复

1. 检查收发 Topic 方向、MAC、设备 ID、QoS 和 Retain。目标不符、保留历史指令、超长或损坏的 JSON、非法或重复定义的请求编号可能没有回复。队列已满、断线或发送超时也会丢包。
2. 默认有效期 800 ms，可在约 350 ms 未收到结果时原样重发一次。带编号的请求在原有效期内合并或回放结果，缓存最多 64 条，完成后保留 5 秒，最多 8 条等待选帧。后端按编号去重，超时结果丢弃。

### PowerShell 7 联调

在工程根目录运行，先替换 Broker、设备 ID 和 MAC。脚本自动生成请求编号。需要认证时加 `--user` 和用户名，密码从环境变量 `THERMAL_MQTT_PASSWORD` 读取。

```powershell
python -m pip install paho-mqtt==2.1.0
python scripts/measure.py 192.168.1.20 thermal-01 15 10 --mac AA:BB:CC:11:22:33
python scripts/measure.py 192.168.1.20 thermal-01 0 0 --to 31 23 --mode all `
  --mac AA:BB:CC:11:22:33 --detail
```

## 05　OTA 远程升级

**仅在计划升级时下发。** 设备受理后暂停采集，成功后自动重启。请保持供电，限制 Broker 发布权限，在可信网络内操作。先确认设备联网且 `clock_synced` 为 `true`。

### 下发升级指令

将目标应用镜像 `*_ota.bin` 放到设备可直接访问的 HTTP 服务器。使用对应版本的 `dist/manifest.json` 核对文件大小和 MD5。以下为 v1.5.0 示例，发送前替换设备 ID、唯一请求编号、URL 和当前 UTC 毫秒时间戳。

```json
{
  "v":1,"type":"ota","device_id":"thermal-01","request_id":"upgrade-42",
  "sent_at_ms":1796956800100,"ttl_ms":2000,
  "url":"http://192.168.1.20/Thermal_v1.5.0_ota.bin",
  "size":1235616,"md5":"81d0b6603b424d1b964b023bf5bd02b3"
}
```

- 必填 `v`、`type`、`device_id`、`request_id`、`sent_at_ms`、`url`。PowerShell 7 可用 `[DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()` 获取发送时间。禁止混入测温字段。
- 可选 `ttl_ms`、`size`（字节，最大 6 MiB）、`md5`（32 位十六进制）。仅支持 `http://`，服务器需直接返回 HTTP 200 和正数 Content-Length。禁止使用 `*_factory.bin`。

### 按同一请求编号跟踪回复

受理、下载进度和即将重启的消息示例如下。阶段变化或进度跨过 10% 刻度时上报，客户端可能跳过中间阶段。

```json
{"v":1,"type":"ota","device_id":"thermal-01","boot_id":"0123456789abcdef",
 "request_id":"upgrade-42","status":"accepted"}
```

```json
{"v":1,"type":"ota","device_id":"thermal-01","boot_id":"0123456789abcdef",
 "request_id":"upgrade-42","status":"progress","phase":"downloading","progress":40}
```

```json
{"v":1,"type":"ota","device_id":"thermal-01","boot_id":"0123456789abcdef",
 "request_id":"upgrade-42","status":"restarting","phase":"restarting","progress":100}
```

正常阶段依次为 `queued`、`connecting`、`downloading`、`verifying`、`restarting`。重启后核对新心跳的 `version` 和新状态的 `boot_id`，确认目标版本已启动。

### 升级失败的两种回复

请求被拒时，检查 `error_code`，见第 03 节。任务执行中失败时，检查 `phase`。

```json
{"v":1,"type":"ota","device_id":"thermal-01","boot_id":"0123456789abcdef",
 "request_id":"upgrade-43","status":"error","error_code":"BUSY","temperature_c":null}
```

```json
{"v":1,"type":"ota","device_id":"thermal-01","boot_id":"0123456789abcdef",
 "request_id":"upgrade-44","status":"error","phase":"md5_mismatch","progress":0}
```

下载或文件检查失败包括 `download_failed`、`incomplete`、`size_mismatch`、`md5_mismatch`。镜像、项目或分区错误包括 `invalid_image`、`wrong_project`、`partition_error`。失败后设备恢复采集。
