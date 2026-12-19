# BOX2 USB 键鼠控制器

适用于 ATK-DNESP32S3-BOX2-WIFI 和 ESP-IDF 6.0.2。用 Type-C 数据线将 BOX2 接到**接收键鼠输入的电脑**，等屏幕显示「串口模式」 后短按 Q。进入「键鼠已锁定」页面后，板子就会提供 USB 键盘、鼠标和 CDC 控制串口，并自动开启 Wi-Fi 热点。默认锁定，收到控制请求并通过实体按键授权后才输出动作。

## 选择控制方式

| 方式 | 如何连接 | 电脑端参数 |
| --- | --- | --- |
| USB，默认 | 控制程序运行在接收键鼠输入的电脑上，一根数据线完成通信和供电 | 不加参数。多台板子时指定 `--port COM7`，按实际 CDC 端口替换 |
| Wi-Fi 直连 | 控制电脑连接热点 **HID**，密码 **`12345678`**。BOX2 的 USB 仍接在接收键鼠输入的电脑上 | 加 `--wifi`，直连 TCP `192.168.4.1:8765` |

无需路由器、网页配网或证书。热点不提供互联网，使用云端 AI 时请为控制电脑保留其他上网链路。固件不采集画面。USB 和 Wi-Fi 一次只能有一个控制端获得授权。切换控制端前，先按 L 停止原会话，再从新控制端申请。

> **安全提示**　热点密码固定且公开，控制指令以明文 TCP 传输，应用层不验证对方身份。附近知道密码的设备可以尝试接入并发起控制请求。请在可信环境使用，避免通过该通道输入密码等敏感信息。只有在你刚发起请求且板上显示的来源符合预期时才长按 L。用完按 Q 切回「串口模式」，关闭热点和键鼠输出。

## 实体按键

| 按键 | 功能 |
| --- | --- |
| Q 返回箭头 | 短按松开后切换串口和键鼠模式，等待电脑重新识别 USB 设备 |
| L 左箭头 | 每次新会话在屏幕显示「授权请求」后 **60 秒内长按 1 秒** 授权。控制期间按一下立即停止，松开全部键鼠并撤销授权 |
| M | 长按 3 秒至「松开关机」，松开后关机。倒计时期间提前松开可取消关机，控制授权已撤销。若 USB 仍供电，板子可能进入深睡，唤醒时按住 M 至亮屏 |
| R 右箭头 | 键鼠模式下查看「热点信息」，串口模式下查看「设备信息」。复位时按住 R 进入 ROM 下载模式 |

开机后先松开全部按键。屏幕或按键读取故障时，板子拒绝新控制。客户端每 100 ms 发送心跳。连续 **500 ms** 未收到有效心跳时，固件释放全部输入并重新锁定。即使心跳持续，单次键盘或鼠标按钮按住时间也最多 **2 秒**。切换模式、关机、USB 挂起或控制链路中断同样会撤销授权。

## 电脑端控制工具

开发板运行已烧录的固件，无需安装 Python。使用 Wi-Fi 双机控制时，只需在运行 AI 的电脑上安装以下工具，接收键鼠输入的电脑通过 USB 识别键盘和鼠标即可。

| 文件 | 用途 |
| --- | --- |
| `tools/box2.py` | 负责 USB 串口和 Wi-Fi 通信、授权申请、心跳和键鼠指令，也可单独查询设备状态 |
| `tools/box2_mcp.py` | 调用 `box2.py`，让 Codex 等 MCP 客户端查询状态、申请授权并控制键鼠 |
| `tools/requirements.txt` | 列出电脑端需要安装的 Python 依赖 |

在控制电脑的项目根目录打开 PowerShell。首次使用时创建独立环境并安装依赖。

```powershell
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r tools/requirements.txt
```

可按连接方式选用下方命令查询设备状态。`status` 只读取状态，无需按 L 授权。

### USB

```powershell
.\.venv\Scripts\python.exe tools/box2.py status
```

若找不到设备，先确认板子处于键鼠模式，并关闭占用 CDC 端口的程序。需要指定端口时运行 `.\.venv\Scripts\python.exe tools/box2.py --port COM7 status`。串口模式的烧录端口和 HID 模式的控制端口可能不同。

