"""Interactive launcher for the optional Mac VNC host."""

import argparse
import asyncio
import hashlib
import ipaddress
from pathlib import Path
import ssl
import subprocess
import tempfile

import host


def certificate_fingerprint(cert):
    text = cert.read_text(encoding="ascii")
    head, end, _ = text.partition("-----END CERTIFICATE-----")
    if not end:
        raise ValueError("证书文件缺少有效的 PEM 证书。")
    leaf = head[head.index("-----BEGIN CERTIFICATE-----") :] + end
    return hashlib.sha256(ssl.PEM_cert_to_DER_cert(leaf)).digest().hex(":").upper()


def certificate(directory):
    directory.mkdir(parents=True, exist_ok=True, mode=0o700)
    identity = directory / "identity"
    cert = identity / "certificate.pem"
    key = identity / "private-key.pem"
    if not identity.exists():
        with tempfile.TemporaryDirectory(dir=directory) as temporary:
            path = Path(temporary) / "identity"
            path.mkdir(mode=0o700)
            subprocess.run(
                [
                    "/usr/bin/openssl",
                    "req",
                    "-x509",
                    "-newkey",
                    "rsa:3072",
                    "-nodes",
                    "-sha256",
                    "-days",
                    "365",
                    "-subj",
                    "/CN=Fold-VNC-Host",
                    "-keyout",
                    path / key.name,
                    "-out",
                    path / cert.name,
                ],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            (path / key.name).chmod(0o600)
            try:
                path.rename(identity)
            except OSError:
                if not identity.is_dir():
                    raise
                # A concurrent launch already published the complete pair.
    if not key.is_file() or not cert.is_file() or key.stat().st_mode & 0o077:
        raise ValueError("请检查证书和私钥文件是否齐全，私钥应仅当前用户可读。")
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    return cert, key, certificate_fingerprint(cert)


def main():
    parser = argparse.ArgumentParser(description="折屏远程桌面 · Mac VNC 转发")
    parser.add_argument("--bind", help="这台 Mac 的组网 IP")
    parser.add_argument("--port", type=int, default=5950)
    parser.add_argument("--mac-port", type=int, default=5900, help="本机屏幕共享端口")
    parser.add_argument("--cert", type=Path, help="已有的 TLS 证书")
    parser.add_argument("--key", type=Path, help="已有证书对应的私钥")
    options = parser.parse_args()
    if bool(options.cert) != bool(options.key):
        parser.error("--cert 和 --key 必须一起使用")
    address = ipaddress.ip_address(options.bind or input("输入这台 Mac 的组网 IP 地址：").strip())
    if address.is_unspecified or address.is_multicast or not 1 <= options.port <= 65535:
        raise ValueError("请输入一个本机接口地址和有效端口。")
    base = Path.home() / "Library/Application Support/Fold VNC Host"
    if options.cert:
        cert, key = options.cert, options.key
        fingerprint = certificate_fingerprint(cert)
    else:
        cert, key, fingerprint = certificate(base)
    endpoint = f"[{address}]" if address.version == 6 else str(address)
    print(
        f"远程桌面连接地址  {endpoint}:{options.port}\n启用 VNC 的 TLS。首次连接请核对 SHA-256 指纹。\n{fingerprint}\n"
        "使用 Mac 屏幕共享的 VNC 密码。按 Control-C 可关闭服务和现有会话。",
        flush=True,
    )
    args = argparse.Namespace(
        bind=str(address),
        port=options.port,
        mac_port=options.mac_port,
        cert=cert,
        key=key,
        library=Path(__file__).with_name("libfoldtiles.dylib"),
    )
    asyncio.run(host.run(args))


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("服务已停止。")
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f"无法启动 Mac VNC 转发：{exc}")
