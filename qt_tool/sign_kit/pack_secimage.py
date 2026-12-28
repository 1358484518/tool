# -*- coding: utf-8 -*-
"""把当前 MBL 的 boot.bin 封装成 AN120 的 SecImage.bin。

给 sign_kit 打包用。--prod 时本地没有 RD0047-GD 私钥，摘要交给本目录的远程签名接口。
--dev 时用 keys/dev/DEV-CCU-NS.pem 在本地签，公钥用 keys/DEV-CCU-NS.pem。
不调用 sign.bat，也不改装 MCUBoot 的 *_signed.bin。
"""

from __future__ import print_function

import argparse
import configparser
import hashlib
import os
import sys

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import (
    Prehashed,
    decode_dss_signature,
    encode_dss_signature,
)

# 本脚本所在目录就是 sign_kit
KIT_DIR = os.path.dirname(os.path.abspath(__file__))
CONFIG_PATH = os.path.join(KIT_DIR, "pack_secimage.ini")

# 开发封装口令。只给 --dev 用，不写进日志，也不写进 ini。
DEV_PACK_PASSWORD = "1358484518"

# AN120 / 官方工具样例里的固定值
SYS_MAGIC = 0x47443332          # System Setting 魔数，ASCII 为 GD32
HDR_MAGIC = 0x96F3B83D          # AN120 Header 魔数
TLV_MAGIC = 0x6907              # TLV 魔数
SYS_SIZE = 0xE0                 # System Setting 长度，单位字节
HDR_OFF = 0xE0                  # Header 在文件中的偏移
IMG_OFF = 0x100                 # 原始镜像在文件中的偏移
HDR_SIZE = 32                   # AN120 Header 长度，单位字节
TLV_SIZE = 176                  # TLV 总长，单位字节
HASH_LEN = 32                   # SHA-256 长度，单位字节
PUBKEY_LEN = 64                 # 裸公钥 X||Y 长度，单位字节
SIG_LEN = 64                    # 裸签名 r||s 长度，单位字节
TLV_HASH_TAG = 0x0010           # 镜像哈希 TLV 类型
TLV_PUBKEY_TAG = 0x0020         # 公钥 TLV 类型
TLV_SIG_TAG = 0x0030            # 签名 TLV 类型


def abs_path(path, base_dir=None):
    """相对路径按指定目录展开，绝对路径原样返回。给读配置和命令行共用。"""
    if os.path.isabs(path):
        return path
    if base_dir is None:
        base_dir = KIT_DIR
    return os.path.join(base_dir, path)


def load_config():
    """读 sign_kit/pack_secimage.ini。给 main() 提供默认输入、公钥和输出目录。"""
    if not os.path.isfile(CONFIG_PATH):
        raise SystemExit("找不到封装配置: " + CONFIG_PATH)

    parser = configparser.ConfigParser()
    parser.read(CONFIG_PATH, encoding="utf-8")
    sign_kit = parser.get("pack", "sign_kit").strip()
    if sign_kit in ("", "."):
        sign_kit = KIT_DIR
    else:
        sign_kit = abs_path(sign_kit)
    return {
        "infile": abs_path(parser.get("pack", "infile")),
        "pubkey": abs_path(parser.get("pack", "pubkey")),
        "sign_kit": sign_kit,
        "key_id": parser.get("pack", "key_id").strip(),
        "outdir": abs_path(parser.get("pack", "outdir")),
        "outname": parser.get("pack", "outname", fallback="SecImage.bin").strip(),
    }


def load_pubkey(pubkey_path):
    """读 RD0047-GD 公钥，导出 64 字节 X||Y，并计算官方工具那套哈希。

    返回 (pubkey_xy, pubkey_mdt, pubkey_md)。
    pubkey_mdt = SHA256(0x04 || X || Y)
    pubkey_md  = pubkey_mdt 的后 16 字节，给以后写 EFUSE。
    """
    if not os.path.isfile(pubkey_path):
        raise SystemExit("找不到公钥: " + pubkey_path)

    with open(pubkey_path, "rb") as fp:
        pem = fp.read()
    key = serialization.load_pem_public_key(pem)
    if not isinstance(key, ec.EllipticCurvePublicKey):
        raise SystemExit("公钥不是椭圆曲线公钥: " + pubkey_path)
    if not isinstance(key.curve, ec.SECP256R1):
        raise SystemExit("公钥曲线不是 secp256r1: " + pubkey_path)

    nums = key.public_numbers()
    pubkey_xy = nums.x.to_bytes(32, "big") + nums.y.to_bytes(32, "big")
    # 官方工具对未压缩点 04||X||Y 做 SHA-256，不是对 64 字节裸公钥做哈希
    pubkey_mdt = hashlib.sha256(b"\x04" + pubkey_xy).digest()
    pubkey_md = pubkey_mdt[16:]
    return pubkey_xy, pubkey_mdt, pubkey_md


