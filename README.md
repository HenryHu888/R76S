# NanoPi R76S · R13-RC7.1

RK3576 · 16 GB · ARM64　｜　[下载镜像与 SHA256](https://github.com/HenryHu888/R76S/releases/tag/R13-RC7.1)

| 系统 | 安装到 eMMC | 直接从 TF 运行 |
| --- | --- | --- |
| Proxmox VE 9.3.1 | [PVE 安装卡](https://github.com/HenryHu888/R76S/releases/download/R13-RC7.1/NanoPi-R76S-R13-RC7.1-PVE-Installer.img) | [PVE 系统卡](https://github.com/HenryHu888/R76S/releases/download/R13-RC7.1/NanoPi-R76S-R13-RC7.1-PVE-TF.img.xz) |
| Debian 13.8 | [Debian 安装卡](https://github.com/HenryHu888/R76S/releases/download/R13-RC7.1/NanoPi-R76S-R13-RC7.1-Debian-Installer.img) | [Debian 系统卡](https://github.com/HenryHu888/R76S/releases/download/R13-RC7.1/NanoPi-R76S-R13-RC7.1-Debian-TF.img.xz) |

## 安装

1. 选一份镜像，核对 [SHA256](https://github.com/HenryHu888/R76S/releases/download/R13-RC7.1/SHA256SUMS)，用 balenaEtcher 写入一张空白 TF 卡。接好 LAN，断电插卡，松开按键后上电。
2. **系统卡**可直接进入首次登录。**安装卡会覆盖 eMMC 上的数据**。确认需要安装时，等红灯慢闪、双绿灯交替闪烁，在两分钟内按住 **K1** 约 5 到 10 秒再松开。不要按 MASK。
3. 写入和读回期间保持供电。等红灯熄灭、双绿灯持续亮满 10 秒，断电拔卡，再次上电。若未出现成功灯号，请保留安装卡上的日志。

## 首次登录

系统没有默认密码。请在可信局域网操作。首次启动后 15 分钟内，从路由器查看 LAN 分配的 IP，浏览器打开 `https://设备IP/`。设置页使用自签名证书，请先核对设备地址。设置自己的密码，**页面提示后再短按一次 K1** 完成确认。

- **PVE** 打开 `https://设备IP:8006/`，账号 `root`，选择 Linux PAM。
- **Debian** 使用 SSH 登录 `root@设备IP`。

LAN 使用 `vmbr0` 获取管理地址，WAN 使用 `vmbr1`，宿主不在 WAN 获取地址。两版均预装 RKNN Runtime 2.5.0、MPP 和 RGA。默认启动 `stock`。使用 RKNN 时需切换到 `turbo` 或 `bsp` 档并接好主动散热，建议阻塞提交并逐帧验证输出。请保留一张独立系统卡用于恢复。

## 适用范围

这是面向 NanoPi R76S 的社区候选版。默认内核为 `6.18.71-r76s-r13`，另含 `6.12.81-r76s-media-r13`。板载双网口尚未验证可独立直通，建议使用双网桥。RKNN 运行库供 RK3576 应用开发和测试使用，[组件条款](source/release/rknn/NOTICE)随镜像提供。

[源码与构建脚本](source) · 使用 ARM64 Docker 环境，在 `source` 目录运行 `scripts/build`。构建需要取得 Cooluc 上游源码的读取权限。安装成品镜像无需构建环境。
