# Windows 打包依赖（离线）

这些文件已放在 `pc/vendor/`，用于在**没有网络、没有 pip、没有预装 Python** 的
Windows 上组装部署包。`pc/build_bundle.py` 只用标准库解压它们，不需要联网。

| 文件 | 版本 | 用途 | sha256 |
|---|---|---|---|
| `python-3.13.12-embed-amd64.zip` | Python 3.13.12 (win64) | 运行时 | `76f238f606250c87c6beac75dccd35ee99070a13490555936abb6cb64ecce3d0` |
| `pyserial-3.5-py2.py3-none-any.whl` | pyserial 3.5 | 串口 | `c4451db6ba391ca6ca299fb3ec7bae67a5c55dde170964c7a14ceefec02f2cf0` |
| `nssm-2.24.zip` | NSSM 2.24 | 注册 Windows 服务 | `727d1e42275c605e0f04aba98095c38a8e1e46def453cdffce42869428aa6743` |

## 为什么固定 Python 3.13

Windows 上 Python ≤3.12 的 `time.time()` 调用的是 `GetSystemTimeAsFileTime()`，
系统时钟默认按 ~15.6ms 的节拍更新。本项目的 `T1/T4` 和 `Offset` 直接用
`time.time()`，如果用 3.12，偏差会被量化到十几毫秒，正好和 10ms 调时阈值同一量级。

Python 3.13 起 Windows 改用 `GetSystemTimePreciseAsFileTime()`，分辨率到亚微秒。
所以部署包必须是 **3.13 或更新**。

## 更新依赖

```bash
cd pc/vendor
curl -fLO https://www.python.org/ftp/python/3.13.12/python-3.13.12-embed-amd64.zip
curl -fLO https://files.pythonhosted.org/packages/07/bc/587a445451b253b285629263eb51c2d8e9bcea4fc97826266d186f96f558/pyserial-3.5-py2.py3-none-any.whl
curl -fLo nssm-2.24.zip https://nssm.cc/release/nssm-2.24.zip
sha256sum *.zip *.whl
```

然后把新哈希更新到本文件和 `VERSION.txt` 的生成结果里。
