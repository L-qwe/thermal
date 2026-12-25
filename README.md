# 热成像终端 v1.7.5

ESP32-S3-WROOM-1-N16R8 · MLX90642 BCB · 4.3 英寸 800 × 480 并行 RGB 屏。固件使用 ESP-IDF v5.5.6、C 和 FreeRTOS，不启用触摸。主协议见[开发文档第 5 节](热成像终端_软件开发文档.md)。

本项目使用 **ESP32-S3-WROOM-1-N16R8**，16 MB Flash 和 8 MB 八线 PSRAM。PlatformIO 使用 `esp32-s3-devkitc-1` 板型，[platformio.ini](platformio.ini) 将 Flash 容量设为 16 MB。构建标题沿用板型名称中的 N8，`HARDWARE` 行显示配置后的 Flash 容量和 320 KB 内部 RAM。外部 PSRAM 由 ESP-IDF 按 80 MHz 八线模式初始化并在启动时检测容量，可在 J5 串口日志中查看。

[电脑网页预览](docs/web-desktop-simulated.png) · [手机网页预览](docs/web-mobile-simulated.png)（两图均使用模拟数据）

## 首次使用

1. 首次烧录可用 PlatformIO 的 **Upload**，或按下文编译并打包后，将生成的 [Thermal_v1.7.5_factory.bin](dist/Thermal_v1.7.5_factory.bin) 写入地址 `0x0`。合并镜像覆盖引导程序、分区表和 NVS 范围，已有配置的设备可从网页升级。使用 J5 的 3.3 V UART0，设备 TX 接转换器 RX，RX 接 TX，连接 GND。板子独立供电，日志为 115200。GPIO19 已用于屏幕。进入下载模式时按住 BOOT，点按 RESET 后松开 BOOT。
2. 无需密码即可连接 `Thermal_XXXXXX`（Wi-Fi STA MAC 后六位），打开 [本地控制台](http://192.168.4.1/) 查看和修改配置。使用蓝牙配网时，正常运行中长按 BOOT 约 2 秒可打开 3 分钟配网窗口。
3. 在 **Wi-Fi** 扫描或手动填写 2.4 GHz 网络，保存后等待显示目标 SSID 和 IP。凭据先保存再试连，失败按 15、30、60 秒退避重试。网页和 BLE 共用配网任务。成功后关闭 BLE 写入窗口，热点继续可用。
4. 在 **系统配置** 填设备 ID、Broker 主机、端口、凭据和 NTP。默认 ID 为 `thermal-` 加 12 位无冒号小写 STA MAC，可改为 1～32 个小写字母、数字或短横线。Broker 默认留空，使用 MQTT TCP，默认端口为 1883。内网无法访问公网 NTP 时请配置可达的内网时间服务器。保存后约 1.5 秒重启。
5. 在 **热成像** 设定显示温区、亮度、镜像和标定编号。默认 20～80 °C、背光 30%。用四角热源核对方向后再做视觉标定。测试图开关用于检查色条、位阶、灰阶和条纹，关掉后恢复热图。
6. 服务器订阅设备实际 Topic，确认设备在线且探头就绪后发点。断网时采集和屏幕独立运行。探头故障时保留上一帧、标记 FROZEN，查询返回 SENSOR_OFFLINE。连续恢复两帧后重新接受查询。

## EVA 鞋头测温校准

[现场调校手册 PDF](docs/EVA-calibration.pdf) · [可编辑版](docs/EVA-calibration.md) · [电脑界面](docs/calibration-1280.png) · [手机界面](docs/calibration-375.png)（示例数据）

v1.7.0 在「热成像 → 测温校准」提供 4 组可命名的材料方案。旧版配置自动迁移，默认关闭校准。选择方案、勾选启用后保存重启。预热期间不发布测温帧，状态显示剩余秒数。交互测温和实时总览可对照原始与修正读数。热图色阶、鼠标悬停和二进制热帧保留原始采样。

- 单点请求按窗口取平均，边缘裁剪到有效图幅。区域请求取指定矩形或掩膜选中的像素。平均值按有效点从冷、热两端各去除指定比例后计算，极值和极值坐标仍取全体有效点。窗口内不能自动识别鞋孔或传送带。
- 启用校准不会改变 HTTP、MQTT 的回包字段。启用后测温值统一使用修正结果，LCD 最近一次 MQTT 测温也用修正结果。原始统计值保存在 `/api/status` 的 `raw_temperature_c`，`temperature_c` 为最终值。启用方案时有 `profile_name` 和 `warmup_left`。
- `GET /api/config` 和 `POST /api/config` 使用平铺字段。`active_profile` 为 0（关闭）或 1～4，参数前缀为 `p1_`～`p4_`。例如 `{"active_profile":1,"p1_name":"哑光","p1_emissivity":0.95,"p1_background":25,"p1_gain":1,"p1_offset":0,"p1_window":5,"p1_trim":20,"p1_warmup":180}`。均可部分更新。范围和标定流程见手册。
- 灰体近似补偿在固件软件中完成，不写探头 EEPROM。使用小于 1 的发射率时会核对芯片发射率是否为 1，防止重复补偿。补偿计算无有效解时返回 `INVALID_COMPENSATION`（HTTP 422），保留上次成功结果。

## 网页实时热图

探头按 8 Hz 采样。打开「实时总览」后，网页独立获取热帧，热图下方显示最新收到的帧号和设备发送时的帧龄。总览和交互测温页的热图按容器宽度自动缩放，保持 4:3 比例并完整显示 32 × 24 个像素。热图下方的「接收」统计每秒收到的不同采样帧数，「显示」统计每秒实际绘制的帧数，每 2 秒更新一次。

默认开启「平滑插帧」。首帧直接显示，之后网页按采集时间缓冲约 300 ms，在相邻帧的有效像素之间插值，目标约 30 FPS。需要更低延迟或核对原始热图时可关闭此开关。插帧只影响网页预览，最近测点、MQTT 回包和设备屏幕仍使用经过坐标映射的单帧数据。

切换到其他页面或隐藏标签页会暂停取帧。探头故障或约 1.5 秒没有新帧时，总览保留最后一帧并提示冻结，恢复后自动重新缓冲。现场排查时，若接收帧率低，可同时查看「设备信息与诊断」中的采集丢帧和错过窗口计数，以及串口日志的 `hz` 和 `age`。

## 交互测温与 HTTP 查询

v1.6.0 起，从控制台「实时总览 → 交互测温」进入，或用浏览器直接打开 [http://192.168.4.1/api/measure](http://192.168.4.1/api/measure)。连接局域网时换成设备实际 IP。无需 MQTT 或网络校时。

[电脑测温示例](docs/measure-desktop.png) · [手机测温示例](docs/measure-mobile.png) · [旋转设置示例](docs/rotation.png)（均使用模拟设备数据）

- 移动鼠标可预览坐标和温度，点击或轻触可跟踪单点。拖动鼠标或手指框选矩形，可同时查看平均、最高、最低温度及极值坐标。
- 也可以选「单点」或「区域」，输入整数坐标并点击「应用坐标」。选择「全图最高」可跟踪最热点。「像素网格」用于辨认各个测温点。
- 交互测温页遇到短暂网络延迟会保留画面和选区。估算帧龄达到 500 毫秒时标记「上一帧」，达到 1.5 秒时隐藏读数和标记，在角落提示冻结。收到新帧后自动恢复。探头故障或暂停采集时立即停用读数。HTTP 和 MQTT 最新帧测温仍按 250 毫秒时限判断。
- 页面使用当前显示的 32 × 24 逻辑热帧，读数随画面更新。点击「HTTP 查询」下面的路径会在新标签页查询当时的最新帧。两次采样可能不同，可对照页面帧号和 JSON 响应头 `X-Frame-Seq`。
- **v1.7.4 的热图固定为 32 × 24 横屏。** 固件按相机方向重新映射探头数据，再通过双线性插值生成逻辑热帧。原点在左上角，X 向右从 0 增至 31，Y 向下从 0 增至 23。网页、LCD、HTTP、MQTT、掩膜与 `/api/frame` 共用这套坐标。升级后请按新坐标复核鞋侧标定矩阵 H。
- **多鞋区域**支持同时显示最多 4 个区域。HTTP 和 MQTT 的区域测温结果共用 `/api/status` 中的 `regions` 列表，每个区域自最近一次成功测量起显示 4 秒。网页总览与 LCD 标出区域和最高温位置。总览断帧后保留最后一帧并在角落提示。
- `web_rotation`、`lcd_rotation` 兼容旧配置，保存后不改变显示方向。`flip_x`、`flip_y` 仍可对逻辑热帧进行左右、上下镜像，调整后需重新核对测温坐标。

### GET /api/measure

无参数时返回交互页面，附加参数时返回 JSON。以下为模拟温度，单位 °C。矩形的两个对角点顺序不限，边界计入统计。极值并列时优先选择逻辑坐标中 y 最小、再 x 最小的点。

| 查询 | GET 路径 | HTTP 200 回复示例 |
| --- | --- | --- |
| 单点，默认 point | `/api/measure?x=15&y=10` | `{"x":15,"y":10,"temp":26.70}` |
| 矩形，默认 all | `/api/measure?x=10&y=6&x2=20&y2=14` | `{"avg":26.70,"min":24.04,"max":29.36,"max_x":20,"max_y":14,"min_x":10,"min_y":6,"valid_pixels":99,"total_pixels":99}` |
| 全图最高 | `/api/measure?x=0&y=0&x2=31&y2=23&mode=max` | `{"temp":35.34,"max_x":31,"max_y":23}` |
| 区域最低 | `/api/measure?x=10&y=6&x2=20&y2=14&mode=min` | `{"temp":24.04,"min_x":10,"min_y":6}` |
| 区域平均 | `/api/measure?x=10&y=6&x2=20&y2=14&mode=avg` | `{"temp":26.70}` |

单点传 `x,y`，矩形再传 `x2,y2`，不规则区域只传 `mask`。三种请求均可指定 `mode`，每个参数至多一次。`mask` 由 192 个十六进制字符表示 96 个字节，按行排列，每字节低位在前。第 `y*32+x` 位为 1 表示选中该点。至少选中一个点，不能同时传坐标。接口使用最新完整热帧，返回与 `/api/frame` 相同的帧信息响应头。

「实时总览」显示最近一次成功的测温结果和来源（`result_source`）。单点显示「最近测点」，区域显示同帧的最高温、最低温、平均温和极值坐标。

`/api/status` 为区域提供 `max_c`、`min_c` 和 `avg_c`。`temperature_c` 和 `raw_temperature_c` 仍对应请求的统计项（`all` 取平均温）。未请求的统计项若无法校准，状态接口省略该项，页面显示「—」。区域 `all` 回复包含最高与最低温坐标。HTTP 的 `all` 回复还包含有效点数和总点数。
查询失败、打开交互测温页面或读取 `/api/frame` 都不会覆盖上次结果。HTTP 单点查询不覆盖 LCD 最近的 MQTT 测点。HTTP 区域测温会更新 LCD 区域列表。HTTP 查询不计入 MQTT 指令统计。

| HTTP 状态 | 错误示例与原因 |
| --- | --- |
| 400 | `{"error":"OUT_OF_RANGE"}` 坐标越界。`BAD_REQUEST` 表示字段或组合有误，`UNSUPPORTED_MODE` 表示模式未知。 |
| 422 | `INVALID_PIXEL` 单点无效，`NO_VALID_PIXELS` 区域没有有效点。部分坏点自动排除。 |
| 503 | `NO_FRAME` 暂无帧，`STALE_FRAME` 帧龄超过 250 ms，`SENSOR_OFFLINE` 探头故障，`BUSY` 采集暂停。 |

PowerShell 7 查询示例

```powershell
$device = 'http://192.168.4.1'
Invoke-RestMethod "$device/api/measure?x=15&y=10"
Invoke-RestMethod "$device/api/measure?x=10&y=6&x2=20&y2=14"
Invoke-RestMethod "$device/api/measure?x=0&y=0&x2=31&y2=23&mode=max"
$mask = "03" + "00" * 95  # 选中 (0,0) 和 (1,0)
Invoke-RestMethod "$device/api/measure?mask=$mask&mode=all"
```

`POST /api/config` 可保存旧版旋转字段，例如 `{"web_rotation":90,"lcd_rotation":270}`。两个字段都是整数，允许只提交其中一项，保存后设备自动重启。

## MQTT 发布与订阅

打开网页 **系统配置 → MQTT 服务器**，可直接编辑「发布 Topic」和「订阅 Topic」。两者默认都是 `self_device/thermal/{MAC}`，也可以单独配置。输入框下会预览实际路径，保存后重启生效。模板按 Wi-Fi STA MAC 展开，修改设备 ID 不会改变路径。

| 模板 | 实际路径示例 |
| --- | --- |
| `self_device/thermal/{MAC}` | `self_device/thermal/AA:BB:CC:11:22:33` |
| `self_device/thermal/MAC` | `self_device/thermal/AABBCC112233` |

两个占位符区分大小写，均展开为大写。路径展开后最多 128 个 UTF-8 字节，不能含首尾空格、控制字符或通配符 `+`、`#`。从 v1.2.0 升级时，系统把原来的默认路径迁移为新模板，保留自定义路径。后端及 Broker 权限需同步切换到实际路径。

设备启动并订阅成功后立即发心跳，之后每 60 秒发送一次。心跳按 RS485 项目的 11 字段格式，使用 `msg_type=heartbeat` 和 `AABBCC112233_online` 这样的动态在线键。离线遗嘱把该键置为 false。只有心跳和遗嘱保留，所有消息使用 QoS 1。探头状态、时钟同步和测温能力在连接成功或状态改变时单独通过 `type=status` 发布。

后端先订阅设备发布 Topic，再向设备订阅 Topic 发指令，使用 QoS 1、Retain false。**收发同名时，后端可能收到自己的指令。** 只发坐标时，按 `temp`、`avg` 或 `error` 字段识别回包。设备会忽略回送的心跳、状态和响应。请限制发布权限，避免其他客户端向设备下发指令。

### 坐标测温

温度单位为 °C。每次发一条请求，等收到回包后再发下一条。

| 查询 | 下发示例 | 回包示例 |
| --- | --- | --- |
| 单点 | `{"x":15,"y":10}` | `{"temp":26.70}` |
| 矩形的平均、最低、最高温度 | `{"x":10,"y":6,"x2":20,"y2":14}` | `{"avg":26.70,"min":24.04,"max":29.36,"max_x":20,"max_y":14,"min_x":10,"min_y":6}` |
| 只查最高温度 | `{"x":10,"y":6,"x2":20,"y2":14,"mode":"max"}` | `{"temp":29.36,"max_x":20,"max_y":14}` |
| 坐标越界 | `{"x":32,"y":10}` | `{"error":"OUT_OF_RANGE"}` |

左上角为 (0,0)，x 取 0～31，y 取 0～23。默认取最新完整热帧，帧龄最多 250 ms。无需时间戳、请求编号或网络校时。

并发查询或需要重试去重时，加 `request_id` 即可取得兼容旧版的详细回包。按 `type=measure`、`status` 和原 `request_id` 匹配，温度见 `temperature_c`，错误见 `error_code`。多个设备共用同一订阅地址时，加 `device_id` 指定设备。

需要按相机拍摄时刻选帧时，可传 `capture_ts_ms`，在 16 帧历史中选最接近的帧，等距选新帧，允许 ±150 ms，最多等待 180 ms。旧版带 `sent_at_ms` 的指令仍有效。传入任一时间戳时设备需要已校时，首次校时或时钟跳变超过 100 ms 时需等待新帧。

`type=status` 消息中的 `measure_modes` 数组列出可用模式。

| `mode` | 坐标字段 | 默认回包 |
| --- | --- | --- |
| `point` | `x,y` | `temp` 表示单点温度 |
| `avg` | `x,y,x2,y2` | `temp` 表示区域平均温度 |
| `min` | 同上 | `temp`、`min_x`、`min_y` 表示区域最低温度及坐标 |
| `max` | 同上 | `temp`、`max_x`、`max_y` 表示区域最高温度及坐标 |
| `all` | 同上 | `avg`、`min`、`max` 和两组极值坐标 |

区域请求也可用与 HTTP 相同的 `mask` 代替坐标。省略 `mode` 时，单点默认 `point`，矩形和掩膜默认 `all`。两个对角点顺序不限，边界计入统计。坏点不参与计算。全无效时返回 `NO_VALID_PIXELS`。需要比较三项温度时建议用一次 `all` 请求，确保取自同一帧。

在 Windows PowerShell 7 下可用[测温客户端](scripts/measure.py)直接发起请求。将主机、设备 ID 和 STA MAC 换成现场值。设备 ID 使用默认的 `thermal-` 加 12 位 MAC 时可以省略 `--mac`。配置凭据时使用 `--user`，密码从进程环境变量 `THERMAL_MQTT_PASSWORD` 读取。使用 `--port` 可指定端口。若已准备本工程的测试依赖，可用 `$env:PYTHONPATH="$PWD/.pio/broker"` 加载本地依赖，跳过安装步骤。

```powershell
python -m pip install paho-mqtt==2.1.0
python scripts/measure.py 192.168.1.20 thermal-01 15 10 --mac AA:BB:CC:11:22:33
python scripts/measure.py 192.168.1.20 thermal-01 10 6 --to 20 14 --mode all --mac AA:BB:CC:11:22:33
python scripts/measure.py 192.168.1.20 thermal-01 0 0 --to 31 23 --mode max --mac AA:BB:CC:11:22:33
python scripts/measure.py 192.168.1.20 thermal-01 15 10 --pub-topic line/1/events --sub-topic line/1/cmd
```

前三条查询分别测单点、11 × 9 矩形和全图最高温，最后一条使用自定义 Topic。脚本自动附带设备 ID、请求 ID 和有效期，超时前至多重发一次。脚本默认只显示精简结果，加 `--detail` 可查看完整回包。

请求上限 512 字节，TTL 为 100～2000 ms，默认 800 ms。从设备收到首个分片时计时，若传 `sent_at_ms` 则从发送时计时。不带 ID 时每次都重新测量。
带 ID 的请求缓存 64 条、保留 5 秒。原有效期内同 ID 同内容回放原结果，修改测温模式、任一坐标、掩膜、时间或 TTL 会报冲突。等待表最多 8 条。输入队列已满、消息损坏或提供的 ID 非法或重复定义时可能只计丢弃。服务器应设置超时。温度取自逻辑热帧的 q50 数据，色阶不会改变回包。侧栏保留最近成功结果，单点十字显示约 3 秒，区域显示约 4 秒。

### MQTT 下发 OTA

使用设备可访问的 HTTP 应用镜像地址。下例读取本次构建的大小和 MD5，执行后会向设备发出升级指令。请先将文件放在自己的 HTTP 服务器上，替换示例地址、Broker 和设备 ID。自定义 Topic 时同样使用 `--pub-topic` 和 `--sub-topic`。

```powershell
$image = Get-Content dist/manifest.json -Raw | ConvertFrom-Json | Where-Object filename -Like '*_ota.bin'
python scripts/measure.py 192.168.1.20 thermal-01 --mac AA:BB:CC:11:22:33 --ota-url "http://192.168.1.20/$($image.filename)" --size $image.size --md5 $image.md5 --ttl 2000
```

脚本只等初始回执。后端应继续监听设备发布 Topic，检查 `type=ota` 的 `status`、`phase` 和 `progress`。收到 `restarting` 后，用新心跳的 `version` 和 `type=status` 的 `boot_id` 确认已启动目标版本。详见[开发文档第 5 节](热成像终端_软件开发文档.md)。

## 本地管理与升级

- 网页随程序嵌入，无文件系统镜像。HTTP 与 BLE 公共身份使用带冒号的大写 STA MAC。BLE 名称为 `Thermal_` 加无冒号 MAC。沿用 RS485 的 `8e7f1a01-2b3c-4d5e-9f01-aabbccddeeff` 服务，a02 写 `SSID|PASSWORD`，a03 读或订阅状态，a04 读设备信息。a02 只在配网窗口开放，密码可含竖线。未配置平台登记或 APP 绑定地址。
- GET 支持 `/api/device-info`、`/api/status`、`/api/config`、`/api/wifi/scan?start=1`、`/api/wifi/scan`、`/api/wifi/status`。GET `/api/frame` 返回 768 个小端有符号 q50 和 96 字节有效位图，第 i 位按低位在前，未出帧时为空。
- `/api/frame` 通过响应头 `X-Frame-Seq`、`X-Frame-Ms`、`X-Frame-Age-Ms`、`X-Sensor-State` 返回帧号、设备单调采集时间（毫秒）、帧龄（毫秒）和探头状态。请求可带 `X-Frame-Seq` 指定已有帧号。若与当前非零帧号相同，设备返回 HTTP 204 和上述响应头，省去重复的 1632 字节数据。
- POST 使用 JSON 对象。路径包括 `/api/config`、`/api/wifi/connect`、`/api/ota` 和 `/api/reboot`。网页留空密码保留原值，可显式清除 MQTT 密码。静态 IP 要同时填 IP、网关、掩码、DNS。设备名、Wi-Fi 和热点长度按 UTF-8 字节计算。系统配置和 Wi-Fi 分别存储在 NVS 的 `thermal/config_v6` 和 `thermal/wifi_v1`。
- **固件升级** 填写设备可访问的 [OTA 应用文件](dist/Thermal_v1.7.5_ota.bin) HTTP 下载 URL。服务器应直接返回 200 和正 Content-Length。大小和 MD5 可按 [manifest.json](dist/manifest.json) 填写。写入另一 6 MiB 分区，检查应用完整性和项目名 `thermal` 后切换启动分区。升级时保持供电。网页 OTA 沿用 RS485 的 `POST /api/ota`，参数为 `url`、可选 `size` 和 `md5`。升级期间暂停采集，失败后自动恢复，成功后约 2 秒重启。
- 控制台使用明文 HTTP，读取和写入接口均对可达网络开放。BLE 配网未启用配对加密，默认 NVS 未加密。仅在可信网络配网和维护。OTA 尚未启用固件签名或自动回滚。MD5 用于传输检查。

## 构建和测试

### PlatformIO

用 VS Code 打开包含 `platformio.ini` 的工程根目录。在 PlatformIO 的 **Project Tasks** 中展开 `esp32-s3-devkitc-1`，选择 **Build** 或 **Upload**。该环境使用 `espressif32` 6.13.0 随附的 ESP-IDF 5.5.3 和 GCC 14.2.0+20251107。

也可在 PlatformIO 终端运行以下命令。烧录和监视时将 `COM7` 换成实际串口。

```powershell
pio run -e esp32-s3-devkitc-1
pio run -e esp32-s3-devkitc-1 -t upload --upload-port COM7
pio device monitor -e esp32-s3-devkitc-1 --port COM7
```

若工具栏报 `command 'platformio-ide.upload' not found`，等待 PlatformIO 初始化完成，仍报错时执行 `Developer: Reload Window`。

本项目将 GPIO19 分给 LCD。使用板载原生 USB 下载时，应用启动后 USB 串口可能消失。按开发文档接 J5 的 USB 转串口可同时保留下载和日志功能。

### 发布包

VS Code 的 **热成像：编译并打包** 和 **热成像：上传到指定串口** 任务使用本机 ESP-IDF v5.5.6。本工作区已在 `.pio` 下准备框架、Python 环境及编译器。构建脚本优先使用该目录，并使用本机已安装的 Ninja。换电脑时可在已激活的 ESP-IDF v5.5.6 终端运行同一脚本。首次下载使用合并文件，开发时也可以用以下命令分区烧录。COM7 仅为示例，先确认实际串口。

```powershell
pwsh -NoProfile -File scripts/idf.ps1 build
pwsh -NoProfile -File scripts/idf.ps1 -p COM7 -b 460800 flash monitor
```

原生构建入口为根目录 CMakeLists.txt，组件位于 src。发布文件从 `build/flash_args` 合并，打包脚本会比较合并镜像中 `0x20000` 处的应用和 OTA 文件。

### 主机测试

```powershell
python -m pip install ziglang==0.16.0 paho-mqtt==2.1.0 amqtt==0.11.3
pwsh -NoProfile -File scripts/test_core.ps1 -Mqtt
npm install --prefix .pio/web-test --no-audit --no-fund playwright
node scripts/test_web.cjs
```

主机测试使用与固件相同的测温、渲染和 cJSON 源码。回环测试在 127.0.0.1 的临时端口启动 Broker，通过 Python 客户端与主机模拟端验证请求和回包。模拟帧仅用于测试，固件始终读取实物探头。网页测试用 Edge 和模拟 HTTP 数据，也可设置 PLAYWRIGHT_MODULE、BROWSER_EXE。

网页测试按 8 Hz 生成热帧并模拟 6～90 ms 的响应延迟，统计 Canvas 绘制帧率、间隔的第 95 百分位和最大间隔。默认统计 4 秒，可在运行 `node scripts/test_web.cjs` 前设置 `$env:PREVIEW_TEST_MS = 60000` 做一分钟测试。

## 首板核对

- [板级引脚与时序](src/board.h)按开发文档第 3 节。屏幕 PDF 第 9 页给出的像素时钟范围为 23～27 MHz，水平前肩的最小值 8 和典型值 4 存在冲突。v1.7.5 采用 24 MHz，水平脉宽、后肩、前肩分别为 4、8、8，垂直分别为 4、8、4。总周期 820 × 496，目标刷新率约 59 Hz，保留下降沿输出和 DISP 高有效。
- v1.7.5 将 LCD 渲染和 RGB 中断固定到同一个核心。每次按 10 行提供像素，热图与侧栏各自复用块内重复行，减少连续扫描对 PSRAM 的读取。静态测试图只绘制一次，屏幕仍持续刷新。实现见 [LCD 驱动](src/lcd.c) 和 [扫描行复制](src/scanout.h)。
- 验证横向错位时，先打开 LCD 测试图观察四角标记，再关闭测试图，同时打开网页预览和 MQTT 多区域测温，观察右侧状态栏是否移位。用 J5 串口 115200 记录 `RGB ready` 和可能的 `scan timeout`。没有超时日志也可能发生短暂错位，需结合实板画面判断。
- [Melexis MLX90642 数据手册](https://www.melexis.com/en/documents/documentation/datasheets/datasheet-mlx90642)图 2 的列 1 在右侧。固件按相机方向映射和重采样，并应用现场镜像设置。读取 0xF078 起的 4 个出厂坏点记录，屏蔽相应像素，包括探头内部可能做过插值的点。无效像素显示灰色。参考用的 MLX90640 PDF 未用于编写寄存器驱动。
- [厂商驱动固定提交](https://github.com/melexis/mlx90642-library/tree/140705e16bafa4118e772a6b777c2d1cc5de53de)和许可证在 `src/mlx`。SDA 8、SCL 9、地址 0x66、400 kHz。启动检查连续模式、8 Hz、物体温度输出，配置不符时报告故障，启动和重试不写探头 EEPROM。
- 现场按开发文档 T09～T13 验证探头断接、Wi-Fi 和 Broker 重连、显示时序、24 小时负载、移动鞋材标定与温度误差，另做 BLE 配网和 OTA 断流恢复测试。主机结果不能证明实板帧率、延迟或精度。