def build_an120_header(boot_bin):
    """按 AN120 生成 32 字节 Header。Checksum 是前 7 个小端字的异或。"""
    img_size = len(boot_bin)
    total_size = HDR_SIZE + img_size + TLV_SIZE
    header = bytearray(HDR_SIZE)

    # 下面按官方样例的字段顺序填写，全部小端
    header[0:4] = HDR_MAGIC.to_bytes(4, "little")
    header[4:8] = total_size.to_bytes(4, "little")
    header[8] = 0x01          # Version，MBL 默认 1
    header[9] = 0x01          # Img Type，MBL
    header[10] = 0x01         # Hash Algo，SHA256
    header[11] = 0x02         # Sign Algo，ECDSA-secp256r1
    header[12:14] = HDR_SIZE.to_bytes(2, "little")
    header[14:16] = TLV_SIZE.to_bytes(2, "little")
    header[16:20] = img_size.to_bytes(4, "little")
    header[20:28] = b"\xff" * 8

    checksum = 0
    for off in range(0, 28, 4):
        checksum ^= int.from_bytes(header[off:off + 4], "little")
    header[28:32] = checksum.to_bytes(4, "little")
    return bytes(header)


def hash_mbl(header, boot_bin):
    """计算 ROM 要验的摘要：SHA256(AN120 Header + 原始 boot.bin)。不含系统头和 TLV。"""
    return hashlib.sha256(header + boot_bin).digest()


def _import_remote_sign(sign_kit):
    """把 sign_kit/scripts 加进模块搜索路径，复用现成 remote_sign，不改它的源码。"""
    scripts_dir = os.path.join(sign_kit, "scripts")
    remote_py = os.path.join(scripts_dir, "remote_sign.py")
    if not os.path.isfile(remote_py):
        raise SystemExit("找不到远程签名脚本: " + remote_py)
    if scripts_dir not in sys.path:
        sys.path.insert(0, scripts_dir)
    import remote_sign
    return remote_sign


def check_dev_password(password):
    """核对开发封装口令。给 --dev 用。不对就退出，不打印口令内容。"""
    if password != DEV_PACK_PASSWORD:
        raise SystemExit("开发封装密码不对")


def local_sign_digest(digest, privkey_path):
    """用本地开发私钥对 32 字节摘要做 ECDSA 签名，返回 DER。给 --dev 封装用。

    摘要已经是 SHA-256 结果，这里按预哈希签名。不打印私钥内容。
    """
    if len(digest) != HASH_LEN:
        raise SystemExit("摘要长度必须是 32 字节")
    if not os.path.isfile(privkey_path):
        raise SystemExit("找不到开发私钥: " + privkey_path)

    with open(privkey_path, "rb") as fp:
        pem = fp.read()
    key = serialization.load_pem_private_key(pem, password=None)
    if not isinstance(key, ec.EllipticCurvePrivateKey):
        raise SystemExit("开发私钥不是椭圆曲线私钥: " + privkey_path)
    if not isinstance(key.curve, ec.SECP256R1):
        raise SystemExit("开发私钥曲线不是 secp256r1: " + privkey_path)

    print("local sign key=DEV-CCU-NS")
    return key.sign(digest, ec.ECDSA(Prehashed(hashes.SHA256())))