### Wi-Fi

先在操作系统里连接热点 `HID`，如果提示无互联网，请选择保持连接。`--wifi` 指定控制指令经热点发送，不会替你切换电脑的无线网络。

```powershell
.\.venv\Scripts\python.exe tools/box2.py --wifi status
```

## MCP 接入

`tools/box2_mcp.py` 提供标准输入输出（stdio）MCP 服务。将 MCP 客户端的启动命令设为项目内 `.venv/Scripts/python.exe` 的绝对路径，首个参数为 `tools/box2_mcp.py` 的绝对路径。USB 使用默认参数，Wi-Fi 在脚本路径后追加 `--wifi`。等待实体授权时，建议把客户端工具超时设为 70 秒以上。

下列两个命令分别展示 USB 和 Wi-Fi 的启动方式。平时由 MCP 客户端启动其中一个进程即可，手动在终端启动时会等待标准输入。

```powershell
.\.venv\Scripts\python.exe tools/box2_mcp.py
.\.venv\Scripts\python.exe tools/box2_mcp.py --wifi
```

| 工具 | 用途 |
| --- | --- |
| `box2_status` | 查询状态，不申请控制 |
| `box2_request` | 申请控制，等待操作者长按 L 确认 |
| `box2_keys` | 设置最多 6 个普通键和修饰键，使用 USB HID usage 编码，持续 1 至 2000 ms |
| `box2_mouse` | 设置相对位移、滚轮和按钮。左、右、中键掩码为 1、2、4，位移和滚轮各限 ±127 |
| `box2_release` | 松开全部键和鼠标按钮，保留当前授权 |
| `box2_stop` | 撤销授权并关闭连接 |

每条键盘或鼠标指令表示该种设备的完整状态。双击由两次按下和松开组成，拖动需要在每次移动时保持按钮掩码。成功应答表示报告已提交给 USB 栈，无法保证目标应用已处理。只在有权操作的窗口中使用，任务结束后调用 `box2_stop`。

## 构建与恢复

在 ESP-IDF 6.0.2 PowerShell 中运行。普通烧录使用「串口模式」对应的端口，示例为 COM3。若从旧版测试程序升级，请确保不沿用旧 sdkconfig，当前工程使用 1500 KiB 单应用分区。

```powershell
idf.py build
idf.py -p COM3 flash monitor
```

若无法返回「串口模式」，按住最右侧 R，短按 RESET 后松开 R 再烧录。没有独立 RESET 时，在电池供电下先关机，再按住 R 重新上电。一般无需擦除全片。

- `driver/` 仅保留本板的电源、按键、电池和 LCD 支持。
- `main/main.c` 负责启动、按键、模式和关机，`screen.c` 显示状态。
- `main/usb.c` 负责 CDC 和 HID，`wireless.c` 负责直连热点和 TCP 会话。
- `main/control.c` 统一执行授权、序号及过期校验、心跳和释放逻辑。

## 中文屏幕与字库

屏幕分辨率为 240 × 320。主标题使用 26 像素粗体，状态和按键提示使用 16 像素中等字重。热点名、按键字母、接口缩写、串口日志和通信指令保留原有写法。

固件源码已包含点阵字库 `main/ui_font.h`，日常编译和控制键鼠无需运行字库生成器。修改 `main/screen.c` 中的文案后，若新增了正文或标题字库中没有的字符，请在项目根目录运行 `tools/make_ui_font.py` 更新字库。

生成器默认从 Windows 字体目录读取 Noto Sans SC Medium 和 Bold，也可用 `--medium` 和 `--bold` 分别指定字体文件路径。首次生成时安装 Pillow 和 fonttools 即可。

```powershell
.\.venv\Scripts\python.exe -m pip install Pillow fonttools
.\.venv\Scripts\python.exe tools/make_ui_font.py
```

更新字库后，在完整的 ESP-IDF 工程中重新编译并烧录固件，新文字才会显示在开发板上。

Noto Sans SC 的版权和 SIL Open Font License 1.1 许可文本见 [main/OFL.txt](main/OFL.txt)。