def remote_sign_digest(digest, pubkey_path, sign_kit, key_id):
    """把 32 字节摘要发给签名服务器，返回 DER 签名。

    先取服务器公钥并和本地公钥指纹比对，不一致就停。
    服务端不会再哈希，传入的必须是最终摘要。
    """
    if len(digest) != HASH_LEN:
        raise SystemExit("摘要长度必须是 32 字节")

    remote_sign = _import_remote_sign(sign_kit)
    conf_path = os.path.join(sign_kit, "remote.conf")
    conf = remote_sign.load_conf(conf_path)
    token = remote_sign.resolve_token(conf)

    # 本地公钥指纹按 SPKI DER 计算，和 sign_kit 远程签名保持一致
    with open(pubkey_path, "rb") as fp:
        local_key = serialization.load_pem_public_key(fp.read())
    local_der = local_key.public_bytes(
        serialization.Encoding.DER,
        serialization.PublicFormat.SubjectPublicKeyInfo,
    )
    local_fp = hashlib.sha256(local_der).hexdigest()

    signer = remote_sign.RemoteSigner(
        server_url=conf.get("SIGN_SERVER_URL", ""),
        key_id=key_id,
        token=token,
        ca_bundle=conf.get("CA_BUNDLE") or None,
        timeout=float(conf.get("TIMEOUT") or remote_sign.DEFAULT_TIMEOUT),
        expected_pubkey_sha256=local_fp,
        context={"profile": "RD0047-GD", "kind": "mbl"},
        allow_insecure_http=str(conf.get("ALLOW_INSECURE_HTTP", "")).strip() in ("1", "on", "true", "yes"),
    )

    server_der, server_fp = signer.fetch_pubkey()
    if server_fp != local_fp or server_der != local_der:
        raise SystemExit(
            "服务器公钥和本地 RD0047-GD.pem 不一致，已停止签名\n"
            "  本地指纹: " + local_fp + "\n"
            "  服务端指纹: " + server_fp
        )

    print("remote sign key_id=%s pubkey_sha256=%s" % (key_id, local_fp))
    return signer.sign_digest(digest)


def der_to_raw_sig(der_sig):
    """把服务器返回的 DER 签名转成 64 字节 r||s。r、s 不足 32 字节时前面补 0。"""
    r_val, s_val = decode_dss_signature(der_sig)
    return r_val.to_bytes(32, "big") + s_val.to_bytes(32, "big")


def verify_sig(pubkey_xy, digest, raw_sig):
    """用本地公钥对摘要验 r||s。失败立即退出，避免写出 ROM 验不过的文件。"""
    if len(pubkey_xy) != PUBKEY_LEN or len(raw_sig) != SIG_LEN:
        raise SystemExit("公钥或签名长度不对")

    x_val = int.from_bytes(pubkey_xy[:32], "big")
    y_val = int.from_bytes(pubkey_xy[32:], "big")
    pub = ec.EllipticCurvePublicNumbers(x_val, y_val, ec.SECP256R1()).public_key()
    der_sig = encode_dss_signature(
        int.from_bytes(raw_sig[:32], "big"),
        int.from_bytes(raw_sig[32:], "big"),
    )
    try:
        # 摘要已经是 SHA-256 结果，这里按预哈希验签
        pub.verify(der_sig, digest, ec.ECDSA(Prehashed(hashes.SHA256())))
    except InvalidSignature:
        raise SystemExit("本地验签失败，签名和摘要或公钥对不上")


def build_secimage(header, boot_bin, digest, pubkey_xy, raw_sig):
    """按官方样例拼接完整 SecImage.bin：系统头 + Header + 原始镜像 + TLV。"""
    tlv_off = IMG_OFF + len(boot_bin)

    # System Setting：前 20 字节是魔数和偏移，其余填 0xFF
    sys_setting = bytearray(b"\xff" * SYS_SIZE)
    sys_setting[0:4] = SYS_MAGIC.to_bytes(4, "little")
    sys_setting[4:8] = (0).to_bytes(4, "little")
    sys_setting[8:12] = HDR_OFF.to_bytes(4, "little")
    sys_setting[12:16] = IMG_OFF.to_bytes(4, "little")
    sys_setting[16:20] = tlv_off.to_bytes(4, "little")

    # TLV：哈希、裸公钥、裸签名。类型和长度都是小端
    tlv = bytearray()
    tlv += TLV_MAGIC.to_bytes(2, "little")
    tlv += TLV_SIZE.to_bytes(2, "little")
    tlv += TLV_HASH_TAG.to_bytes(2, "little")
    tlv += HASH_LEN.to_bytes(2, "little")
    tlv += digest
    tlv += TLV_PUBKEY_TAG.to_bytes(2, "little")
    tlv += PUBKEY_LEN.to_bytes(2, "little")
    tlv += pubkey_xy
    tlv += TLV_SIG_TAG.to_bytes(2, "little")
    tlv += SIG_LEN.to_bytes(2, "little")
    tlv += raw_sig
    if len(tlv) != TLV_SIZE:
        raise SystemExit("TLV 长度不是 176 字节")

    return bytes(sys_setting) + header + boot_bin + bytes(tlv)


def verify_secimage(sec_bytes, boot_bin, pubkey_xy):
    """按 ROM 规则回读刚生成的 SecImage.bin。任何一项失败都退出。"""
    if sec_bytes[0:4] != SYS_MAGIC.to_bytes(4, "little"):
        raise SystemExit("System Setting 魔数不对")
    if int.from_bytes(sec_bytes[8:12], "little") != HDR_OFF:
        raise SystemExit("Header Offset 不是 0xE0")
    if int.from_bytes(sec_bytes[12:16], "little") != IMG_OFF:
        raise SystemExit("Img Offset 不是 0x100")

    header = sec_bytes[HDR_OFF:IMG_OFF]
    if header[0:4] != HDR_MAGIC.to_bytes(4, "little"):
        raise SystemExit("Header 魔数不对")
    if sec_bytes[IMG_OFF:IMG_OFF + len(boot_bin)] != boot_bin:
        raise SystemExit("0x100 处不是原始 boot.bin")
    if sec_bytes[IMG_OFF:IMG_OFF + 4] == HDR_MAGIC.to_bytes(4, "little"):
        raise SystemExit("0x100 处出现 MCUBoot 魔数，封装对象不对")

    tlv_off = int.from_bytes(sec_bytes[16:20], "little")
    tlv = sec_bytes[tlv_off:]
    if tlv[0:2] != TLV_MAGIC.to_bytes(2, "little"):
        raise SystemExit("TLV 魔数不对")
    digest = tlv[8:40]
    got_pub = tlv[44:108]
    raw_sig = tlv[112:176]
    if digest != hash_mbl(header, boot_bin):
        raise SystemExit("TLV 哈希和 Header+boot.bin 对不上")
    if got_pub != pubkey_xy:
        raise SystemExit("TLV 公钥和本地公钥对不上")
    verify_sig(pubkey_xy, digest, raw_sig)

    checksum = 0
    for off in range(0, 28, 4):
        checksum ^= int.from_bytes(header[off:off + 4], "little")
    if checksum != int.from_bytes(header[28:32], "little"):
        raise SystemExit("Header checksum 不是前 7 字异或")
    if len(sec_bytes) != IMG_OFF + len(boot_bin) + TLV_SIZE:
        raise SystemExit("SecImage.bin 总长不对")


def normalize_out_name(name):
    """把输出文件名收成不含目录的名字。给命令行和 ini 共用。"""
    text = (name or "").strip()
    if not text:
        text = "SecImage.bin"
    # 只允许文件名，避免把主文件写到别的目录
    if os.path.basename(text) != text or "/" in text or "\\" in text:
        raise SystemExit("输出文件名不能带路径: " + text)
    if text in (".", ".."):
        raise SystemExit("输出文件名不合法: " + text)
    if not text.lower().endswith(".bin"):
        text += ".bin"
    reserved = ("imagePublicKey.bin", "imagePublicKeyMDT.bin", "imagePublicKeyMD.bin")
    if text in reserved:
        raise SystemExit("输出文件名不能和配套公钥文件重名: " + text)
    return text


def write_outputs(outdir, out_name, sec_bytes, pubkey_xy, pubkey_mdt, pubkey_md):
    """按指定文件名写出封装结果，三份配套文件仍用固定名字，都放进同一输出目录。"""
    if not os.path.isdir(outdir):
        os.makedirs(outdir)

    outputs = {
        out_name: sec_bytes,
        "imagePublicKey.bin": pubkey_xy,
        "imagePublicKeyMDT.bin": pubkey_mdt,
        "imagePublicKeyMD.bin": pubkey_md,
    }
    for name, data in outputs.items():
        path = os.path.join(outdir, name)
        with open(path, "wb") as fp:
            fp.write(data)
        print("wrote", path, "size", len(data))


def parse_args(cfg):
    """解析命令行。未给出的项沿用 ini。给 main() 用。"""
    parser = argparse.ArgumentParser(description="封装 GD32 MBL 为 SecImage.bin")
    parser.add_argument("infile", nargs="?", default=cfg["infile"], help="未封装 MBL boot.bin")
    parser.add_argument("--pubkey", default=cfg["pubkey"], help="RD0047-GD 公钥 PEM")
    parser.add_argument("--out-dir", default=cfg["outdir"], help="输出目录")
    parser.add_argument("--out-name", default=cfg["outname"], help="封装文件名，默认 SecImage.bin")
    parser.add_argument("--sign-kit", default=cfg["sign_kit"], help="sign_kit 目录")
    parser.add_argument("--key-id", default=cfg["key_id"], help="签名服务器 key_id")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--dev", action="store_true", help="本地开发签名，用 DEV-CCU-NS")
    mode.add_argument("--prod", action="store_true", help="远程正式签名，用 RD0047-GD")
    parser.add_argument("--password", default="", help="开发封装密码。只有 --dev 需要")
    return parser.parse_args()


def main():
    """封装入口：组头、开发或远程签名、自检、写文件。失败时不留下半成品。"""
    cfg = load_config()
    args = parse_args(cfg)

    infile = abs_path(args.infile)
    outdir = abs_path(args.out_dir)
    out_name = normalize_out_name(args.out_name)
    sign_kit = args.sign_kit
    if sign_kit in ("", "."):
        sign_kit = KIT_DIR
    else:
        sign_kit = abs_path(sign_kit)
    key_id = args.key_id
    # 不传 --dev 时仍走远程正式签名，避免开发包被当成正式包
    use_dev = bool(args.dev)

    if use_dev:
        # 开发封装必须先过口令，避免命令行绕过窗口直接打包
        check_dev_password(args.password)

    if use_dev:
        # 开发封装的签名密钥和写进 TLV 的公钥必须是同一把 DEV-CCU-NS
        pubkey_path = os.path.join(sign_kit, "keys", "DEV-CCU-NS.pem")
        privkey_path = os.path.join(sign_kit, "keys", "dev", "DEV-CCU-NS.pem")
    else:
        pubkey_path = abs_path(args.pubkey)
        privkey_path = ""

    if not os.path.isfile(infile):
        raise SystemExit("找不到 boot.bin: " + infile + " 。先编译 MBL，不要改用 jump_boot.bin")
    if os.path.basename(infile).lower() == "jump_boot.bin":
        raise SystemExit("不要封装 jump_boot.bin，请输入 MBL 的 boot.bin")

    with open(infile, "rb") as fp:
        boot_bin = fp.read()
    if len(boot_bin) < 8:
        raise SystemExit("boot.bin 太短")
    # 原始 MBL 开头应是向量表，不能是 MCUBoot 魔数
    if boot_bin[0:4] == HDR_MAGIC.to_bytes(4, "little"):
        raise SystemExit("输入文件开头是 MCUBoot 魔数，请输入未封装的 boot.bin")

    print("infile", infile, "size", len(boot_bin))
    pubkey_xy, pubkey_mdt, pubkey_md = load_pubkey(pubkey_path)
    header = build_an120_header(boot_bin)
    digest = hash_mbl(header, boot_bin)
    print("mbl digest", digest.hex())

    if use_dev:
        der_sig = local_sign_digest(digest, privkey_path)
    else:
        der_sig = remote_sign_digest(digest, pubkey_path, sign_kit, key_id)
    raw_sig = der_to_raw_sig(der_sig)
    verify_sig(pubkey_xy, digest, raw_sig)

    sec_bytes = build_secimage(header, boot_bin, digest, pubkey_xy, raw_sig)
    verify_secimage(sec_bytes, boot_bin, pubkey_xy)
    write_outputs(outdir, out_name, sec_bytes, pubkey_xy, pubkey_mdt, pubkey_md)
    print("pubkey md", pubkey_md.hex())
    print("DONE")


if __name__ == "__main__":
    main()
